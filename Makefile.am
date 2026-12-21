pkgconfigdir = $(libdir)/pkgconfig
pkgconfig_DATA = pw-pal.pc
EXTRA_DIST = $(pkgconfig_DATA)

AM_CFLAGS = -Wno-unused-parameter -Wno-unused-result

lib_LTLIBRARIES      = libpipewire-module-pal.la
libpipewire_module_pal_la_SOURCES   = src/pw-pal-plugin.c src/pw-pal-plugin.h \
				      src/pw-pal-card.c src/pw-pal-card.h \
				      src/pw-pal-target.c src/pw-pal-target.h \
				      src/pw-pal-sva.h src/pw-pal-doa.h
libpipewire_module_pal_la_CFLAGS = $(AM_CFLAGS) $(PALHEADERS_CFLAGS) @PIPEWIRE_CFLAGS@ @AAC_OBJECT_TYPE_CFLAGS@
libpipewire_module_pal_la_LDFLAGS   = -shared -avoid-version
libpipewire_module_pal_la_LIBADD   = -ltinyalsa -ldl -lexpat -lpal -lagm

if ENABLE_VOICE_UI
libpipewire_module_pal_la_SOURCES += src/pw-pal-sva.c
libpipewire_module_pal_la_CFLAGS += -DHAVE_PAL_VOICE_UI=1 $(VUIINTFHEADER_CFLAGS)
endif

if ENABLE_FNN_DOA
libpipewire_module_pal_la_SOURCES += src/pw-pal-doa.c
libpipewire_module_pal_la_CFLAGS += -DHAVE_PAL_FNN_DOA=1 $(SPF_CFLAGS)
endif

install-exec-hook:
	mkdir -p $(DESTDIR)/usr/lib/pipewire-0.3
	$(INSTALL_PROGRAM) .libs/libpipewire-module-pal.so $(DESTDIR)/usr/lib/pipewire-0.3/
	rm -f $(DESTDIR)/usr/lib/libpipewire-module-pal.so

install-data-hook:
	mkdir -p $(DESTDIR)/usr/share/pipewire/pipewire.conf.d/
	mkdir -p $(DESTDIR)/usr/share/pipewire/pipewire-pulse.conf.d/
	mkdir -p $(DESTDIR)/usr/share/wireplumber/wireplumber.conf.d/
	mkdir -p $(DESTDIR)/usr/share/wireplumber/scripts/device/
	$(INSTALL_DATA) $(srcdir)/configs/pw-pal-card.conf $(DESTDIR)/usr/share/pipewire/pipewire.conf.d/
	$(INSTALL_DATA) $(srcdir)/configs/pw-pal-targets.conf $(DESTDIR)/usr/share/pipewire/pipewire.conf.d/
	$(INSTALL_DATA) $(srcdir)/configs/pw-pal-rates.conf $(DESTDIR)/usr/share/pipewire/pipewire.conf.d/
	$(INSTALL_DATA) $(srcdir)/configs/pal-compress-offload-sink.conf $(DESTDIR)/usr/share/pipewire/pipewire-pulse.conf.d/
	$(INSTALL_DATA) $(srcdir)/configs/wireplumber/50-pal-keep-route.conf $(DESTDIR)/usr/share/wireplumber/wireplumber.conf.d/
	$(INSTALL_DATA) $(srcdir)/configs/wireplumber/51-pal-no-dsp.conf $(DESTDIR)/usr/share/wireplumber/wireplumber.conf.d/
	$(INSTALL_DATA) $(srcdir)/configs/wireplumber/52-pal-prefer-card.conf $(DESTDIR)/usr/share/wireplumber/wireplumber.conf.d/
	$(INSTALL_DATA) $(srcdir)/configs/wireplumber/pal-keep-route.lua $(DESTDIR)/usr/share/wireplumber/scripts/device/
	$(INSTALL_DATA) $(srcdir)/configs/wireplumber/pal-prefer-card.lua $(DESTDIR)/usr/share/wireplumber/scripts/device/
