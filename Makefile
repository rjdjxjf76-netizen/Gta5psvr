# Builds out/gta5psvr.prx, a GoldHEN plugin. Same recipe as the hitman3 plugin.
# Needs OO_PS4_TOOLCHAIN (OpenOrbis release), GOLDHEN_SDK (GoldHEN_Plugins_SDK after `make`), clang, ld.lld.

TOOLCHAIN := $(OO_PS4_TOOLCHAIN)
GH_SDK    := $(GOLDHEN_SDK)

ifeq ($(TOOLCHAIN),)
$(error Set OO_PS4_TOOLCHAIN to your OpenOrbis toolchain directory)
endif
ifeq ($(GH_SDK),)
$(error Set GOLDHEN_SDK to a GoldHEN_Plugins_SDK checkout where `make` has been run)
endif

NAME   := gta5psvr
OUT    := out
OBJDIR := $(OUT)/obj

# Only libraries every game process has. Anything else is resolved at run time.
LIBS := -lSceLibcInternal -lGoldHEN_Hook -lkernel

SRCS := $(wildcard src/core/*.cpp) $(wildcard src/orbis/*.cpp)
OBJS := $(patsubst src/%.cpp,$(OBJDIR)/%.o,$(SRCS))

CXXFLAGS := --target=x86_64-pc-freebsd12-elf -MMD -MP -fPIC -funwind-tables -c -std=gnu++20 -O2 -Wall -Wextra \
            -fno-exceptions -fno-rtti -fno-threadsafe-statics \
            -isysroot $(TOOLCHAIN) -isystem $(TOOLCHAIN)/include/c++/v1 -isystem $(TOOLCHAIN)/include \
            -I$(GH_SDK)/include -Isrc/core -Isrc/orbis

LDFLAGS := -m elf_x86_64 -pie --script $(TOOLCHAIN)/link.x -e _init --eh-frame-hdr \
           -L$(TOOLCHAIN)/lib -L$(GH_SDK) $(LIBS)

CXX  := clang++
LD   := ld.lld
CDIR := linux
ifeq ($(shell uname -s),Darwin)
    CXX  := /usr/local/opt/llvm/bin/clang++
    LD   := /usr/local/opt/llvm/bin/ld.lld
    CDIR := macos
endif

ELF  := $(OUT)/$(NAME).elf
OELF := $(OUT)/$(NAME).oelf
PRX  := $(OUT)/$(NAME).prx

.PHONY: all clean
.DEFAULT_GOAL := all

all: $(PRX)

$(PRX): $(OBJS)
	$(LD) $(GH_SDK)/build/crtprx.o $(OBJS) -o $(ELF) $(LDFLAGS)
	$(TOOLCHAIN)/bin/$(CDIR)/create-fself -in=$(ELF) -out=$(OELF) --lib=$(PRX) --paid 0x3800000000000011

$(OBJDIR)/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -o $@ $<

-include $(OBJS:.o=.d)

clean:
	rm -rf $(OUT)
