/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <inttypes.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <time.h>

#include <spa/utils/string.h>
#include <spa/pod/builder.h>
#include <spa/pod/parser.h>
#include <spa/node/utils.h>
#include <spa/param/props.h>
#include <pipewire/impl.h>

#include <PalApi.h>
#include <PalDefs.h>
#include "SoundTriggerUtils.h"

#include "pw-pal-plugin.h"
#include "pw-pal-sva.h"

#define LOG_TAG "pw-pal-sva"

PW_LOG_TOPIC_STATIC(sva_log_topic, "log:" LOG_TAG);
#define PW_LOG_TOPIC_DEFAULT sva_log_topic

#define SVA_DEBUG_DUMP_LOCATION "/tmp"
#define SVA_LAB_READ_CHUNK 4096
#define SVA_LAB_DURATION 2000
#define SVA_SAMPLE_RATE 16000
#define SVA_PHRASE_ID 1
#define SVA_NUM_SOUND_MODELS 3
#define SVA_PDK_CONFIDENCE_LEVEL 40
#define SVA_PDK_CONFIDENCE_LEVEL_DEFAULT 60
#define SVA_HIST_BUFFER_DURATION_MSEC 1750
#define SVA_PREROLL_DURATION_MSEC 250
#define ST_CONFIG_VERSION_V2 0x2

static void sva_emit_props_changed(struct pw_userdata *udata);

/* ═══════════════════════════════════════════════════════════════
 * SVA PAL stream callback — receives detection events from DSP
 * ═══════════════════════════════════════════════════════════════ */
struct sva_detect_ctx {
    uint32_t conf;
    uint64_t kw_start_ms;
    uint64_t kw_end_ms;
};

/* Runs on the pw_stream's own loop thread (via pw_loop_invoke below) —
 * pal_stream_callback fires on PAL/GSL's callback thread, and
 * pw_stream_set_param() is not safe to call from any other thread. */
