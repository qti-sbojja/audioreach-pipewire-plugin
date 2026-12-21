/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* Definitions shared by the files of the PAL module: the per-node state. */

#ifndef PW_PAL_PLUGIN_H
#define PW_PAL_PLUGIN_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <pthread.h>

#include <spa/param/audio/raw.h>
#include <spa/param/audio/format-utils.h>
#include <pipewire/impl.h>

#include <PalApi.h>
#include <PalDefs.h>

#include "pw-pal-card.h"

#define PW_DEFAULT_SAMPLE_FORMAT "S16"
#define PW_DEFAULT_SAMPLE_RATE 48000
#define PW_DEFAULT_SAMPLE_CHANNELS 2
#define PW_DEFAULT_SAMPLE_POSITION "[ FL FR ]"
#define PW_DEFAULT_BUFFER_DURATION_MS 25
#define DOA_POLL_INTERVAL_MS 100
#define WORD_LENGTH 7
#define PW_LOW_LATENCY_BUFFER_DURATION_MS 5
#define PW_DEEP_BUFFER_BUFFER_DURATION_MS 20
#define MAX_NAME_LENGTH 20
#define MAX_DEVICES PW_PAL_CARD_MAX_PAL_DEVICES
#define PW_DEFAULT_CAPTURE_QUANTUM_FRAMES 1024
#define SVA_DEBUG_DUMP_LOCATION "/tmp"
#define PW_PAL_IO_RING_FRAMES 32768     /* frames of a sink's writer ring */
#define PW_PAL_IO_CAPTURE_READS 8       /* reads of a source's ring */
#define PW_PAL_MAX_PCM_CHANNELS 8
#define SVA_LAB_READ_CHUNK 4096
#define SVA_SOURCE_BUF_SIZE 512
#define SVA_SOURCE_BUF_COUNT 8
#define SVA_BIT_WIDTH 16
#define SVA_SAMPLE_RATE 16000
#define SVA_LAB_DURATION 2000
#define SVA_FRAME_SIZE_BYTES 2
#define SVA_PHRASE_ID 1
#define SVA_NUM_SOUND_MODELS 3
#define SVA_PDK_CONFIDENCE_LEVEL 40
#define SVA_PDK_CONFIDENCE_LEVEL_DEFAULT 60
#define SVA_HIST_BUFFER_DURATION_MSEC 1750
#define SVA_PREROLL_DURATION_MSEC 250
#define ST_CONFIG_VERSION_V2 0x2


enum sva_state{
        SVA_STATE_IDLE = 0,
        SVA_STATE_LOADED,
        SVA_STATE_ACTIVE,
        SVA_STATE_DETECTED,
};

struct sva_config {
    char model_path[256];       // sva.sound.model.path
    uint8_t *model_data;        // loaded binary (malloc'd)
    uint32_t model_size;        // computed from stat()
    uint32_t confidence_level;  // sva.confidence.level (0-100)
    uint32_t lab_duration;      // sva.lab.duration (ms, default 2000)
    bool lab_enabled;           // sva.lab.enabled (default true)
    char mode[8];               // sva.mode ("LPI" / "NLPI")
    uint32_t sample_rate;       // sva.sample.rate (default 16000)
    uint32_t channels;          // sva.channels (default 1)
    uint32_t bit_width;         // sva.bit.width (default 16)
};

struct sva_runtime {
      bool detection_pending;         // set by PAL callback
      uint32_t detection_confidence;  // from detection event
      uint64_t kwd_start_ts;          // keyword start timestamp
      uint64_t kwd_end_ts;            // keyword end timestamp
      bool lab_draining;              // true while draining LAB buffer post-detection
      uint32_t lab_bytes_read;        // bytes drained so far
      uint32_t lab_bytes_total;       // target bytes = lab_duration worth of PCM
      FILE *lab_dump_fp;              // raw PCM dump of LAB drain, for debug/verification
};


struct pw_pal_io;

struct pw_userdata {
    struct pw_context *context;

    struct pw_properties *props;

    struct pw_impl_module *module;

    struct spa_hook module_listener;

    struct pw_core *core;
    struct spa_hook core_proxy_listener;
    struct spa_hook core_listener;

    struct pw_properties *stream_props;
    struct pw_stream *stream;
    struct spa_hook stream_listener;
    struct spa_audio_info_raw info;
    uint32_t frame_size;
    struct spa_audio_info format;

