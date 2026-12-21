/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* Voice UI (sound trigger) node of the PAL module.  The code needs the vui-intf-header
 * headers of PAL; without HAVE_PAL_VOICE_UI the functions are empty and the module refuses
 * to create a Voice UI node. */

#ifndef PW_PAL_SVA_H
#define PW_PAL_SVA_H

#include "pw-pal-plugin.h"

#ifdef HAVE_PAL_VOICE_UI

#define PW_PAL_HAVE_VOICE_UI 1

void pw_pal_sva_init(void);
/* read the sva.* arguments of the module and set the defaults */
void pw_pal_sva_parse_args(struct pw_userdata *udata, const struct pw_properties *props);
/* load the sound model and start recognition when the arguments name a model */
void pw_pal_sva_autostart(struct pw_userdata *udata);
/* the Props that pw-voiceui and pw-cli write to the node */
void pw_pal_sva_set_props(struct pw_userdata *udata, const struct spa_pod *param);
/* a Props with an empty params struct, so the Props enumeration of the node succeeds */
void pw_pal_sva_props_publish(struct pw_userdata *udata);
void pw_pal_sva_set_state(struct pw_userdata *udata, enum sva_state next_state);
/* stop and close the PAL stream of the node, end a running LAB drain */
void pw_pal_sva_teardown(struct pw_userdata *udata);
void pw_pal_sva_free(struct pw_userdata *udata);

#else

#define PW_PAL_HAVE_VOICE_UI 0

static inline void pw_pal_sva_init(void) {}
static inline void pw_pal_sva_parse_args(struct pw_userdata *udata,
		const struct pw_properties *props) {}
static inline void pw_pal_sva_autostart(struct pw_userdata *udata) {}
static inline void pw_pal_sva_set_props(struct pw_userdata *udata,
		const struct spa_pod *param) {}
static inline void pw_pal_sva_props_publish(struct pw_userdata *udata) {}
static inline void pw_pal_sva_set_state(struct pw_userdata *udata,
		enum sva_state next_state) {}
static inline void pw_pal_sva_teardown(struct pw_userdata *udata) {}
static inline void pw_pal_sva_free(struct pw_userdata *udata) {}

#endif

#endif /* PW_PAL_SVA_H */
