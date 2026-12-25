#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
#   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
#   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
#                     \/            \/     \/    \/            \/
#
# The OpenGL ES library (lib/gles): libgles.a, and the built-in VGP Lite vertex programs
# (lib/gles/vgp/*.s) assembled with tools/vgpasm into $(BUILDDIR)/gles-vgp.h, static arrays
# for src/gles_draw.c and the demos (found through -I$(BUILDDIR); make.dep maps the missing
# header to $(BUILDDIR)). The library is built from its own headers only: no Rockbox include
# path, and nothing but the compiler's <stdint.h>, <stdbool.h> and <stddef.h>.
# Only the plugins that list $(GLESLIB) as a prerequisite link it.

GLESLIB := $(BUILDDIR)/lib/libgles.a
GLESLIB_DIR := $(ROOTDIR)/lib/gles
GLESLIB_SRC := $(addprefix $(GLESLIB_DIR)/src/, gles_buffer.c gles_context.c gles_draw.c gles_frag.c \
                 gles_matrix.c gles_pipe.c gles_shader.c gles_shbin.c gles_tex.c gles_util.c gles_vp.c vgp_asm.c)
# The on-device GLSL compiler (about 91 KB of code, 133 KB of data) is experimental and off: shaders are
# compiled at build time by tools/glslc and loaded with glShaderBinary. `make GLES_GLSL=1` builds it in.
ifdef GLES_GLSL
GLESLIB_SRC += $(GLESLIB_DIR)/src/gles_glsl.c
GLESLIB_DEFS := -DGLES_GLSL
endif
GLESLIB_OBJ := $(call c2obj, $(GLESLIB_SRC))

GLES_VGP_HDR := $(BUILDDIR)/gles-vgp.h
GLES_VGP_SRC := $(addprefix $(GLESLIB_DIR)/vgp/, clear.s xform.s xformc.s eyepos.s normal.s normalc.s \
                  normalize.s dirlight.s poslight.s litout.s tex0.s tex0m.s tex1.s tex1m.s foglin.s \
                  fogexp.s fogexp2.s waves.s)

OTHER_SRC += $(GLESLIB_SRC)
INCLUDES += -I$(GLESLIB_DIR)/include

GLESLIB_FLAGS := $(GCCOPTS) -ffunction-sections -fdata-sections -fno-tree-loop-distribute-patterns \
                 -I$(GLESLIB_DIR)/include -I$(GLESLIB_DIR)/src -I$(BUILDDIR) $(GLESLIB_DEFS)

$(GLES_VGP_HDR): $(GLES_VGP_SRC) $(TOOLSDIR)/vgpasm
	$(call PRINTS,VGPASM $(@F))$(TOOLSDIR)/vgpasm -p gv_ -s $@ $(GLES_VGP_SRC)

$(BUILDDIR)/lib/gles/src/%.o: $(GLESLIB_DIR)/src/%.c $(GLES_VGP_HDR) \
		$(wildcard $(GLESLIB_DIR)/src/*.h) $(wildcard $(GLESLIB_DIR)/include/*.h)
	$(SILENT)mkdir -p $(dir $@)
	$(call PRINTS,CC $(subst $(ROOTDIR)/,,$<))$(CC) $(GLESLIB_FLAGS) -c $< -o $@

$(GLESLIB): $(GLESLIB_OBJ)
	$(SILENT)$(shell rm -f $@)
	$(call PRINTS,AR $(@F))$(AR) rcs $@ $^ >/dev/null

CLEANOBJS += $(GLES_VGP_HDR)
