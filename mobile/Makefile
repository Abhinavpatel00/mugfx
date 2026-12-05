# Builds the vk_mobile library and its host-side self-tests.
# pass_cache.o is an independent sketch, retained in the archive for compatibility;
# vk_mobile.c implements the caches used by the backend.
#
#   make          libvk_mobile.a  (vk_mobile.o + pass_cache.o)
#   make syntax   compile everything with -Werror, no link
#   make pc_test  pass-cache self-test (no device, no Vulkan calls)
#   make smoke    vk_mobile smoke test (needs a Vulkan loader + device at run time)
#   make test     run pc_test
#   make clean
#
# No Android NDK is needed. vk_mobile is plain C: compile vk_mobile.c and
# pass_cache.c into your app, or link libvk_mobile.a and include vk_mobile.h.
#
# Dependencies: the Vulkan headers in ../desktop/external/vulkan/include and
# mu_lib's arena headers in ../desktop/external/mu_lib.

CC      ?= cc
AR      ?= ar
CFLAGS  ?= -O2 -g -std=c11 -Wall -Wextra -Werror
VULKAN  ?= ../desktop/external/vulkan/include
MU_LIB  ?= ../desktop/external/mu_lib
LDLIBS  ?= -lvulkan -lm
INC     := -I. -I$(VULKAN) -I$(MU_LIB)

OBJ := vk_mobile.o fg_mobile.o pass_cache.o

all: libvk_mobile.a

vk_mobile.o: vk_mobile.c vk_mobile.h draw_count_expand_spv.inc android_ycbcr_spv.inc
	$(CC) $(CFLAGS) $(INC) -c vk_mobile.c -o $@

pass_cache.o: pass_cache.c vk_mobile.h
	$(CC) $(CFLAGS) $(INC) -c pass_cache.c -o $@

fg_mobile.o: fg_mobile.c fg_mobile.h vk_mobile.h
	$(CC) $(CFLAGS) $(INC) -c fg_mobile.c -o $@

libvk_mobile.a: $(OBJ)
	$(AR) rcs $@ $^

# Separate outputs avoid mixing reflection-enabled and default builds.
reflect: libvk_mobile_reflect.a

vk_mobile_reflect.o: vk_mobile.c vk_mobile.h draw_count_expand_spv.inc android_ycbcr_spv.inc external/spirv-reflect/spirv_reflect.h
	$(CC) $(CFLAGS) $(INC) -DVK_MOBILE_WITH_SPIRV_REFLECT -c vk_mobile.c -o $@

spirv_reflect.o: external/spirv-reflect/spirv_reflect.c external/spirv-reflect/spirv_reflect.h external/spirv-reflect/include/spirv/unified1/spirv.h
	$(CC) $(CFLAGS) -c $< -o $@

libvk_mobile_reflect.a: vk_mobile_reflect.o pass_cache.o spirv_reflect.o
	$(AR) rcs $@ $^

syntax: vk_mobile.c fg_mobile.c pass_cache.c
	$(CC) $(CFLAGS) $(INC) -fsyntax-only vk_mobile.c fg_mobile.c pass_cache.c

pc_test: pass_cache.c vk_mobile.h
	$(CC) $(CFLAGS) $(INC) -DMU_PASS_CACHE_TEST pass_cache.c -o $@

smoke: vk_mobile.c vk_mobile.h draw_count_expand_spv.inc android_ycbcr_spv.inc
	$(CC) $(CFLAGS) $(INC) -DVK_MOBILE_TEST vk_mobile.c -o $@ $(LDLIBS)

test: pc_test
	./pc_test

# Optional offline shader ABI checks; requires SPIRV-Tools, SPIRV-Cross and glslangValidator.
shader-check-test:
	python3 -B tests/test_spirv_check.py

runtime-reflect-test:
	bash tests/run_runtime_reflection.sh

# Optional POSIX app-side cache helper: mocked file tests plus Vulkan integration.
pipeline-cache-file-test:
	bash tests/run_pipeline_cache_file.sh

# Upload ticket tests: headless and async-frame/Xvfb paths.
async-upload-test:
	bash tests/run_async_upload.sh
	bash tests/run_async_upload_frames.sh

# Optional VkDeviceMemory accounting: unit and validated Vulkan integration.
memory-stats-test:
	bash tests/run_memory_stats.sh

# Optional instrumented host measurement, not a performance regression test.
descriptor-bench:
	python3 bench/descriptor_behavior/run.py

clean:
	rm -f $(OBJ) vk_mobile_reflect.o spirv_reflect.o libvk_mobile.a libvk_mobile_reflect.a pc_test smoke

.PHONY: all reflect syntax test shader-check-test runtime-reflect-test pipeline-cache-file-test async-upload-test memory-stats-test descriptor-bench clean
