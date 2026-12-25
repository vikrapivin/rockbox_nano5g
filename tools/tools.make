#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
#   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
#   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
#                     \/            \/     \/    \/            \/
#

TOOLSCFLAGS := -O -g -W -Wall -Wshadow -pedantic -I$(ROOTDIR)/tools

$(TOOLSDIR)/scramble: $(TOOLSDIR)/scramble.c $(TOOLSDIR)/iriver.c \
		$(TOOLSDIR)/mi4.c $(TOOLSDIR)/gigabeat.c \
		$(TOOLSDIR)/gigabeats.c $(TOOLSDIR)/telechips.c \
		$(TOOLSDIR)/iaudio_bl_flash.c \
		$(TOOLSDIR)/creative.c $(TOOLSDIR)/hmac-sha1.c \
		$(TOOLSDIR)/rkw.c
$(TOOLSDIR)/descramble: $(TOOLSDIR)/descramble.c $(TOOLSDIR)/iriver.c $(TOOLSDIR)/gigabeat.c

$(TOOLSDIR)/rdf2binary:	$(TOOLSDIR)/rdf2binary.c
$(TOOLSDIR)/convbdf: $(TOOLSDIR)/convbdf.c
$(TOOLSDIR)/codepages: $(TOOLSDIR)/codepages.c $(TOOLSDIR)/codepage_tables.c
$(TOOLSDIR)/mkboot: $(TOOLSDIR)/mkboot.c
$(TOOLSDIR)/wavtrim: $(TOOLSDIR)/wavtrim.c
$(TOOLSDIR)/voicefont: $(TOOLSDIR)/voicefont.c

$(TOOLSDIR)/iaudio_bl_flash.c $(TOOLSDIR)/iaudio_bl_flash.h: $(TOOLSDIR)/iaudio_bl_flash.bmp $(TOOLSDIR)/bmp2rb
	$(call PRINTS,BMP2RB $(@F))
	$(SILENT)$(TOOLSDIR)/bmp2rb -f 7 -h $(TOOLSDIR) $< >$(TOOLSDIR)/iaudio_bl_flash.c

$(TOOLSDIR)/bmp2rb: $(TOOLSDIR)/bmp2rb.c
	$(call PRINTS,CC $(@F))
	$(SILENT)$(HOSTCC) -DAPPLICATION_NAME=\"$@\" $(TOOLSCFLAGS) $+ -o $@

$(TOOLSDIR)/uclpack: $(TOOLSDIR)/ucl/uclpack.c $(wildcard $(TOOLSDIR)/ucl/src/*.c)
	$(call PRINTS,CC $(@F))$(HOSTCC) $(TOOLSCFLAGS) -I$(TOOLSDIR)/ucl \
		-I$(TOOLSDIR)/ucl/include -o $@ $^

$(TOOLSDIR)/convttf: $(TOOLSDIR)/convttf.c
	$(call PRINTS,CC $(@F))
	$(SILENT)$(HOSTCC) $(TOOLSFLAGS) -lm -O2 -Wall -g $+ -o $@ \
		`pkg-config --cflags --libs freetype2`

$(TOOLSDIR)/reggen: $(wildcard $(TOOLSDIR)/reggen_src/*.c)
	$(call PRINTS,CC $(@F))
	$(SILENT)$(HOSTCC) $(TOOLSFLAGS) -Wall -Wextra -O2 -g -o $@ $+

# VGP Lite assembler of the OpenGL ES library (lib/gles): the host tool and the library's assembler
$(TOOLSDIR)/vgpasm: $(ROOTDIR)/lib/gles/tools/vgpasm.c $(ROOTDIR)/lib/gles/src/vgp_asm.c \
		$(ROOTDIR)/lib/gles/include/gles_vgpasm.h
	$(call PRINTS,CC $(@F))
	$(SILENT)$(HOSTCC) $(TOOLSCFLAGS) -I$(ROOTDIR)/lib/gles/include -o $@ \
		$(ROOTDIR)/lib/gles/tools/vgpasm.c $(ROOTDIR)/lib/gles/src/vgp_asm.c

# GLSL vertex-shader compiler of the OpenGL ES library: shaders to GL_SHADER_BINARY_VGP_N5G headers
$(TOOLSDIR)/glslc: $(ROOTDIR)/lib/gles/tools/glslc.c $(ROOTDIR)/lib/gles/src/gles_glsl.c \
		$(ROOTDIR)/lib/gles/src/gles_shbin.c $(ROOTDIR)/lib/gles/src/gles_util.c \
		$(wildcard $(ROOTDIR)/lib/gles/src/*.h)
	$(call PRINTS,CC $(@F))
	$(SILENT)$(HOSTCC) -O1 -Wall -g -DGLSL_HOST -I$(ROOTDIR)/lib/gles/include -I$(ROOTDIR)/lib/gles/src -o $@ \
		$(ROOTDIR)/lib/gles/tools/glslc.c $(ROOTDIR)/lib/gles/src/gles_glsl.c \
		$(ROOTDIR)/lib/gles/src/gles_shbin.c $(ROOTDIR)/lib/gles/src/gles_util.c

# implicit rule for simple tools
$(TOOLSDIR)/%: $(TOOLSDIR)/%.c
	$(call PRINTS,CC $(subst $(ROOTDIR)/,,$@))
	$(SILENT)$(HOSTCC) $(TOOLSCFLAGS) -o $@ $^
