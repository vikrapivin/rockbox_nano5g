#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
#   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
#   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
#                     \/            \/     \/    \/            \/
#
# Copyright (C) 2026 by Viktor Krapivin
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.
#
# This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
# KIND, either express or implied.
#

NVDIR := $(APPSDIR)/plugins/nanovideo
NVBUILD := $(BUILDDIR)/apps/plugins/nanovideo
NVFF := $(BUILDDIR)/lib/ffmpeg
NV_SRC := $(call preprocess,$(NVDIR)/SOURCES)
NV_OBJ := $(call c2obj,$(NV_SRC)) $(NVBUILD)/nv.o $(NVBUILD)/hardware.o $(NVBUILD)/mp4v.o $(NVBUILD)/libc.o
OTHER_SRC += $(NV_SRC)
NV_FFLIBS := $(foreach lib,avformat avcodec swscale swresample avutil,$(NVFF)/lib$(lib)/lib$(lib).a)
NV_ARCHIVES := $(NV_FFLIBS) $(NVFF)/libdav1d/libdav1d.a $(NVFF)/libz/libz.a
NV_WRAP := malloc calloc realloc free memalign _malloc_r _calloc_r _realloc_r _free_r getenv gettimeofday
NV_LINK := $(foreach sym,$(NV_WRAP),-Wl,--wrap=$(sym)) -Wl,--start-group $(NV_ARCHIVES) -lm -lc -lnosys -lgcc -Wl,--end-group
NV_CFLAGS := -mcpu=arm1176jz-s -mno-unaligned-access -mfloat-abi=soft -std=c17 -fno-strict-aliasing -Os -ffunction-sections -fdata-sections -I$(NVFF) -I$(NVFF)/ffmpeg-7.1.5 -I$(NVFF)/ffmpeg-7.1.5/compat/atomics/dummy -isystem $(dir $(shell $(CC) -print-file-name=libc.a))../include

ROCKS += $(NVBUILD)/nanovideo.ovl

# ---- libraries: zlib, dav1d (single owner) and a decode-only FFmpeg, from the pinned
# archives in lib/. Each is unpacked and built under $(NVFF).
FFDIR := $(ROOTDIR)/lib/ffmpeg
DAVDIR := $(ROOTDIR)/lib/dav1d
ZDIR := $(ROOTDIR)/lib/zlib
NVLIBCFLAGS := -mcpu=arm1176jz-s -mno-unaligned-access -mfloat-abi=soft
NVNEWLIB := $(dir $(shell $(CC) -print-file-name=libc.a))../include
NVNEWLIBINC := $(if $(wildcard $(NVNEWLIB)/newlib.h),-isystem $(NVNEWLIB))
NVJOBS ?= 4

# zlib
ZB := $(NVFF)/libz
ZSRC := $(ZB)/zlib-1.4
Z_OBJS := $(addprefix $(ZB)/,$(addsuffix .o,adler32 crc32 inflate inftrees inffast zutil uncompr))
Z_FLAGS := -O2 -std=c99 -ffunction-sections -fdata-sections -fno-strict-aliasing -fno-unwind-tables \
    -fno-asynchronous-unwind-tables -DZ_PREFIX -I$(ZSRC) $(NVLIBCFLAGS) -marm $(NVNEWLIBINC)

$(ZB)/unpacked.stamp: $(ZDIR)/zlib-1.4.tar.xz
	$(SILENT)rm -rf $(ZB) && mkdir -p $(ZB)
	$(SILENT)echo "4f11c512053d7bab8d9e9b89bde3575add3e4c50a383b42ef6cb837035fc5a7c  $<" | sha256sum -c - >/dev/null
	$(call PRINTS,TAR zlib)tar xf $< -C $(ZB)
	$(SILENT)touch $@

$(ZSRC)/%.c: $(ZB)/unpacked.stamp ;
.SECONDARY: $(foreach f,adler32 crc32 inflate inftrees inffast zutil uncompr,$(ZSRC)/$(f).c)

$(ZB)/%.o: $(ZSRC)/%.c
	$(call PRINTS,CC zlib/$(<F))$(CC) $(Z_FLAGS) -c $< -o $@

$(ZB)/libz.a: $(Z_OBJS)
	$(SILENT)rm -f $@
	$(call PRINTS,AR libz.a)$(AR) rcs $@ $^
	$(SILENT)cp $(ZSRC)/zlib.h $(ZSRC)/zconf.h $(ZB)/

# dav1d
DB := $(NVFF)/libdav1d
DSRC := $(DB)/dav1d-1.5.3
D_BASE := cdf cpu ctx data decode dequant_tables getbits intra_edge itx_1d lf_mask lib log mem msac obu \
    pal picture qm ref refmvs scan tables thread_task warpmv wedge
