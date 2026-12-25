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

# Font-delivered nano5g bootloader. Uses the configured Rockbox toolchain and
# native filesystem/driver sources, with no scheduler or full display stack.
# Copyright (C) 2026 Viktor Krapivin
# SPDX-License-Identifier: GPL-2.0-or-later

.DEFAULT_GOAL := all
NB_DIR := $(ROOTDIR)/bootloader/ipodnano5g
NB_SOC := $(FIRMDIR)/target/arm/s5l8702

# GCC 12 introduced -Oz; older Rockbox compilers use -Os. The linker enforces
# the delivery budget regardless of the compiler's optimization decisions.
NB_OPT := $(shell $(CC) -Oz -x c -c /dev/null -o /dev/null 2>/dev/null && echo -Oz || echo -Os)
NB_FLAGS := -std=gnu11 $(NB_OPT) -flto -mcpu=arm1176jz-s \
    -mthumb -mno-unaligned-access -ffreestanding -fno-builtin \
    -fno-common -fno-pie -fno-stack-protector -fomit-frame-pointer \
    -ffunction-sections -fdata-sections -Wall -Wextra \
    -Wno-unused-parameter -Wno-pointer-sign -Wno-override-init -Wa,--noexecstack \
    $(BUILDDATE) \
    -DBOOTLOADER -DBOOTLOADER_READONLY -DIPOD_NANO5G \
    -DTARGET_ID=$(TARGET_ID) -DMEMORYSIZE=$(MEMORYSIZE) \
    -I$(BUILDDIR) -I$(NB_DIR) -I$(NB_SOC)/ipodnano5g -I$(NB_SOC) \
    -I$(FIRMDIR)/target/arm -I$(FIRMDIR) -I$(FIRMDIR)/include \
    -I$(FIRMDIR)/export -I$(FIRMDIR)/kernel/include -I$(FIRMDIR)/libc/include \
    -I$(ROOTDIR)/bootloader -include $(FIRMDIR)/export/config.h

NB_COMMON := fat disk dir disk_cache file file_internal fileobj_mgr \
    rb_namespace pathfuncs linked_list rb-loader crc32 unicode
NB_SRC := $(addprefix $(FIRMDIR)/common/,$(addsuffix .c,$(NB_COMMON))) \
    $(FIRMDIR)/storage.c $(FIRMDIR)/libc/ctype.c \
    $(ROOTDIR)/bootloader/snprintf.c $(ROOTDIR)/bootloader/format.c \
    $(NB_SOC)/clocking-s5l8702.c $(NB_SOC)/ipodnano4g/nand-nano4g.c \
    $(NB_SOC)/ipodnano4g/ftl-nano4g.c \
    $(addprefix $(NB_DIR)/,entry.S nandboot.c lcd5g.c runtime.c kernel.c)
NB_OBJ := $(patsubst $(ROOTDIR)/%,$(BUILDDIR)/%,$(NB_SRC))
NB_OBJ := $(NB_OBJ:.c=.o)
NB_OBJ := $(NB_OBJ:.S=.o)
NB_OBJ += $(BUILDDIR)/sysfont.o
NB_MAKE := $(NB_DIR)/bootloader.make $(BUILDDIR)/Makefile

.PHONY: all build bin bootloader clean veryclean reconf
# A nano 5g bootloader build is exactly this: the entry stub and the payload,
# with bootstub.ld failing the link when the payload outgrows the font slot.
# Packaging a patched Firmware.MSE is the separate 'rsrc' target.
all build bin bootloader: $(BUILDDIR)/bootloader.bin $(BUILDDIR)/stub.bin

$(BUILDDIR)/%.o: $(ROOTDIR)/%.c $(NB_MAKE) $(BUILDDIR)/autoconf.h
	@mkdir -p $(dir $@)
	$(CC) $(NB_FLAGS) -MMD -MP -c $< -o $@

$(BUILDDIR)/%.o: $(ROOTDIR)/%.S $(NB_MAKE) $(BUILDDIR)/autoconf.h
	@mkdir -p $(dir $@)
	$(CC) $(NB_FLAGS) -MMD -MP -c $< -o $@

# CP15 and the clock driver's IRQ save/restore require ARM state.
# Keep these objects out of the Thumb link-time optimization pass.
$(BUILDDIR)/firmware/target/arm/s5l8702/clocking-s5l8702.o: NB_FLAGS += -marm -fno-lto
$(BUILDDIR)/bootloader/ipodnano5g/runtime.o: NB_FLAGS += -marm -fno-lto