    /* PAL opens with the negotiated format; audio.rate, audio.channels and audio.format
     * in the node properties pin a field.  Not for Voice UI and compressed offload. */
    bool follow_format;
    bool pin_rate, pin_channels, pin_format;

    unsigned int do_disconnect:1;

    pal_stream_handle_t *stream_handle;
    struct pal_device *pal_device;
    struct pal_stream_attributes *stream_attributes;
    bool isplayback;
    pal_stream_type_t stream_type;
    pal_device_id_t pal_device_id[MAX_DEVICES];
    uint32_t no_of_devices;
    bool is_offload;

    /* Card routing: a route changes only the PAL devices, never the stream type.
     * pal_device_*: devices the route wants; active_*: devices the stream runs on;
     * switch_pending: a switch that came in during pal_stream_start(), applied by the
     * starter.  stream_lock is never held across pal_stream_start(). */
    struct pw_pal_card_binding *card_binding;
    pthread_mutex_t stream_lock;
    bool switch_pending;
    bool switcher_running;
    pal_device_id_t active_device_id[MAX_DEVICES];
    uint32_t active_no_of_devices;

    /* Volume last set on the node, kept under stream_lock and sent to PAL when the stream
     * has started and on every change.  vol_set: received; vol_master, vol_ch[vol_n_ch],
     * vol_mute: Props volume, channelVolumes, mute. */
    bool            vol_set;
    bool            vol_mute;
    float           vol_master;
    uint32_t        vol_n_ch;
    float           vol_ch[SPA_AUDIO_MAX_CHANNELS];

    pal_audio_fmt_t  codec_aud_fmt_id;
    uint32_t         codec_spa_subtype;
    uint32_t         codec_sample_rate;
    uint32_t         codec_channels;
    uint32_t         codec_bit_rate;
    uint32_t         codec_aac_audio_object_type;

    size_t source_buf_size;
    size_t source_buf_count;
    size_t sink_buf_size;
    size_t sink_buf_count;
    /* IO_Buffers area of a capture node's port (NULL without a link); see
     * pw_pal_capture_reset_io(). */
    struct spa_io_buffers *buf_io;
    bool pal_ready;
    bool pal_wait_logged;

    struct spa_source *jack_src;
    struct spa_source *vol_event;   /* publishes the volume Props on the main loop */
    /* Deferred open (pw_pal_start_deferred()): start_event runs the start on the main loop
     * when the closers are done; start_waiting and start_next place the node in
     * pw_pal_start_waiters.  Guarded by pw_pal_closers_lock. */
    struct spa_source *start_event;
    struct pw_userdata *start_next;
    bool start_waiting;
    int jack_fd;
    char jack_name[MAX_NAME_LENGTH];

    volatile bool   stream_ready;     /* set true once pal_stream_start returns */
    volatile bool   stop_requested;   /* set true when stream must stop */
    uint32_t        open_gen;         /* bumped on every pal_stream_open, under stream_lock */

    /* this node holds one reference taken by pal_init(), to be given back with pal_deinit() */
    bool            pal_inited;

    /* Writer (sink) or reader (source) thread of a PCM node: process() only copies between
     * its buffer and a ring.  Set under stream_lock, used by process() under io_lock.  The
     * offload sink writes from process(). */
    struct pw_pal_io *io;
    pthread_mutex_t io_lock;

    /* Pause, resume, flush and drain of the open playback stream, run by the control thread
     * (pw_pal_pctl_thread()), never on the main loop.  A node that leaves STREAMING keeps
     * its stream open and paused.  Under stream_lock; pal_stream_open() resets all but
     * pause_enabled (property pal.pause) and no_pal_pause (a pause or resume failed: close
     * on pause).  want_paused, pal_paused: wanted and actual state; flush_req, drain_req:
     * pending commands.  wr_lock: held by an offload process() across pal_stream_write(). */
    bool            pause_enabled;
    bool            no_pal_pause;
    bool            want_paused;
    bool            pal_paused;
    bool            flush_req;
    bool            drain_req;
    bool            pctl_running;
    pthread_mutex_t wr_lock;

    bool is_sva;
    enum sva_state sva_state;           
    pal_stream_handle_t *sva_pal_handle;
    struct sva_config sva_cfg;
    struct sva_runtime sva_rt;    
    

    /* FNN+ DOA polling via metadata */
    struct pw_impl_metadata *doa_metadata;
    struct spa_hook          doa_ctrl_listener;
    struct spa_source       *doa_timer;
    uint32_t                 doa_poll_interval_ms;
};

#endif /* PW_PAL_PLUGIN_H */
