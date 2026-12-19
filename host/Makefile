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

all: $(OBJS) $(OUT)/linoxs-vm $(OUT)/linoxs $(OUT)/linoxs-image $(OUT)/linoxs-window $(NET) $(TESTS)

# The program: host objects plus main.c. It loads the kernel image at run
# time (decision 0003), so it does not depend on the kernel build.
$(OUT)/linoxs-vm: main.c $(OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) main.c $(OBJS) $(LIBS) -o $@
	@$(SIGN) $@ 2>/dev/null

# The CLI: a separate program that links nothing from the host or kernel.
$(OUT)/linoxs: $(wildcard $(ROOT)/cli/*.c $(ROOT)/cli/*.h) $(ROOT)/guest/init/session.h
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -Wall -Wextra $(filter %.c,$^) -lz -o $@

# The image store (decision 0007): a separate program, system frameworks only.
$(OUT)/linoxs-image: $(ROOT)/image/linoxs-image.swift
	@mkdir -p $(dir $@)
	swiftc -O -parse-as-library -swift-version 5 $< -o $@

# Linux windows as the Mac's (decision 0013): a separate program, system
# frameworks only. Metal compiles its few shaders when it starts.
$(OUT)/linoxs-window: $(wildcard $(ROOT)/window/*) $(ROOT)/guest/init/windows.h
	@mkdir -p $(dir $@)
	$(CC) -O2 -g -Wall -Wextra -Wno-unused-parameter -fobjc-arc $(filter %.m,$^) \
		-framework Cocoa -framework Metal -framework QuartzCore -framework ImageIO -framework Carbon -o $@

# The NAT helper (decision 0006): a separate program; links libslirp, not
# the host or kernel.
$(OUT)/linoxs-net: $(ROOT)/net/linoxs-net.c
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
-include $(OBJS:.o=.d)
