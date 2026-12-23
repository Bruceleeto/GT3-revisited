#
# GT3 Revisited - one top-level Makefile
#
#   make               build the game -> build/linux/gt3r
#   make run           build, then run it on the disc image in disc/
#   make tests         build the unit tests -> build/linux/gt3r_tests
#   make gt3tool       build the disc tools -> build/linux/gt3tool
#   make diffharness   the original's routines beside ours -> build/linux/gt3r_diffharness
#   make assets        extract the disc's files into pc/ (git-ignored)
#   make dc            the Dreamcast build (KallistiOS) -> gt3r.elf: for now a headless race from /pc
#   make cdi           gt3r.cdi, a selfboot disc that starts in a race on the test track (Midfield)
#   make dcsim         that program for this PC on KOS's malloc in the Dreamcast's RAM -> build/dcsim/gt3r
#                      (after make dc; DCSIM_MEGS=16 for 16 MB): what holds the memory
#   make check         build and run the unit tests
#   make clean         remove build/linux/
#
# Everything is compiled and linked straight into each executable: no static
# libraries, no CMake, no downloads.
#
# Options:
#   DEBUG=1            debug build (-O0 -g)
#   DISC=<iso>         disc image for `make run` (default: the .iso in disc/)
#   V=1                show full command lines
#
# Needs: the submodules (git submodule update --init: sh4zam, AICAflow), a C++20 compiler, Python 3, and SDL3 (3.4 or later) and zlib
# development files, 32-bit (i386).
#

PLATFORM ?= linux
DEBUG    ?= 0
VERSION  := 0.9.7

ifeq ($(PLATFORM),dc)
  ifndef KOS_BASE
    $(error PLATFORM=dc needs the KOS environment: source /opt/toolchains/dc/kos/environ.sh, or use make dc)
  endif
else ifneq ($(PLATFORM),linux)
  $(error PLATFORM must be linux or dc)
endif

CXX     ?= g++
PYTHON  ?= python3
PKG     ?= pkg-config

BUILD := build/$(PLATFORM)
GEN   := $(BUILD)/gen
OBJ   := $(BUILD)/obj
EXE   := $(BUILD)/gt3r
TESTS := $(BUILD)/gt3r_tests
TOOL  := $(BUILD)/gt3tool
DIFF  := $(BUILD)/gt3r_diffharness

ifeq ($(V),1)
  Q :=
  say :=
else
  Q := @
  say = @printf '  %-6s %s\n' $(1) $(2);
endif

# ---- flags -------------------------------------------------------------------

ifeq ($(DEBUG),1)
  OPT    := -O0 -g
  CONFIG := Debug
else
  OPT    := -O2 -DNDEBUG
  CONFIG := Release
endif

# 32-bit, like the Dreamcast.
ARCH        := -m32 -msse2 -mfpmath=sse
PKG_32      := PKG_CONFIG_LIBDIR=/usr/lib/i386-linux-gnu/pkgconfig:/usr/share/pkgconfig $(PKG)
DEPS_CFLAGS := $(shell $(PKG_32) --cflags sdl3 zlib)
DEPS_LIBS   := $(shell $(PKG_32) --libs sdl3 zlib)

CPPFLAGS := -DGT3R_GLES=1 -D_FILE_OFFSET_BITS=64 -DGT3R_BUILD_CONFIG='"$(CONFIG)"' \
  -Isrc -I$(GEN) -isystem third_party/khronos -isystem third_party/stb -isystem third_party/sh4zam/include $(DEPS_CFLAGS)
CXXFLAGS := -std=c++20 $(ARCH) $(OPT) -Wall -Wextra -Wno-unused-parameter -MMD -MP
LDLIBS   := $(DEPS_LIBS) -lm -pthread

