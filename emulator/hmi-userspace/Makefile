# Build the local userspace bench shims. No firmware is downloaded or copied.
ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
BUILD := $(ROOT)/build
GUEST_CC ?= aarch64-linux-gnu-gcc
HOST_CC ?= gcc
HOST_PKGS := egl glesv2 x11

.PHONY: all clean

all: $(BUILD)/libEGL_adreno.so $(BUILD)/libGLESv2_adreno.so $(BUILD)/libgsl.so \
	$(BUILD)/libsigsegv-chain.so $(BUILD)/libdsi-synth.so $(BUILD)/gl-host

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/libEGL_adreno.so: gl-shim/guest_shim.c | $(BUILD)
	$(GUEST_CC) -shared -fPIC -O2 -Wall -o $@ $< -lpthread

$(BUILD)/libGLESv2_adreno.so: $(BUILD)/libEGL_adreno.so
	cp $< $@

$(BUILD)/libgsl.so: gl-shim/libgsl_shim.c | $(BUILD)
	$(GUEST_CC) -shared -fPIC -O2 -Wall -o $@ $<

$(BUILD)/libsigsegv-chain.so: gl-shim/sigsegv_chain.c | $(BUILD)
	$(GUEST_CC) -shared -fPIC -O2 -Wall -o $@ $<

$(BUILD)/libdsi-synth.so: gl-shim/dsi_synth.c | $(BUILD)
	$(GUEST_CC) -shared -fPIC -O2 -Wall -o $@ $< -lpthread

$(BUILD)/gl-host: gl-shim/gl_host.c | $(BUILD)
	$(HOST_CC) -O2 -Wall -o $@ $< $$(pkg-config --cflags --libs $(HOST_PKGS)) -lm

clean:
	rm -rf $(BUILD)