# Use Rockbox's system font, restricted to the printable ASCII boot messages.
NB_SYSFONT := $(ROOTDIR)/fonts/08-Schumacher-Clean.bdf
$(BUILDDIR)/convbdf: $(TOOLSDIR)/convbdf.c
	$(HOSTCC) -O2 -Wall -Wextra $< -o $@

$(BUILDDIR)/sysfont.h: $(NB_SYSFONT) $(BUILDDIR)/convbdf $(NB_MAKE)
	$(BUILDDIR)/convbdf -s 32 -l 90 -h -o $@ $<

$(BUILDDIR)/sysfont.c: $(NB_SYSFONT) $(BUILDDIR)/convbdf $(NB_MAKE)
	$(BUILDDIR)/convbdf -s 32 -l 90 -c -o $@ $<

$(BUILDDIR)/sysfont.o: $(BUILDDIR)/sysfont.c $(BUILDDIR)/sysfont.h $(NB_MAKE) $(BUILDDIR)/autoconf.h
	$(CC) $(NB_FLAGS) -MMD -MP -c $< -o $@

$(BUILDDIR)/bootloader/ipodnano5g/lcd5g.o: $(BUILDDIR)/sysfont.h

include $(NB_SOC)/ipodnano4g/fmss/fmss.make

$(TOOLSDIR)/fmssasm: $(TOOLSDIR)/fmssasm.c
	$(MAKE) -C $(TOOLSDIR) CC="$(HOSTCC)" fmssasm

$(BUILDDIR)/firmware/target/arm/s5l8702/ipodnano4g/nand-nano4g.o: $(GENERATED_HEADERS)

$(BUILDDIR)/bootloader.elf: $(NB_OBJ) $(NB_DIR)/bootstub.ld $(NB_MAKE)
	$(CC) $(NB_FLAGS) -nostdlib -Wl,--gc-sections -Wl,--build-id=none,-z,noexecstack \
	    -T$(NB_DIR)/bootstub.ld -Wl,-Map,$(BUILDDIR)/bootloader.map \
	    $(NB_OBJ) -lgcc -o $@

$(BUILDDIR)/bootloader.bin: $(BUILDDIR)/bootloader.elf
	$(OC) -O binary $< $@

# The font-delivered entry stub. Its only job is the Thumb jump into the
# payload and must fit the exploit font budget enforced by stub.ld.
$(BUILDDIR)/stub.elf: $(NB_DIR)/stub/stub.S $(NB_DIR)/stub/stub.ld $(NB_MAKE)
	$(CC) -mcpu=arm1176jz-s -mthumb -nostdlib -DSILENT \
	    -Wl,--build-id=none -T$(NB_DIR)/stub/stub.ld $< -o $@

$(BUILDDIR)/stub.bin: $(BUILDDIR)/stub.elf
	$(OC) -O binary $< $@

# Host-side rsrc packager, built from source on demand.
NB_RSRC := $(BUILDDIR)/mkrsrc-nano5g
$(NB_RSRC): $(TOOLSDIR)/ipodnano5g/mkrsrc.c $(NB_MAKE)
	$(HOSTCC) -std=c99 -O2 -Wall -Wextra -Werror $< -o $@

.PHONY: rsrc
# The Apple firmware is a user-supplied input, never a build dependency;
# a plain bootloader build needs neither an MSE nor host Python.
rsrc: all $(NB_RSRC)
	@test -n "$(MSE)" || { echo 'Usage: make rsrc MSE=/path/to/Firmware.MSE'; exit 1; }
	$(NB_RSRC) --mse "$(MSE)" --stub $(BUILDDIR)/stub.bin \
	    --payload $(BUILDDIR)/bootloader.bin \
	    --out $(BUILDDIR)/Firmware.patched.MSE \
	    --rsrc-out $(BUILDDIR)/rsrc.bin \
	    --font-out $(BUILDDIR)/rsrc.font

clean:
	rm -rf $(BUILDDIR)/bootloader $(BUILDDIR)/firmware
	rm -f $(addprefix $(BUILDDIR)/,bootloader.bin bootloader.elf bootloader.map \
	    stub.bin stub.elf mkrsrc-nano5g rsrc.bin rsrc.font \
	    Firmware.patched.MSE fmss-nano4g.h \
	    convbdf sysfont.c sysfont.h sysfont.o sysfont.d)
veryclean: clean
reconf:
	CROSS_COMPILE="$(patsubst %gcc,%,$(lastword $(CC)))" $(TOOLSDIR)/configure $(CONFIGURE_OPTIONS)

-include $(NB_OBJ:.o=.d)
