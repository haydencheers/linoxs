# SPDX-License-Identifier: GPL-2.0
# linoxs macOS host. Wildcard rules on purpose: adding a file under
# os-darwin/ or a test under tests/ needs no edit here, so parallel work on
# different host files never collides in this Makefile.
#
#   make            build the host objects, build/host/linoxs-vm (kernel host),
#                   build/host/linoxs (the CLI, ../cli) and the tests
#   make test       run every tests/test_*.c; each prints PASS/FAIL lines
#   make gen        regenerate the contract from tools/hostabi
#
# Objects are linked directly, not from an archive, so a real downcall in
# os-darwin/*.c overrides its weak aborting stub in os-darwin/gen/stubs.c.

ROOT    := $(abspath ..)
OUT     := $(ROOT)/build/host
CC      := clang
CFLAGS  := -O2 -g -Wall -Wextra -Werror=implicit-function-declaration \
           -Werror=incompatible-pointer-types -Iinclude -MMD -MP
SIGN    := codesign --sign - --force --entitlements $(ROOT)/spikes/hvf-trap/entitlements.plist

SRCS    := $(wildcard os-darwin/*.c) $(wildcard os-darwin/gen/*.c)
ASRCS   := $(wildcard os-darwin/*.S)
OBJS    := $(patsubst %.c,$(OUT)/%.o,$(SRCS)) $(patsubst %.S,$(OUT)/%.o,$(ASRCS))
LIBS    := -framework Hypervisor
TESTS   := $(patsubst tests/%.c,$(OUT)/tests/%,$(wildcard tests/test_*.c))

# The NAT helper needs libslirp (and glib); built only when it is installed
# (brew install libslirp).
SLIRP   ?= $(firstword $(wildcard /opt/homebrew/opt/libslirp /usr/local/opt/libslirp))
GLIB    ?= $(firstword $(wildcard /opt/homebrew/opt/glib /usr/local/opt/glib))
NET     := $(if $(SLIRP),$(OUT)/linoxs-net)
# compose.yaml (plan R.8): libyaml, linked in (brew install libyaml)
YAML    ?= $(firstword $(wildcard /opt/homebrew/opt/libyaml /usr/local/opt/libyaml))

all: $(OBJS) $(OUT)/linoxs-vm $(OUT)/linoxs $(OUT)/linoxs-image $(OUT)/linoxs-desktop $(OUT)/Linoxs.app/Contents/MacOS/Linoxs $(OUT)/linoxs-window $(OUT)/linoxs-gpu $(NET) $(TESTS)

# The program: host objects plus main.c. It loads the kernel image at run
# time (decision 0003), so it does not depend on the kernel build.
$(OUT)/linoxs-vm: main.c $(OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) main.c $(OBJS) $(LIBS) -o $@
	@$(SIGN) $@ 2>/dev/null

# The CLI: a separate program that links nothing from the host or kernel.
$(OUT)/linoxs: $(wildcard $(ROOT)/cli/*.c $(ROOT)/cli/*.h) $(ROOT)/guest/init/session.h $(ROOT)/guest/init/windows.h
	@mkdir -p $(dir $@)
	@test -n "$(YAML)" || { echo "linoxs needs libyaml to build: brew install libyaml" >&2; exit 1; }
	$(CC) -O2 -g -Wall -Wextra -I$(YAML)/include -DLINOXS_VERSION='"$(shell git -C $(ROOT) log -1 --format='%h, %cs' 2>/dev/null)"' $(filter %.c,$^) $(YAML)/lib/libyaml.a -lz -framework AudioToolbox -framework CoreAudio -framework CoreServices -o $@

# The image store (decision 0007): a separate program, system frameworks only.
$(OUT)/linoxs-image: $(ROOT)/image/linoxs-image.swift
	@mkdir -p $(dir $@)
	swiftc -O -parse-as-library -swift-version 5 $(filter %.swift,$^) -o $@

# The Mac app, a front for linoxs (SwiftUI)
$(OUT)/Linoxs.app/Contents/MacOS/Linoxs: $(ROOT)/app/Linoxs.swift $(ROOT)/app/UITest.swift $(ROOT)/app/Info.plist $(ROOT)/app/Linoxs.icns
	@mkdir -p $(dir $@) $(OUT)/Linoxs.app/Contents/Resources
	cp $(ROOT)/app/Info.plist $(OUT)/Linoxs.app/Contents/Info.plist
	cp $(ROOT)/app/Linoxs.icns $(OUT)/Linoxs.app/Contents/Resources/Linoxs.icns
	swiftc -O -parse-as-library -swift-version 5 $(filter %.swift,$^) -o $@

# Whole desktops in one window: a shell script
$(OUT)/linoxs-desktop: $(ROOT)/cli/linoxs-desktop.sh
	@mkdir -p $(dir $@)
	install -m 755 $< $@

# Linux windows as the Mac's (decision 0013): a separate program, system
# frameworks only. Metal compiles its few shaders when it starts.
$(OUT)/linoxs-window: $(wildcard $(ROOT)/window/*) $(ROOT)/guest/init/windows.h
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -Wall -Wextra -Wno-unused-parameter -fobjc-arc $(filter %.m,$^) \
		-framework Cocoa -framework Metal -framework QuartzCore -framework ImageIO -framework Carbon -framework UserNotifications -framework UniformTypeIdentifiers -o $@

# The GPU for Linux programs (decision 0014): a separate program, of ours and
# the parts of virglrenderer (MIT) that it needs. It loads the Mac's Vulkan
# driver (brew install mesa) when it starts, so it builds without that.
GPU     := $(ROOT)/gpu
VIRGL   := $(GPU)/virglrenderer
GPUGEN  := $(OUT)/gpu/gen/vkr_queue_gen.h
GPUSRC  := $(wildcard $(VIRGL)/src/venus/*.c) $(VIRGL)/src/virgl_util.c $(wildcard $(VIRGL)/src/mesa/util/*.c)
GPUOBJS := $(patsubst $(GPU)/%.c,$(OUT)/gpu/%.o,$(GPUSRC)) $(OUT)/gpu/main.o $(OUT)/gpu/device.o $(OUT)/gpu/vulkan.o $(OUT)/gpu/spirv.o
GPUINC  := -include $(GPU)/config.h -I$(GPU) -I$(OUT)/gpu/gen $(addprefix -isystem $(VIRGL)/,src src/mesa \
           src/mesa/pipe src/mesa/compat src/gallium/auxiliary src/venus include)

$(GPUGEN): $(VIRGL)/src/venus/vkr_device_object.py $(VIRGL)/src/venus/vkr_device_object.json
	@mkdir -p $(dir $@)
	python3 -I $< -o $(dir $@) $(VIRGL)/src/venus/vkr_device_object.json

$(OUT)/gpu/virglrenderer/%.o: $(VIRGL)/%.c $(GPUGEN)
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -w -MMD -MP $(GPUINC) -c $< -o $@

$(OUT)/gpu/%.o: $(GPU)/%.c $(GPUGEN)
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -Wall -Wextra -MMD -MP $(GPUINC) -c $< -o $@

$(OUT)/linoxs-gpu: $(GPUOBJS)
	$(CC) $(GPUOBJS) -framework Metal -lobjc -o $@

# The NAT helper (decision 0006): a separate program; links libslirp, not
# the host or kernel.
$(OUT)/linoxs-net: $(ROOT)/net/linoxs-net.c $(ROOT)/net/networks.c
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -Wall -Wextra -I$(SLIRP)/include/slirp $< \
		-L$(SLIRP)/lib -lslirp -L$(GLIB)/lib -lglib-2.0 -o $@

$(OUT)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) -Ios-darwin -c $< -o $@

# Each test links every host object, so it exercises real implementations
# (and aborts loudly if it reaches a stub).
$(OUT)/tests/%: tests/%.c $(OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $< $(OBJS) $(LIBS) -o $@
	@$(SIGN) $@ 2>/dev/null

test: $(TESTS)
	@fail=0; for t in $(TESTS); do echo "== $$(basename $$t)"; $$t || fail=1; done; exit $$fail

gen:
	python3 -I $(ROOT)/tools/hostabi/gen.py

clean:
	rm -rf $(OUT)

.PHONY: all test gen clean
-include $(OBJS:.o=.d) $(GPUOBJS:.o=.d)