static int sva_push_detection_on_loop(struct spa_loop *loop, bool async,
                                       uint32_t seq, const void *data,
                                       size_t size, void *user_data)
{
    struct pw_userdata *udata = user_data;
    const struct sva_detect_ctx *ctx = data;
    char conf_str[16], kws_str[24], kwe_str[24];

    (void)loop; (void)async; (void)seq; (void)size;

    snprintf(conf_str, sizeof(conf_str), "%u", ctx->conf);
    snprintf(kws_str, sizeof(kws_str), "%llu", (unsigned long long)ctx->kw_start_ms);
    snprintf(kwe_str, sizeof(kwe_str), "%llu", (unsigned long long)ctx->kw_end_ms);

    uint8_t buf[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    struct spa_pod_frame f[2];

    spa_pod_builder_push_object(&b, &f[0], SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&b, SPA_PROP_params, 0);
    spa_pod_builder_push_struct(&b, &f[1]);
    spa_pod_builder_string(&b, "sva.status");          spa_pod_builder_string(&b, "detected");
    spa_pod_builder_string(&b, "sva.detect.conf");     spa_pod_builder_string(&b, conf_str);
    spa_pod_builder_string(&b, "sva.detect.kw_start"); spa_pod_builder_string(&b, kws_str);
    spa_pod_builder_string(&b, "sva.detect.kw_end");   spa_pod_builder_string(&b, kwe_str);
    spa_pod_builder_pop(&b, &f[1]);
    const struct spa_pod *pod = spa_pod_builder_pop(&b, &f[0]);

    pw_stream_set_param(udata->stream, SPA_PARAM_Props, pod);
    pw_log_warn("[SVA] Detection event pushed to client via SPA_PROP_params");
    return 0;
}

/* Actively pull the LAB buffer from PAL, mirroring pal_input_device.cpp's
 * PALInputDevice::Read(): pal_stream_read() is a synchronous, caller-driven
 * pull with no dependency on a connected pw_stream client, so we don't wait
 * for pw_pal_process_stream() to be scheduled by the graph. Called directly
 * on PAL's callback thread right after lab_draining is armed. */
static void sva_lab_drain_now(struct pw_userdata *udata)
{
    uint8_t chunk[SVA_LAB_READ_CHUNK];
    struct pal_buffer pal_buf;
    ssize_t rc;

    while (udata->sva_rt.lab_draining &&
           udata->sva_rt.lab_bytes_read < udata->sva_rt.lab_bytes_total) {
        uint32_t remaining = udata->sva_rt.lab_bytes_total - udata->sva_rt.lab_bytes_read;
        uint32_t want = SPA_MIN((uint32_t)sizeof(chunk), remaining);

        memset(&pal_buf, 0, sizeof(pal_buf));
        pal_buf.buffer = chunk;
        pal_buf.size = want;

        rc = pal_stream_read(udata->sva_pal_handle, &pal_buf);
        if (rc < 0) {
            pw_log_error("[SVA] LAB active pal_stream_read failed: %zd", rc);
            break;
        }
        if (rc == 0)
            continue;

        if (udata->sva_rt.lab_bytes_read == 0)
            pw_log_warn("[SVA] LAB active read: first chunk received, %zd bytes", rc);

        if (udata->sva_rt.lab_dump_fp)
            fwrite(chunk, 1, (size_t)rc, udata->sva_rt.lab_dump_fp);

        udata->sva_rt.lab_bytes_read += (uint32_t)rc;
    }

    udata->sva_rt.lab_draining = false;
    pw_log_warn("[SVA] LAB drain complete: %u bytes", udata->sva_rt.lab_bytes_read);
    if (udata->sva_rt.lab_dump_fp) {
        fclose(udata->sva_rt.lab_dump_fp);
        udata->sva_rt.lab_dump_fp = NULL;
        pw_log_warn("[SVA] LAB dump: file closed, pull it off-device to verify audio");
    }
}

static int32_t sva_pal_stream_callback(pal_stream_handle_t *stream_handle,
                                    uint32_t event_id,
                                    uint32_t *event_data,
                                    uint32_t event_data_size,
                                    uint64_t cookie)
{
    (void)stream_handle; (void)event_data_size;
    struct pw_userdata *udata = (struct pw_userdata *)cookie;

    pw_log_warn("[SVA] pal_stream_callback event_id=%u event_data=%p",
                event_id, (void *)event_data);

    if (!udata || !event_data) {
        pw_log_warn("[SVA] pal_stream_callback: NULL udata or event_data");
        return 0;
    }

    struct pal_st_phrase_recognition_event *phrase_event =
        (struct pal_st_phrase_recognition_event *)((void *)event_data);
    struct pal_st_recognition_event *event = &phrase_event->common;

    pw_log_warn("[SVA] ════════════════════════════════════════");
    pw_log_warn("[SVA] *** KEYWORD DETECTED ***");
    pw_log_warn("[SVA]   status              = %d", event->status);
    pw_log_warn("[SVA]   type                = %d", (int)event->type);
    pw_log_warn("[SVA]   capture_available   = %s",
                event->capture_available ? "true" : "false");
    pw_log_warn("[SVA]   capture_delay_ms    = %d", event->capture_delay_ms);
    pw_log_warn("[SVA]   capture_preamble_ms = %d", event->capture_preamble_ms);
    pw_log_warn("[SVA]   data_size           = %u", event->data_size);
    pw_log_warn("[SVA]   media_config.sr     = %u", event->media_config.sample_rate);
    pw_log_warn("[SVA]   media_config.ch     = %u", event->media_config.ch_info.channels);

    /* Extract confidence from phrase_extras[] */
    uint32_t conf = 0;
    uint64_t kw_end_ms = 0, kw_start_ms = 0;

    if (event->type == PAL_SOUND_MODEL_TYPE_KEYPHRASE &&
        phrase_event->num_phrases > 0) {
        conf = phrase_event->phrase_extras[0].confidence_level;
        pw_log_warn("[SVA]   phrase[0].id         = %u",
                    phrase_event->phrase_extras[0].id);
        pw_log_warn("[SVA]   phrase[0].confidence = %u%%", conf);
    }

    /* Derive keyword window from capture timestamps */
    kw_end_ms   = (uint64_t)(event->capture_delay_ms > 0 ? event->capture_delay_ms : 0);
    kw_start_ms = kw_end_ms > 750 ? kw_end_ms - 750 : 0;

    pw_log_warn("[SVA]   kw_start = %llu ms", (unsigned long long)kw_start_ms);
    pw_log_warn("[SVA]   kw_end   = %llu ms", (unsigned long long)kw_end_ms);
    pw_log_warn("[SVA] ════════════════════════════════════════");

    /* Store in runtime state */
    udata->sva_rt.detection_pending    = true;
    udata->sva_rt.detection_confidence = conf;
    udata->sva_rt.kwd_start_ts        = kw_start_ms;
    udata->sva_rt.kwd_end_ts          = kw_end_ms;

    /* Update state machine */
    pw_pal_sva_set_state(udata, SVA_STATE_DETECTED);

    if (udata->sva_cfg.lab_enabled && event->capture_available) {
          uint32_t bytes_per_ms = (udata->sva_cfg.sample_rate * udata->sva_cfg.channels *
                                    (udata->sva_cfg.bit_width / 8)) / 1000;
          udata->sva_rt.lab_bytes_total = bytes_per_ms * udata->sva_cfg.lab_duration;
          udata->sva_rt.lab_bytes_read  = 0;
          udata->sva_rt.lab_draining    = true;
          pw_log_warn("[SVA] LAB drain armed: target=%u bytes (%u ms)",
                      udata->sva_rt.lab_bytes_total, udata->sva_cfg.lab_duration);

          if (udata->sva_rt.lab_dump_fp) {
              fclose(udata->sva_rt.lab_dump_fp);
              udata->sva_rt.lab_dump_fp = NULL;
          }
          char dump_path[320];
          snprintf(dump_path, sizeof(dump_path), "%s/sva_lab_dump_%ld.pcm",
                    SVA_DEBUG_DUMP_LOCATION, (long)time(NULL));
          udata->sva_rt.lab_dump_fp = fopen(dump_path, "wb");
          if (udata->sva_rt.lab_dump_fp) {
              pw_log_warn("[SVA] LAB dump: writing raw PCM to %s "
                          "(rate=%u ch=%u bits=%u)", dump_path,
                          udata->sva_cfg.sample_rate, udata->sva_cfg.channels,
                          udata->sva_cfg.bit_width);
          } else {
              pw_log_error("[SVA] LAB dump: failed to open %s: %m", dump_path);
          }

          if (udata->sva_pal_handle)
              sva_lab_drain_now(udata);
          else
              udata->sva_rt.lab_draining = false;
    } else {
          udata->sva_rt.lab_draining = false;
    }

    struct sva_detect_ctx ctx = {
        .conf        = conf,
        .kw_start_ms = kw_start_ms,
        .kw_end_ms   = kw_end_ms,
    };
    pw_loop_invoke(pw_context_get_main_loop(udata->context),
                   sva_push_detection_on_loop, 0, &ctx, sizeof(ctx),
                   false, udata);

    return 0;
}

static int sva_set_recognition_config(struct pw_userdata *udata)
{
    uint32_t num_phrases = 1;
    uint32_t opaque_size = sizeof(struct st_param_header) +
                        sizeof(struct st_confidence_levels_info_v2) +
                        sizeof(struct st_param_header) +
                        sizeof(struct st_hist_buffer_info);
    uint32_t rc_config_size = sizeof(struct pal_st_recognition_config) + opaque_size;

    pal_param_payload *rec_payload = calloc(1, sizeof(pal_param_payload) + rc_config_size);
    if (!rec_payload) return -ENOMEM;

    rec_payload->payload_size = sizeof(pal_param_payload) + rc_config_size;
    struct pal_st_recognition_config *rec_cfg =
        (struct pal_st_recognition_config *)rec_payload->payload;

    rec_cfg->capture_handle    = 0;
    rec_cfg->capture_device    = PAL_DEVICE_IN_HANDSET_VA_MIC;
    rec_cfg->capture_requested = udata->sva_cfg.lab_enabled ? 1 : 0;
    rec_cfg->num_phrases       = num_phrases;
    rec_cfg->data_size         = opaque_size;
    rec_cfg->data_offset       = sizeof(struct pal_st_recognition_config);
    rec_cfg->callback          = NULL;
    rec_cfg->cookie            = (uint8_t *)udata;
    rec_cfg->phrases[0].id               = SVA_PHRASE_ID;
    rec_cfg->phrases[0].recognition_modes = PAL_RECOGNITION_MODE_VOICE_TRIGGER;
    rec_cfg->phrases[0].confidence_level  = udata->sva_cfg.confidence_level;
    rec_cfg->phrases[0].num_levels        = 0;

    uint8_t *payload_ptr = (uint8_t *)rec_cfg + rec_cfg->data_offset;
    struct st_param_header *hdr = (struct st_param_header *)payload_ptr;
    hdr->key_id       = ST_PARAM_KEY_CONFIDENCE_LEVELS;
    hdr->payload_size = sizeof(struct st_confidence_levels_info_v2);
    payload_ptr += sizeof(struct st_param_header);

    struct st_confidence_levels_info_v2 *conf_info =
        (struct st_confidence_levels_info_v2 *)payload_ptr;
    conf_info->version          = ST_CONFIG_VERSION_V2;
    conf_info->num_sound_models = SVA_NUM_SOUND_MODELS;
    conf_info->conf_levels[0].sm_id = ST_SM_ID_SVA_F_STAGE_GMM;
    conf_info->conf_levels[0].num_kw_levels = num_phrases;
    conf_info->conf_levels[0].kw_levels[0].kw_level = (int32_t)udata->sva_cfg.confidence_level;
    conf_info->conf_levels[0].kw_levels[0].num_user_levels = 0;
    conf_info->conf_levels[1].sm_id = ST_SM_ID_SVA_S_STAGE_PDK;
    conf_info->conf_levels[1].num_kw_levels = num_phrases;
    conf_info->conf_levels[1].kw_levels[0].kw_level = SVA_PDK_CONFIDENCE_LEVEL;
    conf_info->conf_levels[1].kw_levels[0].num_user_levels = 0;
    conf_info->conf_levels[2].sm_id = ST_SM_ID_SVA_S_STAGE_USER;
    conf_info->conf_levels[2].num_kw_levels = num_phrases;
    conf_info->conf_levels[2].kw_levels[0].kw_level = 0;
    conf_info->conf_levels[2].kw_levels[0].num_user_levels = 0;
    payload_ptr += sizeof(struct st_confidence_levels_info_v2);

    hdr = (struct st_param_header *)payload_ptr;
    hdr->key_id       = ST_PARAM_KEY_HISTORY_BUFFER_CONFIG;
    hdr->payload_size = sizeof(struct st_hist_buffer_info);
    payload_ptr += sizeof(struct st_param_header);
    struct st_hist_buffer_info *hist = (struct st_hist_buffer_info *)payload_ptr;
    hist->version                   = ST_CONFIG_VERSION_V2;
    hist->hist_buffer_duration_msec = SVA_HIST_BUFFER_DURATION_MSEC;
    hist->pre_roll_duration_msec    = SVA_PREROLL_DURATION_MSEC;

    int rc = pal_stream_set_param(udata->sva_pal_handle,
                                PAL_PARAM_ID_RECOGNITION_CONFIG, rec_payload);
    free(rec_payload);
    return rc;
}

/* ═══════════════════════════════════════════════════════════════
 * sva_load_sound_model() — Open PAL + Load Keyphrase Model
 * ═══════════════════════════════════════════════════════════════ */
static int sva_load_sound_model(struct pw_userdata *udata)
{
    int rc = 0;
    struct stat st;
    FILE *fp = NULL;

    /* 1. Read model binary from filesystem */
    if (stat(udata->sva_cfg.model_path, &st) != 0) {
        pw_log_error("SVA: Cannot stat model: %s (%m)", udata->sva_cfg.model_path);
        return -errno;
    }

    udata->sva_cfg.model_size = (uint32_t)st.st_size;

    if (udata->sva_cfg.model_data) {
        free(udata->sva_cfg.model_data);
        udata->sva_cfg.model_data = NULL;
    }

    udata->sva_cfg.model_data = calloc(1, udata->sva_cfg.model_size);
    if (!udata->sva_cfg.model_data) return -ENOMEM;

    fp = fopen(udata->sva_cfg.model_path, "rb");
    if (!fp) {
        free(udata->sva_cfg.model_data);
        udata->sva_cfg.model_data = NULL;
        return -errno;
    }

    if (fread(udata->sva_cfg.model_data, 1, udata->sva_cfg.model_size, fp)
        != udata->sva_cfg.model_size) {
        pw_log_error("SVA: Short read on model file");
        fclose(fp);
        free(udata->sva_cfg.model_data);
        udata->sva_cfg.model_data = NULL;
        return -EIO;
    }
    fclose(fp);

    /* 2. Open PAL Stream — WITH callback for detection events */

    if (udata->stream_attributes) {
        free(udata->stream_attributes);
        udata->stream_attributes = NULL;
    }
    udata->stream_attributes = calloc(1, sizeof(struct pal_stream_attributes));
    struct pal_stream_attributes *stream_attr = udata->stream_attributes;
    memset(stream_attr, 0, sizeof(*stream_attr));
    stream_attr->type                                = PAL_STREAM_VOICE_UI;
    stream_attr->info.voice_rec_info.version         = 1;
    stream_attr->flags                               = 0;
    stream_attr->direction                           = PAL_AUDIO_INPUT;
    stream_attr->in_media_config.sample_rate         = udata->sva_cfg.sample_rate ? udata->sva_cfg.sample_rate : SVA_SAMPLE_RATE;
    stream_attr->in_media_config.bit_width           = SVA_BIT_WIDTH;
    stream_attr->in_media_config.aud_fmt_id          = PAL_AUDIO_FMT_DEFAULT_PCM;
    stream_attr->in_media_config.ch_info.channels    = udata->sva_cfg.channels ? udata->sva_cfg.channels : 1;
    stream_attr->in_media_config.ch_info.ch_map[0]   = PAL_CHMAP_CHANNEL_FL;

    /* Build pal_device fresh */
    if (udata->pal_device) {
        free(udata->pal_device);
        udata->pal_device = NULL;
    }
    udata->no_of_devices = 1;
    udata->pal_device = calloc(1, sizeof(struct pal_device));
    memset(udata->pal_device, 0, sizeof(struct pal_device));
    udata->pal_device->id                      = PAL_DEVICE_IN_HANDSET_VA_MIC;
    udata->pal_device->config.sample_rate      = PW_DEFAULT_SAMPLE_RATE;
    udata->pal_device->config.bit_width        = SVA_BIT_WIDTH;
    udata->pal_device->config.ch_info.channels = udata->sva_cfg.channels ? udata->sva_cfg.channels : 1;
    udata->pal_device->config.ch_info.ch_map[0] = PAL_CHMAP_CHANNEL_FL;
    udata->pal_device->config.ch_info.ch_map[1] = PAL_CHMAP_CHANNEL_FR;
    udata->pal_device->config.aud_fmt_id       = PAL_AUDIO_FMT_DEFAULT_PCM;

    rc = pal_stream_open(stream_attr, udata->no_of_devices, udata->pal_device,
                        0, NULL,
                        sva_pal_stream_callback, (uint64_t)udata,
                        &udata->sva_pal_handle);
    if (rc != 0 || !udata->sva_pal_handle) {
        pw_log_error("SVA: pal_stream_open FAILED rc=%d", rc);
        return rc;
    }

    /* 3. Build pal_st_phrase_sound_model (KEYPHRASE type) */
    size_t sm_hdr_size = sizeof(struct pal_st_phrase_sound_model);
    pal_param_payload *sound_model_payload = calloc(1,
        sizeof(pal_param_payload) + sm_hdr_size + udata->sva_cfg.model_size);
    if (!sound_model_payload) {
        pal_stream_close(udata->sva_pal_handle);
        udata->sva_pal_handle = NULL;
        return -ENOMEM;
    }
    /* payload_size = content only (not including pal_param_payload header) */
    sound_model_payload->payload_size = (uint32_t)(sm_hdr_size + udata->sva_cfg.model_size);
    struct pal_st_phrase_sound_model *phrase_sm =
        (struct pal_st_phrase_sound_model *)sound_model_payload->payload;
    struct pal_st_sound_model *common_sm = &phrase_sm->common;
    common_sm->type        = PAL_SOUND_MODEL_TYPE_KEYPHRASE;
    common_sm->data_size   = udata->sva_cfg.model_size;
    common_sm->data_offset = (uint32_t)sm_hdr_size;
    /* HeySnapdragon vendor UUID */
    common_sm->vendor_uuid.timeLow          = 0x68ab2d40;
    common_sm->vendor_uuid.timeMid          = 0xe860;
    common_sm->vendor_uuid.timeHiAndVersion = 0x11e3;
    common_sm->vendor_uuid.clockSeq         = 0x95ef;
    common_sm->vendor_uuid.node[0] = 0x00;
    common_sm->vendor_uuid.node[1] = 0x02;
    common_sm->vendor_uuid.node[2] = 0xa5;
    common_sm->vendor_uuid.node[3] = 0xd5;
    common_sm->vendor_uuid.node[4] = 0xc5;
    common_sm->vendor_uuid.node[5] = 0x1b;
    /* phrase[0]: id=1 (PDK6 HeySnapdragon phrase ID is 1, not 0) */
    phrase_sm->num_phrases = 1;
    phrase_sm->phrases[0].id               = SVA_PHRASE_ID;
    phrase_sm->phrases[0].recognition_mode = PAL_RECOGNITION_MODE_VOICE_TRIGGER;
    phrase_sm->phrases[0].num_users        = 0;
    /* Copy .uim binary after header */
    memcpy((uint8_t *)phrase_sm + sm_hdr_size,
        udata->sva_cfg.model_data, udata->sva_cfg.model_size);
    pw_log_warn("SVA: LOAD_SOUND_MODEL payload_size=%u sm_hdr=%zu model=%u phrase_id=1",
                sound_model_payload->payload_size,
                sm_hdr_size, udata->sva_cfg.model_size);
    rc = pal_stream_set_param(udata->sva_pal_handle,
                            PAL_PARAM_ID_LOAD_SOUND_MODEL,
                            (void *)sound_model_payload);
    free(sound_model_payload);
    
    pw_log_warn("SVA: LOAD_SOUND_MODEL rc=%d", rc);
    if (rc != 0) {
        pw_log_error("SVA: LOAD_SOUND_MODEL FAILED rc=%d", rc);
        pal_stream_close(udata->sva_pal_handle);
        udata->sva_pal_handle = NULL;
        return rc;
    }
    pw_log_warn("SVA: Sound model LOADED (KEYPHRASE type, %u bytes)", udata->sva_cfg.model_size);
    return 0;
}


static void sva_emit_props_changed(struct pw_userdata *udata)
{
    const char *state_names[] = { "idle", "loaded", "active", "detected" };
    pw_log_warn("SVA: state=%s model=%s conf=%u mode=%s",
                state_names[udata->sva_state],
                udata->sva_cfg.model_path[0] ? udata->sva_cfg.model_path : "(none)",
                udata->sva_cfg.confidence_level,
                udata->sva_cfg.mode);
}

void pw_pal_sva_set_state(struct pw_userdata *udata, enum sva_state next_state)
{
    const char *state_names[] = { "IDLE", "LOADED", "ACTIVE", "DETECTED" };
    if (udata->sva_state == next_state && next_state != SVA_STATE_DETECTED)
        return;
    pw_log_warn("SVA: [TRANSITION] %s -> %s", 
                state_names[udata->sva_state], state_names[next_state]);
    udata->sva_state = next_state;
    if (next_state == SVA_STATE_IDLE)
        memset(udata->sva_cfg.model_path, 0, sizeof(udata->sva_cfg.model_path));
    sva_emit_props_changed(udata);
}

/*
 * A Voice UI node has no volume, but with no-dsp nothing else answers a Props enumeration,
 * and WirePlumber's activation of the node (which every later link and default waits for)
 * fails on it.  Publish a Props whose only property is an empty "params" struct; a Props
 * object with no property is dropped.  Main loop.
 */
void pw_pal_sva_props_publish(struct pw_userdata *udata)
{
    uint8_t buf[128];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
    struct spa_pod_frame f, f2;
    const struct spa_pod *pod;

    spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&b, SPA_PROP_params, 0);
    spa_pod_builder_push_struct(&b, &f2);
    spa_pod_builder_pop(&b, &f2);
    pod = spa_pod_builder_pop(&b, &f);
    if (pod != NULL && b.state.offset <= b.size)
        pw_stream_update_params(udata->stream, &pod, 1);
}