D_TMPL := cdef_apply_tmpl cdef_tmpl fg_apply_tmpl filmgrain_tmpl ipred_prepare_tmpl ipred_tmpl itx_tmpl \
    lf_apply_tmpl loopfilter_tmpl looprestoration_tmpl lr_apply_tmpl mc_tmpl recon_tmpl
D_OBJ_BASE := $(addprefix $(DB)/,$(addsuffix .o,$(D_BASE)))
D_OBJ_8 := $(addprefix $(DB)/,$(addsuffix 8.o,$(D_TMPL)))
D_OBJ_16 := $(addprefix $(DB)/,$(addsuffix 16.o,$(D_TMPL)))
D_OBJS := $(D_OBJ_BASE) $(D_OBJ_8) $(D_OBJ_16) $(DB)/single.o
D_PTHREAD := $(shell grep -o '^int pthread_[A-Za-z0-9_]*' $(DAVDIR)/single.c | cut -c5-)
D_FLAGS := -DNDEBUG -O3 -std=c11 -fno-strict-aliasing -ffunction-sections -fdata-sections \
    -I$(DB) -I$(DSRC) -I$(DSRC)/include $(foreach f,$(D_PTHREAD),-D$(f)=dav1d_single_$(f)) \
    $(NVLIBCFLAGS) -I$(DB)/compat

$(DB)/unpacked.stamp: $(DAVDIR)/dav1d-1.5.3.tar.xz $(DAVDIR)/single-owner.patch $(DAVDIR)/config.h $(DAVDIR)/pthread.h
	$(SILENT)rm -rf $(DB) && mkdir -p $(DB)/compat
	$(SILENT)echo "732010aa5ef461fa93355ed2c6c5fedb48ddc4b74e697eaabe8907eaeb943011  $<" | sha256sum -c - >/dev/null
	$(call PRINTS,TAR dav1d)tar xf $< -C $(DB)
	$(SILENT)cd $(DSRC) && patch -s -p1 -i $(DAVDIR)/single-owner.patch
	$(SILENT)cp $(DAVDIR)/config.h $(DB)/config.h
	$(SILENT)cp $(DAVDIR)/pthread.h $(DB)/compat/pthread.h
	$(SILENT)echo '#define DAV1D_VERSION "1.5.3-rockbox-single"' > $(DB)/vcs_version.h
	$(SILENT)touch $@

$(DSRC)/src/%.c: $(DB)/unpacked.stamp ;
.SECONDARY: $(foreach f,$(D_BASE) $(D_TMPL),$(DSRC)/src/$(f).c)

$(D_OBJ_BASE): $(DB)/%.o: $(DSRC)/src/%.c
	$(call PRINTS,CC dav1d/$(<F))$(CC) $(D_FLAGS) -c $< -o $@
$(D_OBJ_8): $(DB)/%8.o: $(DSRC)/src/%.c
	$(call PRINTS,CC dav1d/$(<F) 8)$(CC) $(D_FLAGS) -DBITDEPTH=8 -c $< -o $@
$(D_OBJ_16): $(DB)/%16.o: $(DSRC)/src/%.c
	$(call PRINTS,CC dav1d/$(<F) 16)$(CC) $(D_FLAGS) -DBITDEPTH=16 -c $< -o $@
$(DB)/single.o: $(DAVDIR)/single.c $(DB)/unpacked.stamp
	$(call PRINTS,CC dav1d/single.c)$(CC) $(D_FLAGS) -c $< -o $@

$(DB)/libdav1d.a: $(D_OBJS)
	$(SILENT)rm -f $@
	$(call PRINTS,AR libdav1d.a)$(AR) rcs $@ $^
	$(SILENT)mkdir -p $(DB)/include && cp -r $(DSRC)/include/dav1d $(DB)/include/
	$(SILENT)mkdir -p $(DB)/pkgconfig && printf '%s\n' 'prefix=$(DB)' 'libdir=$${prefix}' \
	    'includedir=$${prefix}/include' 'Name: libdav1d' 'Description: Single-owner AV1 decoding library' \
	    'Version: 1.5.3' 'Libs: -L$${libdir} -ldav1d' 'Cflags: -I$${includedir}' > $(DB)/pkgconfig/dav1d.pc

# FFmpeg: unpacked, patched, configured for decoding only and built with its own makefiles
FSRC := $(NVFF)/ffmpeg-7.1.5
FF_PATCHES := $(addprefix $(FFDIR)/,transform-limit.patch nano5g-decoder.patch nano5g-armv6-h264qpel.patch \
    nano5g-armv6-h264dsp.patch nano5g-armv6-h264chroma.patch nano5g-armv6-h264weight.patch \
    nano5g-armv6-h264idct.patch vc1-parser-headers.patch aac-latm-fixed.patch truehd-single-substream.patch \
    legacy-keyframes.patch palette-seek.patch svq1-keyframes.patch rgb565-armv6-unroll.patch vp9-armv6.patch \
    nano5g-vp9-itxfm.patch hevc-armv6.patch probe-context.patch nano5g-mpeg4.patch)
