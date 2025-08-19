
CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Os -s -Wl --gc-sections -Wall -Wextra -Wpedantic -Iinclude
LDFLAGS ?= 
UNAME_S := $(shell uname -s)

ifeq ($(UNAME_S),Linux)
SRC = src/value.c src/bytecode.c src/vm.c src/host.c src/policy.c src/util.c src/platform_posix.c src/main.c
else
SRC = src/value.c src/bytecode.c src/vm.c src/host.c src/policy.c src/util.c src/platform_win.c src/main.c
endif
OBJ = $(SRC:.c=.o)

all: bcvm

bcvm: $(OBJ)
ifeq ($(UNAME_S),Linux)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDFLAGS)
else
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDFLAGS)
endif

clean:
	rm -f $(OBJ) bcvm

.PHONY: all clean
