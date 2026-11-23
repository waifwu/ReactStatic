# Native macOS build of the recompiled mbr.exe (Phase 2, BROWSER_PORT_PLAN.md).
#
#   make venv          create .venv with the Python dependencies
#   make gen           recompile the exe to C in out/gen/
#   make build         compile out/gen + runtime into out/mbr_native
#   make run           run it in a window (MBR_* variables pass through, see README)
#   make title         unattended run to frame 1300; dumps frames 300 and 1200 and diffs
#                      them against the reference screenshots (REF_SHOTS=...)
#   make compare       compare the HLE call log with a Wine relay trace (REF_TRACE=...)
#   make all           gen + build + run
#
# Everything under out/ is generated from the user's exe and must never be committed.

# Folder holding mbr.exe and its data (the Phase 0 Wine install by default; works from
# the main checkout and from a .claude/worktrees/<name> checkout).
GAME_DIR ?= $(firstword $(wildcard ../port-work/prefix/drive_c/Games/MeltyBloodReACT \
                                   ../../../../port-work/prefix/drive_c/Games/MeltyBloodReACT))
DRIVE_C  ?= $(GAME_DIR)/../..
# Optional Ghidra export used for extra discovery seeds.
GHIDRA   ?= $(firstword $(wildcard ../port-work/analysis/mbr_ft_decomp ../../../../port-work/analysis/mbr_ft_decomp))
REF_TRACE ?=
# Reference screenshots from the Phase 0 Wine run (run7_frame_NNNNNN.png)
REF_SHOTS ?= $(firstword $(wildcard ../port-work/shots ../../../../port-work/shots))

PY      := .venv/bin/python
CC      ?= clang
OUT     := out
BUILD   := $(OUT)/build
GEN_SRC := $(wildcard $(OUT)/gen/*.c)
RT_SRC  := $(wildcard runtime/*.c)
GEN_OBJ := $(patsubst $(OUT)/gen/%.c,$(BUILD)/gen/%.o,$(GEN_SRC))
RT_OBJ  := $(patsubst runtime/%.c,$(BUILD)/rt/%.o,$(RT_SRC))

# -ffp-contract=off: x87 never fuses multiply-add; arm64 clang would by default.
# -fwrapv / -fno-strict-aliasing: guest integer and memory semantics.
SDL_CFLAGS := $(shell sdl2-config --cflags 2>/dev/null)
SDL_LIBS   := $(shell sdl2-config --libs 2>/dev/null)
COMMON  := -std=c11 -g -fwrapv -fno-strict-aliasing -ffp-contract=off -Iruntime -I$(OUT)/gen $(EXTRA_CFLAGS)
GENFLAGS := $(COMMON) -O1 -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable \
            -Wno-parentheses-equality -Wno-tautological-compare -Wno-unused-value
RTFLAGS := $(COMMON) -O2 -Wall -Wextra -Wno-unused-parameter $(SDL_CFLAGS)

.PHONY: all venv gen build run title compare clean

all: gen
	$(MAKE) build
	$(MAKE) run

venv:
	python3 -m venv .venv && .venv/bin/pip install -q -r requirements.txt

gen:
	@test -n "$(GAME_DIR)" || (echo "set GAME_DIR to the folder holding mbr.exe" && false)
	$(PY) -m mbrecomp --exe "$(GAME_DIR)/mbr.exe" --out $(OUT)/gen $(if $(GHIDRA),--ghidra "$(GHIDRA)")

build: $(OUT)/mbr_native

$(OUT)/mbr_native: $(GEN_OBJ) $(RT_OBJ)
	$(CC) -o $@ $^ -lm -lz $(SDL_LIBS) -framework OpenGL

$(BUILD)/gen/%.o: $(OUT)/gen/%.c runtime/rt.h $(OUT)/gen/gen.h
	@mkdir -p $(dir $@)
	$(CC) $(GENFLAGS) -c $< -o $@

$(BUILD)/rt/%.o: runtime/%.c runtime/*.h
	@mkdir -p $(dir $@)
	$(CC) $(RTFLAGS) -c $< -o $@

run: $(OUT)/mbr_native
	MBR_GAME_DIR="$(GAME_DIR)" MBR_DRIVE_C="$(DRIVE_C)" MBR_OVERLAY=$(OUT)/run/overlay MBR_LOG=$(OUT)/run/hle.log \
	    $(OUT)/mbr_native

title: $(OUT)/mbr_native
	rm -rf $(OUT)/run/title
	MBR_GAME_DIR="$(GAME_DIR)" MBR_DRIVE_C="$(DRIVE_C)" MBR_OVERLAY=$(OUT)/run/overlay MBR_LOG=$(OUT)/run/title.log \
	    MBR_HEADLESS=1 MBR_OUT=$(OUT)/run/title MBR_EXIT_AT=1300 MBR_DUMP_AT=60,180,300,600,900,1200 $(OUT)/mbr_native
	@test -n "$(REF_SHOTS)" || (echo "REF_SHOTS not found: skipping the comparison" && false)
	@for f in 000060 000180 000300 000600 000900 001200; do \
	    echo "frame $$f vs $(REF_SHOTS)/run7_frame_$$f.png:"; \
	    $(OUT)/mbr_native --imgdiff "$(REF_SHOTS)/run7_frame_$$f.png" $(OUT)/run/title/frame_$$f.png $(OUT)/run/title/diff_$$f.png | sed 's/^/  /'; \
	done

compare:
	@test -n "$(REF_TRACE)" || (echo "set REF_TRACE to a Wine +relay log of the reference start-up" && false)
	$(PY) tools/compare_trace.py "$(REF_TRACE)" $(OUT)/run/hle.log --out $(OUT)/compare.txt

clean:
	rm -rf $(OUT)/build $(OUT)/mbr_native $(OUT)/run
