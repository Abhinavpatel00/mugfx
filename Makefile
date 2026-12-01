# mugfx: Vulkan rendering library for desktop and mobile.
#
#   make               # desktop: ./desktop/toon (X11; WAYLAND=1 for Wayland)
#   make TARGET=mobile # mobile: libvk_mobile.a (the vk_mobile Vulkan API)
#   make TARGET=mui    # optional UI toolkit: mui/libmui.a and the gallery
#   make run | shot | check   # desktop demo helpers
#   make clean
#
# TARGET defaults to desktop. Command-line variable assignments (WAYLAND=1, ...)
# are forwarded to the sub-make automatically.

TARGET ?= desktop

.PHONY: all desktop mobile mui run shot check clean help

all: $(TARGET)

desktop:
	$(MAKE) -C desktop

mobile:
	$(MAKE) -C mobile

mui:
	$(MAKE) -C mui

run shot check:
	$(MAKE) -C desktop $@

clean:
	$(MAKE) -C desktop clean
	$(MAKE) -C mobile clean
	$(MAKE) -C mui clean

help:
	@echo "Targets:"
	@echo "  make                 build the desktop demo: ./desktop/toon"
	@echo "  make WAYLAND=1       build the desktop demo for Wayland"
	@echo "  make TARGET=mobile   build the mobile library: mobile/libvk_mobile.a"
	@echo "  make TARGET=mui      build the optional UI toolkit and gallery"
	@echo "  make run | shot | check   desktop demo helpers"
	@echo "  make clean"
