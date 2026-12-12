API ?= 35

NDK_ROOT ?= $(or $(ANDROID_NDK_HOME),$(ANDROID_NDK_ROOT))

# The NDK ships one prebuilt toolchain per host. Hardcoding linux-x86_64 breaks
# the build on macOS (and on the x86_64 binaries that Apple silicon runs under
# Rosetta), so detect the host instead.
HOST_OS := $(shell uname -s | tr '[:upper:]' '[:lower:]')
ifeq ($(HOST_OS),darwin)
  NDK_HOST := darwin-x86_64
else
  NDK_HOST := linux-x86_64
endif

NDK_CC := $(NDK_ROOT)/toolchains/llvm/prebuilt/$(NDK_HOST)/bin/aarch64-linux-android$(API)-clang

SRCS := \
  src/core/main.c \
  src/core/util.c \
  src/core/slide.c \
  src/core/fops.c \
  src/core/pipe_physrw.c \
  src/core/root.c \
  src/core/miniadb.c \
  src/core/umh_root.c \
  src/core/sendmsg_carrier.c \
  src/core/kstack.c

CFLAGS := -O2 -Wall -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
  -Isrc/core -Isrc/devices -DTARGET_CONFIG_H=\"aquos_r5g/target.h\" \
  -DUSE_SENDMSG_CARRIER=1
LDFLAGS := -fPIE -pie -pthread

.PHONY: all clean su sud bpstat

all: ghostlock

ghostlock: $(SRCS)
	$(NDK_CC) $(CFLAGS) $(LDFLAGS) $^ -o $@

# The root daemon and its client (see README_S3290.md).  Not part of `all`:
# they are only useful once the chain has run.
su: scripts/su.c
	$(NDK_CC) -O2 -Wall -Wextra -fPIE -pie $< -o scripts/su

sud: scripts/sud.c
	$(NDK_CC) -O2 -Wall -Wextra -fPIE -pie $< -o scripts/sud

# Diagnostic: reads selinux_ss.status_page and the pfn the kernel derives from
# it with two perf execution breakpoints.  `ghostlock --status-page` does the
# same thing internally; this one exists to re-measure on a new build without
# running the chain.  Not part of `all`.
bpstat: scripts/bpstat.c
	$(NDK_CC) -O2 -Wall -Wextra -D_GNU_SOURCE -fPIE -pie $< -o scripts/bpstat

clean:
	rm -f ghostlock scripts/su scripts/sud scripts/bpstat
