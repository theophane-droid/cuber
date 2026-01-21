
CC ?= gcc

# Compile flags (do NOT put linker flags here)
CFLAGS ?= -std=c11 -O2 -Os -Wall -Wextra -Wpedantic -Iinclude -fdata-sections -ffunction-sections

# Link flags / libs
LDFLAGS ?= -Wl,--gc-sections -s
LDLIBS ?= -lcurl
UNAME_S := $(shell uname -s)

ifeq ($(UNAME_S),Linux)
  CFLAGS += -D_POSIX_C_SOURCE=200809L
  LDLIBS += -ldl
SRC = src/value.c src/bytecode.c src/host.c src/policy.c src/util.c src/vm_cfg.c src/vm_ckpt.c src/vm_core.c src/vm_exec.c src/platform_posix.c src/main.c
else
SRC = src/value.c src/bytecode.c src/host.c src/policy.c src/util.c src/vm_cfg.c src/vm_ckpt.c src/vm_core.c src/vm_exec.c src/platform_win.c src/main.c
endif
OBJ = $(SRC:.c=.o)

all: bcvm

bcvm: $(OBJ)
ifeq ($(UNAME_S),Linux)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDFLAGS) $(LDLIBS)
else
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDFLAGS) $(LDLIBS)
endif

clean:
	rm -f $(OBJ) bcvm

docs-sync:
	./tools/sync_docs.sh

docs: docs-sync
	hugo -s site -d public

docs-serve: docs-sync
	hugo server -s site -D

.PHONY: all clean docs docs-sync docs-serve
