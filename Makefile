# One repository, two renderers: laptop (desktop) and mobile.
#
# Pick the one you want to build:
#
#   make               # laptop: ./desktop/toon (X11; WAYLAND=1 for Wayland)
#   make TARGET=mobile # mobile: libvk_mobile.a (the vk_mobile Vulkan API)
#   make run | shot | check   # laptop demo helpers
#   make clean
#
# TARGET defaults to desktop. Command-line variable assignments (WAYLAND=1, ...)
# are forwarded to the sub-make automatically.

TARGET ?= desktop

.PHONY: all desktop mobile run shot check clean help

all: $(TARGET)

desktop:
	$(MAKE) -C desktop

mobile:
	$(MAKE) -C mobile

run shot check:
	$(MAKE) -C desktop $@

clean:
	$(MAKE) -C desktop clean
	$(MAKE) -C mobile clean

help:
	@echo "Targets:"
	@echo "  make                 build the laptop (desktop) demo: ./desktop/toon"
	@echo "  make WAYLAND=1       build the laptop demo for Wayland"
	@echo "  make TARGET=mobile   build the mobile library: mobile/libvk_mobile.a"
	@echo "  make run | shot | check   laptop demo helpers"
	@echo "  make clean"
