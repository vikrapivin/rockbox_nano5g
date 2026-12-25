#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
#   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
#   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
#                     \/            \/     \/    \/            \/
#
# iPod Nano 5G: assemble the GPU vertex programs with tools/vgpasm into
# $(BUILDDIR)/mbx-kernels.h, static arrays for mbx-nano5g.c (found through
# -I$(BUILDDIR)).
#
# Program conventions: constants are written relative to the kernel's constant
# base (range word bits 23:20). Input registers follow the attribute layout
# word: v0 position, v1 normal, v2 packed colour (read .zyxw, as the iPod OS
# programs do), v3/v4 texture coordinates. One constant per instruction;
# scalar ops read lane w; no a0 use; r14/r15 unused.
# The .s files start with '#' comments, which vgpasm ignores; ';' comment
# lines become the description in the header.

MBX_DIR := $(FIRMDIR)/target/arm/s5l8702/ipodnano5g/mbx
MBX_SRC := $(MBX_DIR)/pass2d.s $(MBX_DIR)/sprite2d.s $(MBX_DIR)/flat3d.s \
           $(MBX_DIR)/lit3d.s

$(BUILDDIR)/mbx-kernels.h: $(MBX_SRC) $(TOOLSDIR)/vgpasm
	$(call PRINTS,VGPASM $(@F))$(TOOLSDIR)/vgpasm -p mk_ -s $@ $(MBX_SRC)

CLEANOBJS += $(BUILDDIR)/mbx-kernels.*

GENERATED_HEADERS += $(BUILDDIR)/mbx-kernels.h
