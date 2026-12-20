# kwm build settings — edit to taste, then `make clean && make`

KWM_VERSION = 0.1.0

# paths
PREFIX = /usr/local

# compiler / linker flags
#   -Os                        size optimisation (this WM should stay tiny)
#   -D_GNU_SOURCE              getline/strtok_r/inotify visibility
#   gc-sections + ffunction-sections   drop unused code from the binary
CC ?= cc
CPPFLAGS = -D_GNU_SOURCE -DVERSION=\"$(KWM_VERSION)\" -I.
CFLAGS   = -Os -std=c99 -Wall -Wextra -ffunction-sections -fdata-sections \
           -fno-asynchronous-unwind-tables
LDFLAGS  = -Wl,--gc-sections
LIBS     = -lX11

# optional: multi-monitor support via XRandR (auto-detected)
HAS_XRANDR := $(shell pkg-config --exists xrandr 2>/dev/null && echo yes || echo no)
ifeq ($(HAS_XRANDR),yes)
CPPFLAGS += -DKWM_XRANDR $(shell pkg-config --cflags xrandr)
LIBS     += $(shell pkg-config --libs xrandr)
endif

# optional: hand-written x86_64 asm helpers (auto-detected; KWM_NO_ASM=1 disables)
ARCH := $(shell uname -m 2>/dev/null)
ifeq ($(ARCH),x86_64)
ASM_OBJ = src/x86_64.o
else
ASM_OBJ =
endif
ifeq ($(KWM_NO_ASM),1)
ASM_OBJ =
CPPFLAGS += -DKWM_NO_ASM
endif