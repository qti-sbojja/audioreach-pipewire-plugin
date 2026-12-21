/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* FNN+ direction-of-arrival polling of a capture node, published as PipeWire metadata.  The
 * code needs the spf headers; without HAVE_PAL_FNN_DOA the functions are empty. */

#ifndef PW_PAL_DOA_H
#define PW_PAL_DOA_H

#include "pw-pal-plugin.h"

#ifdef HAVE_PAL_FNN_DOA

void pw_pal_doa_init(void);
void pw_pal_doa_create(struct pw_userdata *udata);
void pw_pal_doa_destroy(struct pw_userdata *udata);

#else

static inline void pw_pal_doa_init(void) {}
static inline void pw_pal_doa_create(struct pw_userdata *udata) {}
static inline void pw_pal_doa_destroy(struct pw_userdata *udata) {}

#endif

#endif /* PW_PAL_DOA_H */
