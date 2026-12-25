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

#
# Original encoder-core control program: ARMv4T code for the
# ARM7TDMI-class core inside the video encoder, linked at its local address 0.
# Produces $(BUILDDIR)/nano5g-venc.bin, which the camera encoder loads from
# .rockbox/codecs/ (tools/buildzip.pl packages it when present).
VENCDIR := $(FIRMDIR)/target/arm/s5l8702/ipodnano5g/venc
VENCBUILD := $(BUILDDIR)/venc
VENC_SRC := $(VENCDIR)/crt0.S $(VENCDIR)/main.c $(VENCDIR)/codec.c $(VENCDIR)/writer.c
VENC_HDR := $(VENCDIR)/hw.h $(VENCDIR)/writer.h $(VENCDIR)/codec.h
VENC_OBJ := $(patsubst $(VENCDIR)/%,$(VENCBUILD)/%.o,$(VENC_SRC))
VENC_FLAGS := -march=armv4t -marm -Os -ffreestanding -fno-builtin -fno-common -nostdlib \
    -fno-tree-loop-distribute-patterns -ffunction-sections -fdata-sections -Wall -Wextra -I$(VENCDIR)

$(VENCBUILD)/%.c.o: $(VENCDIR)/%.c $(VENC_HDR)
	$(SILENT)mkdir -p $(VENCBUILD)
	$(call PRINTS,CC venc/$(<F))$(CC) $(VENC_FLAGS) -c $< -o $@

$(VENCBUILD)/%.S.o: $(VENCDIR)/%.S
	$(SILENT)mkdir -p $(VENCBUILD)
	$(call PRINTS,AS venc/$(<F))$(CC) $(VENC_FLAGS) -c $< -o $@

$(BUILDDIR)/nano5g-venc.elf: $(VENC_OBJ) $(VENCDIR)/venc.lds
	$(call PRINTS,LD $(@F))$(CC) $(VENC_FLAGS) -Wl,-T,$(VENCDIR)/venc.lds -Wl,--gc-sections -Wl,-Map,$(VENCBUILD)/nano5g-venc.map $(VENC_OBJ) -o $@

$(BUILDDIR)/nano5g-venc.bin: $(BUILDDIR)/nano5g-venc.elf
	$(call PRINTS,OC $(@F))$(OC) -O binary $< $@

ifeq (,$(findstring -DBOOTLOADER,$(EXTRA_DEFINES)))
build: $(BUILDDIR)/nano5g-venc.bin
endif
CLEANOBJS += $(VENCBUILD) $(BUILDDIR)/nano5g-venc.*
