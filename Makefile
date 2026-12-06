CC ?= gcc
MODE ?= perf

ifeq ($(MODE),size)
  OPT_FLAGS = -Os -s -ffunction-sections -fdata-sections
  LD_OPT    = -Wl,--gc-sections
else ifeq ($(MODE),debug)
  OPT_FLAGS = -g -O0
  LD_OPT    =
else ifeq ($(MODE),lowpower)
  OPT_FLAGS = -Os -s -fno-unroll-loops -ffunction-sections -fdata-sections
  LD_OPT    = -Wl,--gc-sections
else
  OPT_FLAGS = -O3 -s
  LD_OPT    =
endif

CFLAGS_CORE = $(OPT_FLAGS) -std=c11 -Wall -Wextra -Wno-format-truncation -Wno-unused-parameter
CFLAGS_VM   = $(OPT_FLAGS) -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation
CFLAGS_CLI  = $(OPT_FLAGS) -std=c11 -Wall -Wextra -Werror -Wno-format-truncation

ifeq ($(OS),Windows_NT)
  EXT        = .exe
  LDLIBS_VM  = -lws2_32 -lwinhttp -luser32 -lgdi32 -lwinmm -lm
  LDLIBS_C   = -lm
else
  EXT        =
  LDLIBS_VM  = -lpthread -ldl -lm
  LDLIBS_C   = -lm
endif

NEXUSC_SRCS = $(sort $(filter-out src/nexus_vm.c src/nexus_cli.c, $(wildcard src/*.c)))
NEXUSC_HDRS = $(sort $(wildcard src/*.h))

.PHONY: all bootstrap clean test test-compiler test-vm

all: build/nexusc$(EXT) build/nexus-dyn$(EXT) build/nexus$(EXT)

build/nexusc$(EXT): $(NEXUSC_SRCS) $(NEXUSC_HDRS)
	@mkdir -p build
	$(CC) $(CFLAGS_CORE) $(NEXUSC_SRCS) -o $@ $(LD_OPT) $(LDLIBS_C)

build/nexus-dyn$(EXT): src/nexus_vm.c src/nexus_jit.h
	@mkdir -p build
	$(CC) $(CFLAGS_VM) src/nexus_vm.c -o $@ $(LD_OPT) $(LDLIBS_VM)

build/nexus$(EXT): src/nexus_cli.c
	@mkdir -p build
	$(CC) $(CFLAGS_CLI) src/nexus_cli.c -o $@ $(LD_OPT)

bootstrap: build/nexusc$(EXT)
ifeq ($(OS),Windows_NT)
	powershell -ExecutionPolicy Bypass -File scripts/bootstrap_selfhost.ps1
else
	./build/nexusc build selfhost/nexus_self.nx --no-cache -o build/nexus_self
endif

test-compiler: build/nexusc$(EXT)
	./build/nexusc$(EXT) test

test-vm: build/nexus-dyn$(EXT) build/nexus$(EXT)
	./build/nexus$(EXT) test

test: all test-compiler test-vm

clean:
	rm -f build/nexusc$(EXT) build/nexus-dyn$(EXT) build/nexus$(EXT) build/nexus_self$(EXT) build/nexus_self_s*$(EXT)