# The Dreamcast: kos-c++ adds KOS's flags, includes and (when linking) libraries. KOS's libstdc++
# (AICAflow, the sound chip's driver, builds itself: third_party/aicaflow)
# leaves out std::snprintf and std::strtoull without the two C99 switches. LTO is on but for the
# files with loops in assembly (DC_ASM), which it would lose.
AFX     := third_party/aicaflow/driver
AFX_LIB := $(AFX)/sh4/libaicaflow_host.a
AFX_INC := $(addprefix -isystem $(AFX)/,sh4/include include format/include)
ifeq ($(PLATFORM),dc)
  override CXX := kos-c++
  ARCH     :=
  CPPFLAGS := -D_GLIBCXX_USE_C99_STDIO=1 -D_GLIBCXX_USE_C99_STDLIB=1 -DGT3R_BUILD_CONFIG='"$(CONFIG)"' -DGT3R_GLES=1 \
    -Isrc -I$(GEN) -isystem build/dc/sdlinc -isystem third_party/khronos -isystem third_party/stb -isystem third_party/sh4zam/include $(AFX_INC)
  CXXFLAGS := -std=gnu++23 $(OPT) -flto=4 -fno-fat-lto-objects -ffunction-sections -fdata-sections -Wall -Wno-unused-parameter -Wno-format -Wno-sign-compare -MMD -MP
  LDLIBS   := -flto=4 -Wl,--gc-sections -Wl,-Map,$(BUILD)/gt3r.map -lz -lpthread -lm
endif

# ---- sources -----------------------------------------------------------------