void pw_pal_sva_init(void)
{
    PW_LOG_TOPIC_INIT(sva_log_topic);
}

void pw_pal_sva_parse_args(struct pw_userdata *udata, const struct pw_properties *props)
{
    const char *str;

    pw_log_info("SVA: VoiceUI node initialized");
    udata->sva_state = SVA_STATE_IDLE;
    /* Parse SVA config from module args */
    if ((str = pw_properties_get(props, "sva.sound.model.path")) != NULL)
        snprintf(udata->sva_cfg.model_path, sizeof(udata->sva_cfg.model_path), "%s", str);
    if ((str = pw_properties_get(props, "sva.confidence.level")) != NULL)
        udata->sva_cfg.confidence_level = atoi(str);
    else
        udata->sva_cfg.confidence_level = SVA_PDK_CONFIDENCE_LEVEL_DEFAULT;
    if ((str = pw_properties_get(props, "sva.lab.duration")) != NULL)
        udata->sva_cfg.lab_duration = atoi(str);
    else
        udata->sva_cfg.lab_duration = SVA_LAB_DURATION;
    if ((str = pw_properties_get(props, "sva.lab.enabled")) != NULL)
        udata->sva_cfg.lab_enabled = spa_streq(str, "true");
    else
        udata->sva_cfg.lab_enabled = true;
    if ((str = pw_properties_get(props, "sva.mode")) != NULL)
        snprintf(udata->sva_cfg.mode, sizeof(udata->sva_cfg.mode), "%s", str);
    else
        snprintf(udata->sva_cfg.mode, sizeof(udata->sva_cfg.mode), "NLPI");
    if ((str = pw_properties_get(props, "sva.sample.rate")) != NULL)
        udata->sva_cfg.sample_rate = atoi(str);
    else
        udata->sva_cfg.sample_rate = SVA_SAMPLE_RATE;
    if ((str = pw_properties_get(props, "sva.channels")) != NULL)
        udata->sva_cfg.channels = atoi(str);
    else
        udata->sva_cfg.channels = 1;
    if ((str = pw_properties_get(props, "sva.bit.width")) != NULL)
        udata->sva_cfg.bit_width = atoi(str);
    else
        udata->sva_cfg.bit_width = SVA_BIT_WIDTH;
    pw_log_info("SVA config: model=%s confidence=%u mode=%s sr=%u ch=%u",
                udata->sva_cfg.model_path,
                udata->sva_cfg.confidence_level,
                udata->sva_cfg.mode,
                udata->sva_cfg.sample_rate,
                udata->sva_cfg.channels);
}

