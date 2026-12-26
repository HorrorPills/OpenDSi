# SPDX-License-Identifier: CC0-1.0
#
# SPDX-FileContributor: Antonio Niño Díaz, 2023-2026

BLOCKSDS	?= /opt/blocksds/core
BLOCKSDSEXT	?= /opt/blocksds/external
WONDERFUL_TOOLCHAIN	?= /opt/wonderful

# User config
# ===========

NAME		?= OpenDSi

GAME_TITLE	?= OpenDSi
GAME_SUBTITLE	?= NDS and GBA loader
GAME_AUTHOR	?= clean-room build
GAME_ICON	?= $(BLOCKSDS)/sys/icon.gif

# A compile_commands.json file is created if this is set to 1
COMPDB		?= 0

# DLDI and internal SD slot of DSi
# --------------------------------

# Root folder of the SD image
SDROOT		?= sdroot
# Name of the generated image it "DSi-1.sd" for no$gba in DSi mode
SDIMAGE		?= image.bin

# Source code paths
# -----------------

# List of folders to combine into the root of NitroFS:
NITROFSDIR	?= updater/fs

# Tools
# -----

MAKE		:= make
RM		:= rm -rf

# Verbose flag
# ------------

ifeq ($(VERBOSE),1)
V		:=
else
V		:= @
endif

# Build artfacts
# --------------

ROM		:= $(NAME).nds

# Targets
# -------

.PHONY: all clean arm9 arm7 dldipatch sdimage

all: $(ROM)

clean:
	@echo "  CLEAN"
	$(V)$(MAKE) -f Makefile.arm9 clean --no-print-directory
	$(V)$(MAKE) -f Makefile.arm7 clean --no-print-directory
	$(V)$(RM) $(ROM) build $(SDIMAGE) compile_commands.json

# v152c (review D1): the instruction profiler is a DEV diagnostic (DEV counters and
# autorun commands); its ITCM counters move gba_run to main RAM. Not for speed evidence.
ifeq ($(IPROF),1)
override DEV := 1
export DEV
endif

# Release defaults: the lean mixer path in ITCM and the NWRAM hot-code tier
# (DSi Lazarus bench 2026-11-29: 56.9 fps with both, 52.0 without; TEST_LOG
# "DSi results 2026-11-29"). M4AFAST=0 TIER=0: the plain release build.
# DEV builds: the same rules on by run-time defaults (v145f: tier, m4a, MRS, short RAM chains).
ifneq ($(DEV),1)
M4AFAST		?= 1
TIER		?= 1
# Direct jumps between translated blocks. All tests on the DSi use this option.
XDEF		?= -DODSI_XLINK
endif

# Release and DEV objects differ (ODSI_DEV): a mode change cleans the ARM9 build.
BUILD_MODE := $(if $(DEV),dev,release)$(if $(IPROF),-iprof,)$(if $(XLPROF),-xlprof,)$(if $(filter 1,$(M4AFAST)),-m4afast,)$(if $(filter 1,$(TIER)),-tier,)$(if $(XDEF),-x$(subst $() ,,$(XDEF)),)
# DS card games: the two SD card engines (cardeng/) as byte arrays in the ARM9 binary.
CARDENG	:= $(filter-out %.elf,$(wildcard cardeng/*))
arm9/source/nds_blobs.c: $(CARDENG)
	@echo "  CARDENG $@"
	$(V)PATH="$(WONDERFUL_TOOLCHAIN)/toolchain/gcc-arm-none-eabi/bin:$$PATH" sh cardeng/build.sh >/dev/null

arm9: arm9/source/nds_blobs.c
	$(V)if [ -f build/.mode ] && [ "$$(cat build/.mode)" != "$(BUILD_MODE)" ]; then \
		echo "  MODE $(BUILD_MODE): clean ARM9 objects"; $(MAKE) -f Makefile.arm9 clean --no-print-directory >/dev/null; fi
	$(V)mkdir -p build && echo $(BUILD_MODE) > build/.mode
	$(V)+$(MAKE) -f Makefile.arm9 COMPDB=$(COMPDB) IPROF=$(IPROF) XLPROF=$(XLPROF) M4AFAST=$(M4AFAST) TIER=$(TIER) XDEF="$(XDEF)" --no-print-directory

arm7:
	$(V)+$(MAKE) -f Makefile.arm7 COMPDB=$(COMPDB) --no-print-directory

ifeq ($(COMPDB),1)
# Add an additional dependency to the "all" rule
all: compile_commands.json

compile_commands.json: arm9 arm7
	@echo "  MERGE   compile_commands.json"
	$(V)$(WONDERFUL_TOOLCHAIN)/bin/wf-compile-commands-merge $@ \
		build/*/compile_commands.json
endif

ifneq ($(strip $(NITROFSDIR)),)
# Additional arguments for ndstool
NDSTOOL_ARGS	:= -d $(NITROFSDIR)

# Make the NDS ROM depend on the filesystem only if it is needed
$(ROM): updater/fs/upd.bin
updater/fs/upd.bin: $(filter-out updater/fs updater/test_host.c,$(wildcard updater/*)) $(wildcard ../third_party/bearssl/src/*)
	@echo "  UPDATER $@"
	$(V)PATH="$(WONDERFUL_TOOLCHAIN)/toolchain/gcc-arm-none-eabi/bin:$$PATH" sh updater/build.sh >/dev/null
endif

# Combine the title strings
ifeq ($(strip $(GAME_SUBTITLE)),)
    GAME_FULL_TITLE := $(GAME_TITLE);$(GAME_AUTHOR)
else
    GAME_FULL_TITLE := $(GAME_TITLE);$(GAME_SUBTITLE);$(GAME_AUTHOR)
endif

$(ROM): arm9 arm7
	@echo "  NDSTOOL $@"
	$(V)head -c 156 /dev/zero > build/blank_logo.bin
	$(V)$(BLOCKSDS)/tools/ndstool/ndstool -c $@ \
		-7 build/arm7.elf -9 build/arm9.elf \
		-b $(GAME_ICON) "$(GAME_FULL_TITLE)" \
		-o build/blank_logo.bin \
		$(NDSTOOL_ARGS)

sdimage:
	@echo "  MKFATIMG $(SDIMAGE) $(SDROOT)"
	$(V)$(BLOCKSDS)/tools/mkfatimg/mkfatimg -t $(SDROOT) $(SDIMAGE)

dldipatch: $(ROM)
	@echo "  DLDIPATCH $(ROM)"
	$(V)$(BLOCKSDS)/tools/dldipatch/dldipatch patch \
		$(BLOCKSDS)/sys/dldi_r4/r4tf.dldi $(ROM)