# The engine: every source under src/ except the app's (screens register
# themselves, so the app's files go into the executable that wants them).
ENGINE := $(sort $(shell find src -name '*.cpp' -not -path 'src/app/*' -not -path 'src/platform/dc/*'))
APP    := $(sort $(wildcard src/app/*.cpp))

# The unit tests, with the app files they test.
TEST_SRC := $(sort $(wildcard tests/*.cpp)) \
  src/app/ui.cpp src/app/ui_font.cpp src/app/button_prompts.cpp src/app/menu_widgets.cpp \
  src/app/online_lobby.cpp src/app/text_keyboard.cpp src/app/screen_touch_overlay.cpp \
  src/app/replay_timeline.cpp src/app/replay_scrubber.cpp src/app/video_export.cpp \
  src/app/suspend_probe.cpp src/app/suspend_ux.cpp

# The Dreamcast (make dc): src/platform/dc and what its race needs, into a library the linker takes
# from only what is used. Whole folders where every file builds there, else the files one by one.
DC_DIRS := src/base src/disc src/formats src/formats/course src/formats/db src/formats/menu src/formats/model \
  src/formats/ps2 src/formats/text src/game/data src/sim src/sim/exact src/track src/vfs
DC_LIB_SRC := $(filter-out src/base/log_file.cpp src/formats/ps_adpcm.cpp,$(sort $(foreach d,$(DC_DIRS),$(wildcard $(d)/*.cpp)))) \
  src/game/gt_parts.cpp src/input/virtual_pad.cpp \
  src/race/backend.cpp src/race/car_lamp_list.cpp src/race/car_lamp_set.cpp src/race/demo_replay.cpp \
  src/race/exact_car.cpp src/race/exact_demo.cpp src/race/exact_field.cpp src/race/exact_setup.cpp \
  src/race/field.cpp src/race/interp.cpp src/race/net_race.cpp
DC_SRC := $(sort $(wildcard src/platform/dc/*.cpp))
DC_SOUND := $(addprefix src/platform/dc/,dc_audio_engine.cpp dc_sound.cpp dc_voices.cpp) # (not in make dcsim)
DC_PC_AUDIO := src/audio/audio_engine.cpp src/audio/voice_mixer.cpp src/audio/spu_reverb.cpp # (DC_SOUND's in their place)
# The game for the Dreamcast: the app and the whole engine, SDL3's headers (the host's) with the functions it uses
# written on KOS (src/platform/dc/sdl_*.cpp). The race test (main_dc.cpp) stays for make dcsim.
# The PC's own screens and services, not the game's: left out of the Dreamcast build (src/platform/dc/dc_pc_stubs.cpp stands
# in for what the game still names).
DC_PC_ONLY := $(addprefix src/app/,screen_event_creator.cpp screen_online.cpp online_lobby.cpp online_pickers.cpp \
  screen_quick_race.cpp screen_save_editor.cpp screen_database.cpp screen_mods.cpp benchmark.cpp screen_new_livery.cpp \
  screen_model_viewer.cpp screen_cars.cpp screen_menu.cpp screen_browser.cpp screen_touch_editor.cpp screen_sound.cpp \
  screen_text.cpp screen_courses.cpp device_test.cpp video_export.cpp screen_jukebox.cpp screen_file_browser.cpp \
  updates.cpp presence.cpp gles_probe.cpp screen_settings.cpp screen_setup.cpp screen_suspended.cpp)
# Online play (none on the Dreamcast).
DC_PC_ONLY += $(filter-out src/net/protocol.cpp,$(wildcard src/net/*.cpp)) src/app/screen_race_online.cpp
# Mods and the player's own content (none on the Dreamcast).
DC_PC_ONLY += $(addprefix src/,vfs/mod_archive.cpp vfs/mod_manifest.cpp vfs/mod_wheels.cpp game/mod_package.cpp \
  game/livery_package.cpp game/gt_mode_mods.cpp game/data/mod_car_dealer.cpp game/data/mod_cars.cpp game/data/mod_events.cpp \
  formats/model/gltf.cpp formats/model/gltf_export.cpp formats/model/livery_transfer.cpp formats/course/course_glb.cpp \
  formats/course/layout_glb.cpp formats/course/road_glb.cpp formats/course/course_native.cpp formats/texture_pack.cpp \
  formats/pcsx2_textures.cpp race/custom_music.cpp audio/music_file.cpp audio/vorbis_decoder.cpp race/custom_paints.cpp \
  race/livery_template.cpp)
DC_GAME_SRC := $(filter-out src/platform/dcsim/% src/app/main.cpp $(DC_PC_ONLY) $(DC_PC_AUDIO),$(ENGINE) $(APP))
DC_GAME_OWN := $(filter-out src/platform/dc/main_dc.cpp,$(DC_SRC)) src/app/main.cpp \
  src/app/screen_gt3menu.cpp src/app/screen_movies.cpp # (main: KOS asks after the archive; the screens: only their registration names
# them, so the linker would leave them in it)
DC_ELF := $(BUILD)/gt3r.elf
DC_LIB := $(BUILD)/libgt3r.a

# The disc tools.
TOOL_SRC := $(sort $(wildcard tools/gt3tool/*.cpp))

# The differential harness (docs/dev/DIFF_HARNESS.md): never part of the game.
DIFF_SRC := $(sort $(wildcard tools/diffharness/*.cpp))

# Generated: the version, the build information, the UI fonts (Barlow and
# PromptFont, SIL OFL 1.1), the window icon.
VERSION_H  := $(GEN)/gt3r_version.h
BUILD_INFO := $(GEN)/build_info_data.cpp
FONTS_CPP  := $(GEN)/ui_font_data.cpp
FONTS := \
  kBody=third_party/fonts/barlow/BarlowSemiCondensed-Medium.ttf \
  kTitle=third_party/fonts/barlow/BarlowCondensed-SemiBold.ttf \
  kPrompt=third_party/fonts/promptfont/promptfont.ttf
ICON_CPP := $(GEN)/window_icon_data.cpp
ICON     := packaging/icon_256.png

obj = $(patsubst %.cpp,$(OBJ)/%.o,$(1))

ENGINE_OBJ := $(call obj,$(ENGINE) $(BUILD_INFO) $(FONTS_CPP))
APP_OBJ    := $(call obj,$(APP) $(ICON_CPP))
TEST_OBJ   := $(call obj,$(TEST_SRC))
TOOL_OBJ   := $(call obj,$(TOOL_SRC))
DIFF_OBJ   := $(call obj,$(DIFF_SRC))
DC_OBJ     := $(call obj,$(DC_SRC))
DC_LIB_OBJ := $(call obj,$(DC_GAME_SRC) $(BUILD_INFO) $(FONTS_CPP) $(ICON_CPP))
DC_OBJ     := $(call obj,$(DC_GAME_OWN))

# ---- rules -------------------------------------------------------------------

.PHONY: all run tests check gt3tool diffharness assets dc cdi dcsim clean FORCE
ifeq ($(PLATFORM),dc)
all: $(DC_ELF)
else
all: $(EXE)
endif

# make dc: sources KOS's environment and builds PLATFORM=dc; the ELF is copied beside pc/ (read as
# /pc through dcload).
dc: build/dc/sdlinc/SDL3
	@. /opt/toolchains/dc/kos/environ.sh && $(MAKE) --no-print-directory -j4 PLATFORM=dc
	@/opt/toolchains/dc/sh-elf/bin/sh-elf-strip -o gt3r.elf build/dc/gt3r.elf # (the debug info stays in build/dc)
	@echo "  gt3r.elf"

# make cdi: gt3r.cdi, a selfboot disc (mkdcdisc) with gt3r.elf and only what a race on Midfield started directly opens
# (tools/cdi_midfield.lst), from pc/. The game reads /cd when there is no /pc; its saves go to /ram, lost at power off.
MKDCDISC ?= mkdcdisc
CDI_DIR  := build/cdi
cdi: dc
	@test -f pc/dc/crs/midfield.dcm || { echo "no pc/dc (make assets)" >&2; exit 1; }
	$(call say,DISC,gt3r.cdi)
	$(Q)rm -rf $(CDI_DIR) && mkdir -p $(CDI_DIR)
	$(Q)grep -v '^#' tools/cdi_midfield.lst | while read -r f; do \
	  test -e "pc/$$f" || { echo "missing: pc/$$f" >&2; exit 1; }; (cd pc && cp -rL --parents "$$f" ../$(CDI_DIR)/) || exit 1; done
	$(Q)(head -n1 pc/vol/index.txt; tail -n +2 pc/vol/index.txt | while read -r n f; do \
	  if [ -e "$(CDI_DIR)/vol/$$f" ]; then echo "$$n $$f"; fi; done) > $(CDI_DIR)/vol/index.txt # (only what is on it)
	$(Q)printf '%s\n' '--screen race' 'GT3R_RACE=course=midfield' > $(CDI_DIR)/dc/args.txt
	$(Q)$(MKDCDISC) -e gt3r.elf -D $(CDI_DIR) -o gt3r.cdi -n "GT3 Revisited" -N

build/dc/sdlinc/SDL3: # (SDL3's headers, the host's: the PC build needs them anyway)
	@mkdir -p $(dir $@) && ln -sfn $$($(PKG) --variable=includedir sdl3)/SDL3 $@

$(DC_LIB): $(DC_LIB_OBJ)
	$(call say,AR,$@)
	$(Q)rm -f $@
	$(Q)$(KOS_AR) rcs $@ $^

$(AFX_LIB): FORCE
	$(Q)$(MAKE) --no-print-directory -s -C $(AFX)/sh4 KOS_WRAPPER='kos-cc -fno-lto' # (GCC 17 crashes on stream.c with it)

$(DC_ELF): $(DC_OBJ) $(DC_LIB) $(AFX_LIB)
	$(call say,LINK,$@)
	$(Q)$(CXX) $(OPT) -o $@ $(DC_OBJ) $(DC_LIB) $(AFX_LIB) $(LDLIBS)

# make dcsim: the Dreamcast's program and sources built for this PC, malloc and new on KOS's allocator
# (src/platform/dcsim/dcsim.c) in what the Dreamcast's RAM leaves after gt3r.elf: so make dc first.
SIM     := build/dcsim
SIM_LIB := $(SIM)/libgt3r.a
SIM_END  = $(shell /opt/toolchains/dc/sh-elf/bin/sh-elf-nm gt3r.elf 2>/dev/null | awk '$$3 == "_end" { print $$1 }')
SIM_WRAP := $(foreach f,malloc calloc realloc memalign aligned_alloc posix_memalign free,-Wl,--wrap=$(f))
dcsim: $(SIM)/gt3r
$(SIM_LIB): $(call obj,$(DC_LIB_SRC) $(BUILD_INFO))
	$(call say,AR,$@)
	$(Q)mkdir -p $(dir $@) && rm -f $@ && ar rcs $@ $^
$(SIM)/dcsim.o: src/platform/dcsim/dcsim.c src/platform/dcsim/mallocr.inc gt3r.elf
	$(call say,CC,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CC) $(ARCH) -O2 -g -fno-pie -DDCSIM_HEAP_START=0x$(SIM_END)u -c -o $@ $<
$(SIM)/gt3r: $(call obj,$(filter-out src/platform/dc/dc_render.cpp $(DC_SOUND),$(DC_SRC))) $(SIM)/dcsim.o $(SIM_LIB)
	$(call say,LINK,$@)
	$(Q)$(CXX) $(ARCH) -no-pie -static-libstdc++ -static-libgcc -o $@ $^ $(SIM_WRAP) -lz -lm -pthread

$(EXE): $(APP_OBJ) $(ENGINE_OBJ)
	$(call say,LINK,$@)
	$(Q)$(CXX) $(ARCH) $(OPT) -o $@ $^ $(LDLIBS)

$(TESTS): $(sort $(TEST_OBJ) $(ENGINE_OBJ))
	$(call say,LINK,$@)
	$(Q)$(CXX) $(ARCH) $(OPT) -o $@ $^ $(LDLIBS)

$(TOOL): $(TOOL_OBJ) $(ENGINE_OBJ)
	$(call say,LINK,$@)
	$(Q)$(CXX) $(ARCH) $(OPT) -o $@ $^ $(LDLIBS)

$(DIFF): $(DIFF_OBJ) $(ENGINE_OBJ)
	$(call say,LINK,$@)
	$(Q)$(CXX) $(ARCH) $(OPT) -o $@ $^ $(LDLIBS) -ldl

$(DIFF_OBJ): CPPFLAGS += -Itools/diffharness
$(OBJ)/src/app/app.o: CPPFLAGS += -DGT3R_WINDOW_ICON
DC_ASM := $(addprefix $(OBJ)/src/platform/dc/,dc_car.o dc_run.o)
$(DC_ASM): CXXFLAGS += -fno-lto
$(TEST_OBJ): CPPFLAGS += -DGT3R_SOURCE_DIR='"$(CURDIR)"'

$(OBJ)/%.o: %.cpp | $(VERSION_H)
	$(call say,CXX,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c -o $@ $<

$(VERSION_H):
	$(Q)mkdir -p $(dir $@)
	$(Q)printf '#pragma once\n#define GT3R_VERSION "%s"\n#define GT3R_VERSION_MAJOR %s\n#define GT3R_VERSION_MINOR %s\n#define GT3R_VERSION_PATCH %s\n' \
	  $(VERSION) $(subst ., ,$(VERSION)) > $@

# Checked on every build; rewritten only when the tree's state changed.
$(BUILD_INFO): FORCE
	$(Q)mkdir -p $(dir $@)
	$(Q)$(PYTHON) tools/build_info.py $@ $(CONFIG)

$(FONTS_CPP): tools/embed_files.py $(foreach f,$(FONTS),$(lastword $(subst =, ,$(f))))
	$(call say,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(PYTHON) tools/embed_files.py $@ gt3r::font_data $(FONTS)

$(ICON_CPP): tools/embed_files.py $(ICON)
	$(call say,GEN,$@)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(PYTHON) tools/embed_files.py $@ gt3r::icon_data kWindowIcon=$(ICON)

$(OBJ)/$(GEN)/%.o: $(GEN)/%.cpp | $(VERSION_H)
	$(call say,CXX,$<)
	$(Q)mkdir -p $(dir $@)
	$(Q)$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c -o $@ $<

# (the name may have spaces: found by the shell, not make)
run: $(EXE)
	./$(EXE) "$${DISC:-$$(ls disc/*.iso | head -n1)}"

# pc/vol: GT3.VOL's files, decompressed; pc/root: CORE.GT3 as it is; pc/dc: what
# the Dreamcast draws, converted (pc/dc/crs/<course>.dcm, pc/dc/car/<model>.dcm,
# their textures cached in pc/dc/tex). Left on the disc:
# movies (stream/), until something can use them; the music is in pc/dc/snd,
# converted with the sound banks (formats/dc/dc_sound.h).
# DC_COURSES=<label>... converts only those courses; every one by default.
ASSET_DIRS := advertise cameras cars courses database demo font gadget gameconf \
  logger menu music race replay sound text tire wheel
assets: $(TOOL)
	@disc="$${DISC:-$$(ls disc/*.iso | head -n1)}"; set -e; mkdir -p pc/user; \
	for d in $(ASSET_DIRS); do printf '  %-6s %s\n' VOL "$$d/"; ./$(TOOL) extract "$$disc" "$$d/" pc/vol >/dev/null 2>&1 || { echo "failed: $$d/"; exit 1; }; done; \
	./$(TOOL) extract "$$disc" bgm/ads.inf pc/vol >/dev/null 2>&1; \
	./$(TOOL) pc-index "$$disc" pc/vol/index.txt $(addsuffix /,$(ASSET_DIRS)) bgm/ads.inf >/dev/null 2>&1 || { echo "failed: index"; exit 1; }; \
	printf '  %-6s %s\n' ISO CORE.GT3; ./$(TOOL) iso-file "$$disc" CORE.GT3 pc/root/CORE.GT3 >/dev/null 2>&1 || { echo "failed: CORE.GT3"; exit 1; }; \
	for c in $${DC_COURSES:-$$(ls pc/vol/courses/US)}; do printf '  %-6s %s\n' DCM "$$c"; ./$(TOOL) dc-course "$$disc" $$c pc/dc/crs/$$c.dcm 2>&1 | tail -1; ./$(TOOL) dc-see "$$disc" $$c pc/dc/crs/$$c.dcm 2>&1 | tail -1; done; \
	printf '  %-6s %s\n' DC program.bin; ./$(TOOL) dc-program "$$disc" pc/dc/program.bin >/dev/null 2>&1 || { echo "failed: program.bin"; exit 1; }; \
	printf '  %-6s %s\n' CRS courses; ./$(TOOL) dc-crs "$$disc" pc/dc/crs | tail -1; \
	printf '  %-6s %s\n' DCI menus; ./$(TOOL) dc-images "$$disc" pc/dc/img | tail -1; \
	printf '  %-6s %s\n' DCM cars; ./$(TOOL) dc-cars "$$disc" pc/dc/car 2>&1 | tail -1; \
	printf '  %-6s %s\n' SND sound; ./$(TOOL) dc-sound "$$disc" pc/dc/snd 2>&1 | tail -1
	@echo "left on the disc: stream/ (movies)"

tests: $(TESTS)
gt3tool: $(TOOL)
diffharness: $(DIFF)
check: $(TESTS)
	./$(TESTS) -j auto

clean:
	rm -rf $(BUILD)

-include $(shell find $(OBJ) -name '*.d' 2>/dev/null)
