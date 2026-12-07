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
# mu_lib's arena headers in ../mu_lib.

CC      ?= cc
AR      ?= ar
CFLAGS  ?= -O2 -g -std=c11 -Wall -Wextra -Werror
VULKAN  ?= ../desktop/external/vulkan/include
MU_LIB  ?= ../mu_lib
LDLIBS  ?= -lvulkan -lm
INC     := -I. -I$(VULKAN) -I$(MU_LIB)

BUILD_DIR := build
OBJ       := $(BUILD_DIR)/vk_mobile.o $(BUILD_DIR)/fg_mobile.o $(BUILD_DIR)/pass_cache.o

all: libvk_mobile.a

$(BUILD_DIR)/vk_mobile.o: vk_mobile.c vk_mobile.h draw_count_expand_spv.inc android_ycbcr_spv.inc
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INC) -c vk_mobile.c -o $@

$(BUILD_DIR)/pass_cache.o: pass_cache.c vk_mobile.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INC) -c pass_cache.c -o $@

$(BUILD_DIR)/fg_mobile.o: fg_mobile.c fg_mobile.h vk_mobile.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INC) -c fg_mobile.c -o $@

libvk_mobile.a: $(OBJ)
	$(AR) rcs $@ $^

# Separate outputs avoid mixing reflection-enabled and default builds.
reflect: libvk_mobile_reflect.a

$(BUILD_DIR)/vk_mobile_reflect.o: vk_mobile.c vk_mobile.h draw_count_expand_spv.inc android_ycbcr_spv.inc external/spirv-reflect/spirv_reflect.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INC) -DVK_MOBILE_WITH_SPIRV_REFLECT -c vk_mobile.c -o $@

$(BUILD_DIR)/spirv_reflect.o: external/spirv-reflect/spirv_reflect.c external/spirv-reflect/spirv_reflect.h external/spirv-reflect/include/spirv/unified1/spirv.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

libvk_mobile_reflect.a: $(BUILD_DIR)/vk_mobile_reflect.o $(BUILD_DIR)/pass_cache.o $(BUILD_DIR)/spirv_reflect.o
	$(AR) rcs $@ $^

syntax: vk_mobile.c fg_mobile.c pass_cache.c optional/fallback_screen.c
	$(CC) $(CFLAGS) $(INC) -fsyntax-only vk_mobile.c fg_mobile.c pass_cache.c optional/fallback_screen.c

# Fallback screen layout/hit-test test: no Vulkan, no device.
fallback-screen-test: tests/fallback_screen_unit.c optional/fallback_screen.c optional/fallback_screen.h
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -Ioptional tests/fallback_screen_unit.c optional/fallback_screen.c -o $(BUILD_DIR)/fallback_screen_unit
	./$(BUILD_DIR)/fallback_screen_unit

pc_test: pass_cache.c vk_mobile.h
	$(CC) $(CFLAGS) $(INC) -DMU_PASS_CACHE_TEST pass_cache.c -o $@

smoke: vk_mobile.c vk_mobile.h draw_count_expand_spv.inc android_ycbcr_spv.inc
	$(CC) $(CFLAGS) $(INC) -DVK_MOBILE_TEST vk_mobile.c -o $@ $(LDLIBS)

test: pc_test fallback-screen-test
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

# Reusable Android NDK arm64-v8a static archive (outputs to build/android/arm64-v8a/).
ANDROID_HOME      ?= /opt/android-sdk
ANDROID_NDK_HOME  ?= $(ANDROID_HOME)/ndk/27.0.12077973
ANDROID_API       ?= 31
ANDROID_CC        := $(ANDROID_NDK_HOME)/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android$(ANDROID_API)-clang
ANDROID_AR        := $(ANDROID_NDK_HOME)/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-ar
ANDROID_GLUE      := $(ANDROID_NDK_HOME)/sources/android/native_app_glue
ANDROID_ABI_DIR   := $(BUILD_DIR)/android/arm64-v8a
ANDROID_CFLAGS    := -O2 -g -std=c11 -fPIC -DVK_USE_PLATFORM_ANDROID_KHR $(INC) -Ioptional -I$(ANDROID_GLUE)

android-lib: $(ANDROID_ABI_DIR)/libvk_mobile_android.a

$(ANDROID_ABI_DIR)/android_native_app_glue.o: $(ANDROID_GLUE)/android_native_app_glue.c
	@mkdir -p $(dir $@)
	$(ANDROID_CC) -O2 -g -std=c11 -fPIC -I$(ANDROID_GLUE) -c $< -o $@

$(ANDROID_ABI_DIR)/vk_mobile.o: vk_mobile.c vk_mobile.h draw_count_expand_spv.inc android_ycbcr_spv.inc
	@mkdir -p $(dir $@)
	$(ANDROID_CC) $(ANDROID_CFLAGS) -Wall -Wextra -Werror -c $< -o $@

$(ANDROID_ABI_DIR)/fg_mobile.o: fg_mobile.c fg_mobile.h vk_mobile.h
	@mkdir -p $(dir $@)
	$(ANDROID_CC) $(ANDROID_CFLAGS) -Wall -Wextra -Werror -c $< -o $@

$(ANDROID_ABI_DIR)/android_app.o: optional/android_app.c optional/android_app.h optional/fallback_screen.h fg_mobile.h vk_mobile.h
	@mkdir -p $(dir $@)
	$(ANDROID_CC) $(ANDROID_CFLAGS) -Wall -Wextra -Werror -c $< -o $@

$(ANDROID_ABI_DIR)/fallback_screen.o: optional/fallback_screen.c optional/fallback_screen.h
	@mkdir -p $(dir $@)
	$(ANDROID_CC) $(ANDROID_CFLAGS) -Wall -Wextra -Werror -c $< -o $@

$(ANDROID_ABI_DIR)/libvk_mobile_android.a: $(ANDROID_ABI_DIR)/vk_mobile.o $(ANDROID_ABI_DIR)/fg_mobile.o $(ANDROID_ABI_DIR)/android_app.o $(ANDROID_ABI_DIR)/fallback_screen.o $(ANDROID_ABI_DIR)/android_native_app_glue.o
	$(ANDROID_AR) rcs $@ $^

clean:
	rm -rf $(BUILD_DIR) *.o libvk_mobile.a libvk_mobile_reflect.a pc_test smoke

# fallback-screen-test is part of `make test` below.
.PHONY: all reflect syntax fallback-screen-test test shader-check-test runtime-reflect-test pipeline-cache-file-test async-upload-test memory-stats-test descriptor-bench android-lib clean