void pw_pal_sva_autostart(struct pw_userdata *udata)
{
    /* Auto-load model if path provided in module args */
    if (udata->sva_state == SVA_STATE_IDLE && udata->sva_cfg.model_path[0] != '\0') {
        int rc = sva_load_sound_model(udata);
        if (rc != 0) {
            pw_log_error("SVA: Model load failed rc=%d, waiting for pw-voiceui", rc);
            return;  /* module alive, stream registered, retry via param_changed */
        }
        pw_pal_sva_set_state(udata, SVA_STATE_LOADED);
        pw_log_warn("SVA: Sound model LOADED to ADSP successfully");
        rc = sva_set_recognition_config(udata);
        if (rc != 0) {
            pw_log_error("SVA: RECOGNITION_CONFIG FAILED rc=%d", rc);
            pal_stream_close(udata->sva_pal_handle);
            udata->sva_pal_handle = NULL;
    return;
        }
        
        /* ──── END Recognition Config ──── */
        /* Start recognition */
        rc = pal_stream_start(udata->sva_pal_handle);
        if (rc != 0) {
            pw_log_error("SVA: pal_stream_start FAILED rc=%d", rc);
            pal_stream_close(udata->sva_pal_handle);
            udata->sva_pal_handle = NULL;
    return;
        }
        pw_pal_sva_set_state(udata, SVA_STATE_ACTIVE);
        pw_log_warn("SVA: Recognition STARTED — listening for keyword");
    } else {
        pw_log_warn("SVA: No model path — waiting for runtime trigger via pw-voiceui");
    }
}

