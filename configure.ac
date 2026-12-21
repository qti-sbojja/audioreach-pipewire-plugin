# Process this file with autoconf to produce a configure script

# Requires autoconf tool later than 2.61
AC_PREREQ(2.69)
# Initialize the smwrapper package version 1.0.0
AC_INIT([pw-pal],1.1.2)
# Does not strictly follow GNU Coding standards
AM_INIT_AUTOMAKE([foreign subdir-objects])

# Checks for programs.
AC_PROG_CC
AM_PROG_CC_C_O
AC_PROG_CXX
AC_PROG_LIBTOOL
AC_PROG_AWK
AC_PROG_CPP
AC_PROG_INSTALL
AC_PROG_LN_S
AC_PROG_MAKE_SET
PKG_PROG_PKG_CONFIG

PKG_CHECK_MODULES([AGM], [agm])
AC_SUBST([AGM_CFLAGS])
AC_SUBST([AGM_LIBS])

PKG_CHECK_MODULES([PIPEWIRE], [libpipewire-0.3])
AC_SUBST([PIPEWIRE_CFLAGS])

save_CPPFLAGS="$CPPFLAGS"
CPPFLAGS="$CPPFLAGS $PIPEWIRE_CFLAGS"
AAC_OBJECT_TYPE_CFLAGS=""
AC_CHECK_MEMBER([struct spa_audio_info_aac.audio_object_type],
    [AAC_OBJECT_TYPE_CFLAGS="-DHAVE_SPA_AUDIO_INFO_AAC_AUDIO_OBJECT_TYPE=1"],
    [],
    [[#include <spa/param/audio/aac.h>]])
CPPFLAGS="$save_CPPFLAGS"
AC_SUBST([AAC_OBJECT_TYPE_CFLAGS])

PKG_CHECK_MODULES([PALHEADERS], [pal-headers])
AC_SUBST([PALHEADERS_CFLAGS])

# Voice UI (sound trigger) node: needs the vui-intf-header package of PAL.
AC_ARG_ENABLE([voice-ui],
    [AS_HELP_STRING([--enable-voice-ui],
        [build the Voice UI node, needs vui-intf-header @<:@default=auto@:>@])],
    [], [enable_voice_ui=auto])
have_voice_ui=no
AS_IF([test "x$enable_voice_ui" != xno],
    [PKG_CHECK_MODULES([VUIINTFHEADER], [vui-intf-header],
        [have_voice_ui=yes],
        [AS_IF([test "x$enable_voice_ui" = xyes],
            [AC_MSG_ERROR([--enable-voice-ui needs the vui-intf-header package])])])])
AM_CONDITIONAL([ENABLE_VOICE_UI], [test "x$have_voice_ui" = xyes])
AC_SUBST([VUIINTFHEADER_CFLAGS])

# FNN+ direction-of-arrival metadata of the capture nodes: needs the spf headers.
AC_ARG_ENABLE([fnn-doa],
    [AS_HELP_STRING([--enable-fnn-doa],
        [publish the FNN+ direction of arrival, needs spf @<:@default=auto@:>@])],
    [], [enable_fnn_doa=auto])
have_fnn_doa=no
AS_IF([test "x$enable_fnn_doa" != xno],
    [PKG_CHECK_MODULES([SPF], [spf],
        [have_fnn_doa=yes],
        [AS_IF([test "x$enable_fnn_doa" = xyes],
            [AC_MSG_ERROR([--enable-fnn-doa needs the spf package])])])])
AM_CONDITIONAL([ENABLE_FNN_DOA], [test "x$have_fnn_doa" = xyes])
AC_SUBST([SPF_CFLAGS])

AC_CONFIG_FILES([ Makefile pw-pal.pc ])
AC_OUTPUT

AC_MSG_NOTICE([Voice UI node:        $have_voice_ui])
AC_MSG_NOTICE([FNN+ DOA metadata:    $have_fnn_doa])
