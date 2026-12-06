# Native macOS build of the recompiled mbr.exe (Phase 2, BROWSER_PORT_PLAN.md), and the
# WebAssembly build of the same C for the browser (Phase 5).
#
#   make venv          create .venv with the Python dependencies
#   make gen           recompile the exe to C in out/gen/
#   make build         compile out/gen + runtime into out/mbr_native
#   make run           run it in a window (MBR_* variables pass through, see README)
#   make title         unattended run to frame 1300; dumps frames 300 and 1200 and diffs
#                      them against the reference screenshots (REF_SHOTS=...)
#   make compare       compare the HLE call log with a Wine relay trace (REF_TRACE=...)
#   make all           gen + build + run
#   make wasm          compile out/gen + runtime with Emscripten into out/web/ (the page
#                      web/play.html loads it); WASM_MODE=jspi (default) or asyncify
#   make wasm-all      both modes
#   make wasm-node     the same wasm for Node with host file access (smoke test, no graphics)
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
WEB_ONLY_SRC    := runtime/host_web.c runtime/hle_file_web.c
NATIVE_ONLY_SRC := runtime/host_sdl.c
RT_SRC  := $(filter-out $(WEB_ONLY_SRC),$(wildcard runtime/*.c))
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

.PHONY: all venv gen build run title compare clean wasm wasm-all wasm-node wasm-clean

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

# ------------------------------------------------------------------ WebAssembly
# Guest address = linear-memory offset (runtime/rt.h), so Emscripten's own static data,
# C stack and malloc heap are linked above the guest space: GLOBAL_BASE = GUEST_TOP
# (runtime/layout.h), and the memory is that plus WASM_HOST_MB for the host side. The
# size is fixed: nothing needs it to grow, and growing would replace the typed-array
# views the file and GL glue hold.
#   WASM_MODE   jspi      stack switching by the engine (WebAssembly.Suspending/promising);
#                         the wasm is plain, the page does the wrapping
#               asyncify  stack switching by code transformation (Binaryen), for browsers
#                         without JSPI
#   WASM_FILES  vfs       web/lib/vfs.js (browser)
#               posix     host folders through Node (wasm-node)
#   WASM_GENOPT optimisation of the generated code (-O1, as native); WASM_OPT of the link
EMCC        ?= emcc
WASM_MODE   ?= jspi
WASM_FILES  ?= vfs
WASM_OPT    ?= -O2
WASM_GENOPT ?= -O1
WASM_HOST_MB ?= 64
# GUEST_TOP of runtime/layout.h (= GUEST_HEAP_HI), read from there so the two cannot drift
# apart, in decimal: Emscripten 7 rejects hex sizes
GUEST_TOP_DEC := $(shell printf '%d' $$(sed -n 's/^.define GUEST_HEAP_HI  *\(0x[0-9A-Fa-f]*\)u.*/\1/p' runtime/layout.h))
# (printf '%d' of an empty match prints 0, so 0 is the "not found" value as well)
ifeq ($(filter-out 0,$(GUEST_TOP_DEC)),)
$(error GUEST_HEAP_HI not found in runtime/layout.h: expected "#define GUEST_HEAP_HI 0x...u")
endif
WASM_MEMORY := $(shell echo $$(( $(GUEST_TOP_DEC) + $(WASM_HOST_MB) * 1048576 )))
WASM_OUT    := $(OUT)/web
WASM_NAME   := mbr-$(WASM_MODE)$(if $(filter posix,$(WASM_FILES)),-node)$(WASM_SUFFIX)
WBUILD      := $(OUT)/build-wasm
WRT         := $(WBUILD)/rt-$(WASM_MODE)-$(WASM_FILES)$(WASM_SUFFIX)
WGEN        := $(WBUILD)/gen$(WASM_SUFFIX)

WASM_DEFS   := -D_GNU_SOURCE -DMBR_NO_ZLIB $(if $(filter asyncify,$(WASM_MODE)),-DMBR_ASYNCIFY)
WASM_COMMON := -std=gnu11 -fwrapv -fno-strict-aliasing -ffp-contract=off -Iruntime -I$(OUT)/gen $(WASM_DEFS) $(EXTRA_CFLAGS)
WASM_GENFLAGS := $(WASM_COMMON) $(WASM_GENOPT) -Wno-unused-label -Wno-unused-variable -Wno-unused-but-set-variable \
                 -Wno-parentheses-equality -Wno-tautological-compare -Wno-unused-value
WASM_RTFLAGS  := $(WASM_COMMON) -O2 -Wall -Wextra -Wno-unused-parameter
WASM_RT_SRC := $(filter-out $(NATIVE_ONLY_SRC) $(if $(filter posix,$(WASM_FILES)),runtime/hle_file_web.c,runtime/hle_file_posix.c),$(wildcard runtime/*.c))
WASM_GEN_OBJ := $(patsubst $(OUT)/gen/%.c,$(WGEN)/%.o,$(GEN_SRC))
WASM_RT_OBJ  := $(patsubst runtime/%.c,$(WRT)/%.o,$(WASM_RT_SRC)) $(WRT)/wasm_stack.o

WASM_LINK := $(WASM_OPT) -sGLOBAL_BASE=$(GUEST_TOP_DEC) -sINITIAL_MEMORY=$(WASM_MEMORY) -sALLOW_MEMORY_GROWTH=0 \
    -sSTACK_SIZE=2097152 -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createMbr -sINVOKE_RUN=0 -sEXIT_RUNTIME=1 \
    -sFORCE_FILESYSTEM=1 -sEXPORTED_RUNTIME_METHODS=FS,ENV -sEXPORTED_FUNCTIONS=_main,_mbr_main,_fflush \
    -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 $(WASM_LDEXTRA)
ifeq ($(WASM_MODE),asyncify)
WASM_LINK += -sASYNCIFY=1 -sASYNCIFY_STACK_SIZE=1048576
endif
# jspi: nothing at link time. The suspending imports and promising exports are wrapped
# by the page when it instantiates the module (web/lib/jspi.js, runtime/host_async.h).
ifeq ($(WASM_FILES),posix)
WASM_LINK += -sENVIRONMENT=node -sNODERAWFS=1
else
WASM_LINK += -sENVIRONMENT=web
endif

wasm: $(WASM_OUT)/$(WASM_NAME).mjs

wasm-all:
	$(MAKE) wasm WASM_MODE=jspi
	$(MAKE) wasm WASM_MODE=asyncify

wasm-node:
	$(MAKE) wasm WASM_FILES=posix

$(WASM_OUT)/$(WASM_NAME).mjs: $(WASM_GEN_OBJ) $(WASM_RT_OBJ)
	@mkdir -p $(dir $@)
	$(EMCC) -o $@ $^ $(WASM_LINK)
	@ls -l $(WASM_OUT)/$(WASM_NAME).mjs $(WASM_OUT)/$(WASM_NAME).wasm | awk '{ print "  " $$5 " bytes  " $$9 }'

$(WGEN)/%.o: $(OUT)/gen/%.c runtime/rt.h $(OUT)/gen/gen.h
	@mkdir -p $(dir $@)
	$(EMCC) $(WASM_GENFLAGS) -c $< -o $@

$(WRT)/%.o: runtime/%.c runtime/*.h
	@mkdir -p $(dir $@)
	$(EMCC) $(WASM_RTFLAGS) -c $< -o $@

$(WRT)/%.o: runtime/%.S
	@mkdir -p $(dir $@)
	$(EMCC) -c $< -o $@

wasm-clean:
	rm -rf $(OUT)/build-wasm $(OUT)/web

clean:
	rm -rf $(OUT)/build $(OUT)/mbr_native $(OUT)/run