void pw_pal_sva_set_props(struct pw_userdata *udata, const struct spa_pod *param)
{
    struct spa_pod_object *obj = (struct spa_pod_object *)param;
    struct spa_pod_prop *prop;
    bool model_path_updated = false;
    SPA_POD_OBJECT_FOREACH(obj, prop) {
        if (prop->key == SPA_PROP_params) {
            const struct spa_pod *iter;
            const struct spa_pod *params_struct = &prop->value;
            if (!spa_pod_is_struct(params_struct))
                continue;
            SPA_POD_STRUCT_FOREACH(params_struct, iter) {
                const char *key;
                if (spa_pod_get_string(iter, &key) < 0)
                    break;
                const struct spa_pod *value = spa_pod_next(iter);
                if (!value)
                    break;
                const char *str_val;
                int32_t int_val;
                if (spa_streq(key, "sva.sound.model.path") || spa_streq(key, "sva.model.path")) {
                    if (spa_pod_get_string(value, &str_val) == 0) {
                        snprintf(udata->sva_cfg.model_path, sizeof(udata->sva_cfg.model_path), "%s", str_val);
                        model_path_updated = true;
                    }
                } else if (spa_streq(key, "sva.confidence.level")) {
                    if (spa_pod_get_int(value, &int_val) == 0)
                        udata->sva_cfg.confidence_level = int_val;
                    else if (spa_pod_get_string(value, &str_val) == 0)
                        udata->sva_cfg.confidence_level = atoi(str_val);
                } else if (spa_streq(key, "sva.lab.duration")) {
                    if (spa_pod_get_int(value, &int_val) == 0)
                        udata->sva_cfg.lab_duration = int_val;
                } else if (spa_streq(key, "sva.lab.enabled")) {
                    if (spa_pod_get_string(value, &str_val) == 0)
                        udata->sva_cfg.lab_enabled = spa_streq(str_val, "true");
                } else if (spa_streq(key, "sva.mode")) {
                    if (spa_pod_get_string(value, &str_val) == 0)
                        snprintf(udata->sva_cfg.mode, sizeof(udata->sva_cfg.mode), "%s", str_val);
                } else if (spa_streq(key, "sva.reset")) {
                   bool val = false;
                   if (spa_pod_get_bool(value, &val) == 0 && val) {
                      pw_log_warn("SVA: sva.reset requested — releasing PAL resources");
                      pw_pal_close_stream(udata);
                      pw_pal_sva_set_state(udata, SVA_STATE_IDLE);
                      return;
                    }
               } else if (spa_streq(key, "sva.restart")) {
                   bool val = false;
                   if (spa_pod_get_bool(value, &val) == 0 && val) {
                      if (udata->sva_pal_handle &&
                          (udata->sva_state == SVA_STATE_DETECTED ||
                           udata->sva_state == SVA_STATE_ACTIVE)) {
                          pw_log_warn("SVA: sva.restart requested — restarting "
                                      "recognition, model stays loaded");
                          int rc = pal_stream_start(udata->sva_pal_handle);
                          if (rc == 0) {
                              pw_pal_sva_set_state(udata, SVA_STATE_ACTIVE);
                              pw_log_warn("SVA: Recognition RESTARTED");
                          } else {
                              pw_log_error("SVA: sva.restart FAILED rc=%d", rc);
                          }
                      } else {
                          pw_log_warn("SVA: sva.restart requested but no model "
                                      "loaded (state=%d) — ignoring", udata->sva_state);
                      }
                      return;
                    }
               }
                iter = value;
            }
        }
    }
    pw_log_warn("SVA: Props received via pw_stream param_changed");
    pw_log_warn("SVA:   model.path = %s", udata->sva_cfg.model_path[0] ? udata->sva_cfg.model_path : "(not set)");
    pw_log_warn("SVA:   confidence = %u", udata->sva_cfg.confidence_level);
    /* Trigger model load if IDLE and path is set; if a new model path
     * arrives while a previous session is LOADED/ACTIVE/DETECTED,
     * release it first instead of silently ignoring the request. */
    if (model_path_updated && udata->sva_cfg.model_path[0] != '\0' &&
        udata->sva_state != SVA_STATE_IDLE) {
        pw_log_warn("SVA: New model path received while active (state=%d) — "
                    "releasing previous session before reload", udata->sva_state);
        pw_pal_close_stream(udata);
        pw_pal_sva_set_state(udata, SVA_STATE_IDLE);
    }
    if (udata->sva_state == SVA_STATE_IDLE && udata->sva_cfg.model_path[0] != '\0') {
        int rc = sva_load_sound_model(udata);
        if (rc == 0) {
            pw_pal_sva_set_state(udata, SVA_STATE_LOADED);
            rc = sva_set_recognition_config(udata);
            if (rc != 0) {
                pw_log_error("SVA: RECOGNITION_CONFIG FAILED rc=%d", rc);
                pal_stream_close(udata->sva_pal_handle);
                udata->sva_pal_handle = NULL;
                return;
            }
            rc = pal_stream_start(udata->sva_pal_handle);
            if (rc == 0) {
                pw_pal_sva_set_state(udata, SVA_STATE_ACTIVE);
                pw_log_warn("SVA: Recognition STARTED");
            }
        }
    }
}

void pw_pal_sva_teardown(struct pw_userdata *udata)
{
    if (udata->sva_pal_handle) {
        pal_stream_stop(udata->sva_pal_handle);
        pal_stream_close(udata->sva_pal_handle);
        udata->sva_pal_handle = NULL;
    }
    udata->sva_rt.lab_draining = false;
    if (udata->sva_rt.lab_dump_fp) {
        fclose(udata->sva_rt.lab_dump_fp);
        udata->sva_rt.lab_dump_fp = NULL;
        pw_log_warn("[SVA] LAB dump: file closed (stream torn down "
                    "mid-drain, %u/%u bytes captured)",
                    udata->sva_rt.lab_bytes_read, udata->sva_rt.lab_bytes_total);
    }
}

void pw_pal_sva_free(struct pw_userdata *udata)
{
    if (udata->sva_cfg.model_data) {
        free(udata->sva_cfg.model_data);
        udata->sva_cfg.model_data = NULL;
    }
}
