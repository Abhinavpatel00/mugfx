# mui -- retained-mode UI toolkit for mugfx.
#
#   `make syntax`   compiles every header, core file and example with -Werror
#   `make`          builds libmui.a + ../mobile/libvk_mobile.a + gallery
#   `make shaders`  regenerates src/internal/mui_shaders_spv.h via glslangValidator
#
# Desktop links: vulkan, glfw, m, plus freetype when MUI_WITH_SHAPING=1.
# Android builds use the repo's NDK recipe; see README.md.

CC      ?= cc
AR      ?= ar
STD     := -std=c17
WARN    := -Wall -Wextra -Werror
OPT     := -O2
MUI_WITH_SHAPING ?= 1

ROOT    := ..
INC     := -Iinclude -Isrc \
           -I$(ROOT)/mobile \
           -I$(ROOT)/desktop/external/vulkan/include \
           -I$(ROOT)/desktop/external/mu_lib \
           -I$(ROOT)/desktop/external/glfw/include

ifeq ($(MUI_WITH_SHAPING),1)
DEFS    := -DMUI_WITH_SHAPING=1
ifneq ($(wildcard external/freetype-inst/lib/libfreetype.a),)
FT_INC  := -Iexternal/freetype-inst/include/freetype2
TEXTLIBS := external/freetype-inst/lib/libfreetype.a -lbz2 -lz
else
FT_INC  := $(shell pkg-config --cflags freetype2 2>/dev/null || echo -I/usr/include/freetype2)
TEXTLIBS := -lfreetype
endif
else
DEFS    := -DMUI_WITH_SHAPING=0
FT_INC  :=
TEXTLIBS :=
endif

# _GNU_SOURCE: same prologue vk_mobile.c uses; mu_lib's mu_vm.h needs POSIX
# declarations (mkstemp/ftruncate) that strict -std=c17 hides otherwise.
CFLAGS  := $(STD) $(WARN) $(OPT) -D_GNU_SOURCE $(DEFS) $(INC) $(FT_INC)
LIBS    := $(TEXTLIBS) -lvulkan -lglfw -lm

CORE_SRCS := $(wildcard src/mui_*.c)
PLAT_SRC  := src/platform/mui_glfw.c
HEADERS   := $(wildcard include/mui/*.h) $(wildcard src/internal/*.h)
VK_LIB    := $(ROOT)/mobile/libvk_mobile.a

.PHONY: all syntax shaders test clean run

all: gallery

syntax:
	@for f in $(CORE_SRCS) $(PLAT_SRC) src/platform/mui_android.c examples/gallery.c tests/test_mui.c; do \
	    $(CC) $(CFLAGS) -fsyntax-only $$f || exit 1; \
	done
	printf '#include "internal/mui_internal.h"\n' | \
	  $(CC) $(CFLAGS) -fsyntax-only -x c -
	@echo 'syntax OK'

shaders: shaders/ui.vert shaders/ui.frag
	glslangValidator -V --target-env vulkan1.1 -o /tmp/mui_ui.vert.spv shaders/ui.vert
	glslangValidator -V --target-env vulkan1.1 -o /tmp/mui_ui.frag.spv shaders/ui.frag
	python3 -c 'import sys; \
endian="little"; \
emit=lambda n,p:"static const uint32_t "+n+"[] = {\n"+"\n".join("    "+", ".join(f"0x{int.from_bytes(d[j:j+4],endian):08x}u" for j in range(i,min(i+32,len(d)),4))+"," for i in range(0,len(d),32))+"\n};" if (d:=open(p,"rb").read()) else ""; \
open("src/internal/mui_shaders_spv.h","w").write("/* Generated via glslangValidator. */\n#ifndef MUI_SHADERS_SPV_H\n#define MUI_SHADERS_SPV_H\n#include <stdint.h>\n\n"+emit("mui_ui_vert_spv","/tmp/mui_ui.vert.spv")+"\n\n"+emit("mui_ui_frag_spv","/tmp/mui_ui.frag.spv")+"\n\n#endif\n")'

$(VK_LIB):
	$(MAKE) -C $(ROOT)/mobile libvk_mobile.a

src/%.o: src/%.c $(HEADERS)
	$(CC) $(CFLAGS) -c $< -o $@

libmui.a: $(CORE_SRCS:.c=.o) $(PLAT_SRC:.c=.o)
	$(AR) rcs $@ $^

gallery: examples/gallery.c libmui.a $(VK_LIB) $(HEADERS)
	$(CC) $(CFLAGS) -o $@ $< libmui.a $(VK_LIB) $(LIBS)

test_mui: tests/test_mui.c libmui.a $(VK_LIB) $(HEADERS)
	$(CC) $(CFLAGS) -o $@ $< libmui.a $(VK_LIB) $(LIBS)

test: test_mui
	./test_mui

run: gallery
	./gallery

clean:
	rm -f libmui.a gallery test_mui src/*.o src/platform/*.o examples/*.o tests/*.o