FF_DECODERS := libdav1d,h264,hevc,wmv1,wmv2,wmv3,vc1,msmpeg4v1,msmpeg4v2,msmpeg4v3,rawvideo,flv,h263p,svq1,svq3,mpeg4,h263,mpeg1video,mpeg2video,mjpeg,cinepak,msrle,msvideo1,qtrle,rpza,smc,ffv1,huffyuv,ffvhuff,utvideo,theora,vp6,vp6f,vp6a,vp8,vp9,aac,aac_fixed,aac_latm,mp3,mp2,pcm_s16le,pcm_s16be,pcm_u8,pcm_s24le,pcm_s24be,pcm_s32le,pcm_s32be,pcm_f32le,pcm_f32be,adpcm_ima_qt,adpcm_ima_wav,adpcm_ms,adpcm_swf,vorbis,opus,flac,alac,ac3,ac3_fixed,eac3,dca,truehd,mlp,wmav1,wmav2,wmapro,wmalossless
FF_PARSERS := av1,h264,hevc,vc1,mpeg4video,mpegvideo,mjpeg,vp8,vp9,aac,aac_latm,mpegaudio,vorbis,opus,flac,ac3,dca,mlp
FF_DEMUXERS := mov,matroska,avi,mpegts,h264,hevc,ivf,flv,mpegps,mpegvideo,ogg,asf
FF_CONFIGURE := --disable-autodetect --disable-everything --disable-programs --disable-doc \
    --disable-network --disable-pthreads --disable-w32threads --disable-os2threads --disable-avdevice \
    --disable-avfilter --disable-postproc --disable-debug --optflags=-O2 --disable-runtime-cpudetect \
    --disable-symver --enable-avcodec --enable-avformat --enable-avutil --enable-swscale \
    --enable-swresample --enable-libdav1d --enable-zlib --pkg-config=pkg-config --pkg-config-flags=--static \
    --enable-decoder=$(FF_DECODERS) --enable-bsf=extract_extradata --enable-parser=$(FF_PARSERS) \
    --enable-demuxer=$(FF_DEMUXERS) --enable-cross-compile --target-os=none --arch=arm \
    --cpu=arm1176jz-s --cross-prefix=$(patsubst %gcc,%,$(CC)) --cc=$(CC) --disable-neon --disable-vfp \
    --disable-vfpv3
# GCC 14 turns these warnings into errors; FFmpeg trips some of them where
# uint32_t is unsigned long, as on arm-none-eabi
FF_CFLAGS := -DZ_PREFIX -I$(ZB) -ffunction-sections -fdata-sections -fno-unwind-tables -fno-strict-aliasing \
    -fno-asynchronous-unwind-tables $(NVLIBCFLAGS) $(NVNEWLIBINC) \
    -Wno-error=incompatible-pointer-types -Wno-error=int-conversion \
    -Wno-error=implicit-function-declaration -Wno-error=implicit-int
# FFmpeg's makefiles must not see Rockbox's compiler variables
FF_ENV := env -u CFLAGS -u CPPFLAGS -u LDFLAGS -u ASFLAGS -u CC -u AR -u AS -u LD -u RANLIB -u MAKEFLAGS -u MFLAGS

$(NVFF)/ffmpeg.stamp: $(FFDIR)/ffmpeg-7.1.5.tar.xz $(FF_PATCHES)
	$(SILENT)rm -rf $(FSRC) $(NVFF)/ffbuild $(NVFF)/config.h $(NVFF)/configuration.stamp $(NVFF)/built.stamp
	$(SILENT)mkdir -p $(NVFF)
	$(SILENT)echo "de668509caf9e35e3cd162473441fdb29538c6d96ed080292b3cf9e6fc5d558f  $<" | sha256sum -c - >/dev/null
	$(call PRINTS,TAR ffmpeg)tar xf $< -C $(NVFF)
	$(SILENT)cd $(FSRC) && for p in $(FF_PATCHES); do patch -s -p1 -i $$p || exit 1; done
	$(SILENT)touch $@

$(NVFF)/configuration.stamp: $(NVFF)/ffmpeg.stamp $(NVFF)/libz/libz.a $(NVFF)/libdav1d/libdav1d.a $(NVDIR)/nanovideo.make
	$(SILENT)if test -f $(NVFF)/ffbuild/config.mak; then $(FF_ENV) $(MAKE) -C $(NVFF) distclean >/dev/null; fi
	$(call PRINTS,CONFIGURE ffmpeg)cd $(NVFF) && $(FF_ENV) PKG_CONFIG_LIBDIR=$(DB)/pkgconfig \
	    $(FSRC)/configure $(FF_CONFIGURE) --extra-cflags="$(FF_CFLAGS)" \
	    --extra-ldflags="-L$(ZB) --specs=nosys.specs" >$(NVFF)/configure.log 2>&1 || { tail -50 $(NVFF)/configure.log; exit 1; }
	$(SILENT)touch $@

$(NVFF)/built.stamp: $(NVFF)/configuration.stamp
	$(call PRINTS,MAKE ffmpeg)$(FF_ENV) $(MAKE) -C $(NVFF) -j$(NVJOBS) $(foreach l,avformat avcodec swscale swresample avutil,lib$(l)/lib$(l).a) \
	    >$(NVFF)/build.log 2>&1 || { tail -50 $(NVFF)/build.log; exit 1; }
	$(SILENT)touch $@

$(NV_FFLIBS): $(NVFF)/built.stamp
	@test -f $@

$(NVBUILD)/nv.o: $(NVDIR)/nv.c $(NVDIR)/nv.h $(NVDIR)/hardware.h $(NVDIR)/halfscale.h $(NVDIR)/native420.h $(NVDIR)/nv12_matrix.h $(NVDIR)/nv12_rotate.h $(NVDIR)/yuv_rgb565.h $(APPSDIR)/plugins/lib/pixel_rotate.h $(NVFF)/built.stamp
	$(SILENT)mkdir -p $(NVBUILD)
	$(call PRINTS,CC nanovideo/nv.c)$(CC) $(NV_CFLAGS) -O3 -funroll-loops -Wall -Wextra -c $< -o $@

$(NVBUILD)/libc.o: $(NVDIR)/libc.c $(NVFF)/built.stamp
	$(call PRINTS,CC nanovideo/libc.c)$(CC) $(NV_CFLAGS) -c $< -o $@

$(NVBUILD)/%.o: $(NVDIR)/%.c $(NVDIR)/nv.h $(NVDIR)/port.h $(APPSDIR)/plugins/lib/media_clock.h
	$(SILENT)mkdir -p $(NVBUILD)
	$(call PRINTS,CC nanovideo/$(@F))$(CC) $(PLUGINFLAGS) -I$(ROOTDIR)/lib/tlsf/src -c $< -o $@

$(NVBUILD)/nanovideo.refmap: $(NV_OBJ) $(NV_ARCHIVES) $(TLSFLIB) $(PLUGIN_LIBS) $(PLUGIN_CRT0) $(OVERLAYREF_LDS)
	$(call PRINTS,LD nanovideo.refelf)$(CC) $(PLUGINFLAGS) -o $(NVBUILD)/nanovideo.refelf $(filter %.o,$^) $(TLSFLIB) $(PLUGIN_LIBS) $(NV_LINK) -T$(OVERLAYREF_LDS) -Wl,--gc-sections -Wl,-Map,$@ $(GLOBAL_LDOPTS)

$(NVBUILD)/nanovideo.link: $(NVBUILD)/nanovideo.refmap $(PLUGIN_LDS)
	$(call PRINTS,PP $(@F))$(call preprocess2file,$(PLUGIN_LDS),$@,-DPLUGIN -DOVERLAY_OFFSET=$(shell $(TOOLSDIR)/ovl_offset.pl $(NVBUILD)/nanovideo.refelf))

$(NVBUILD)/nanovideo.ovl: $(NV_OBJ) $(NV_ARCHIVES) $(TLSFLIB) $(NVBUILD)/nanovideo.link
	$(call PRINTS,LD $(@F))$(CC) $(PLUGINFLAGS) -o $(NVBUILD)/nanovideo.elf $(filter %.o,$^) $(TLSFLIB) $(PLUGIN_LIBS) $(NV_LINK) -T$(NVBUILD)/nanovideo.link -Wl,--gc-sections -Wl,-Map,$(NVBUILD)/nanovideo.map $(GLOBAL_LDOPTS)
	$(SILENT)$(call objcopy_plugin,$(NVBUILD)/nanovideo.elf,$@)

$(NVBUILD)/mp4v.o: $(NVDIR)/mp4v.c $(NVDIR)/mp4v.h $(NVDIR)/hardware.h $(FIRMDIR)/export/nano5g-mp4v.h $(NVFF)/built.stamp
	$(call PRINTS,CC nanovideo/mp4v.c)$(CC) $(NV_CFLAGS) -O2 -Wall -Wextra -c $< -o $@
$(NVBUILD)/hardware.o: $(NVDIR)/hardware.c $(NVDIR)/hardware.h $(NVDIR)/mp4v.h $(FIRMDIR)/export/nano5g-avc.h $(NVFF)/built.stamp
	$(call PRINTS,CC nanovideo/hardware.c)$(CC) $(NV_CFLAGS) -O2 -Wall -Wextra -c $< -o $@
