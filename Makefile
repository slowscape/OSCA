# OSCA build. Run from WSL/Linux:
#   make linux     -> build/linux/osca       (ncursesw, ALSA)
#   make windows   -> build/windows/osca.exe (MinGW-w64 cross, PDCurses)
#   make all       -> both
#   make test      -> run tests/run_tests.sh against the Linux build

SRC := src/sim.c src/engine.c src/audio.c src/midi_in.c src/theme.c \
       src/field.c src/gbuffer.c src/sysmisc.c src/term_util.c src/oso.c \
       src/osca_main.c
SP_DIR := thirdparty/soundpipe
SP_SRC := $(SP_DIR)/sp_base.c $(SP_DIR)/moogladder.c $(SP_DIR)/wpkorg35.c \
          $(SP_DIR)/zitarev.c $(SP_DIR)/phaser.c $(SP_DIR)/noise.c \
          $(SP_DIR)/pinknoise.c $(SP_DIR)/brown.c $(SP_DIR)/dcblock.c \
          $(SP_DIR)/peaklim.c
PM := thirdparty/portmidi
PM_COMMON := $(PM)/pm_common/portmidi.c $(PM)/pm_common/pmutil.c
PM_LINUX := $(PM_COMMON) $(PM)/pm_linux/pmlinux.c $(PM)/pm_linux/pmlinuxalsa.c \
            $(PM)/pm_linux/finddefault.c $(PM)/porttime/ptlinux.c
PM_WIN := $(PM_COMMON) $(PM)/pm_win/pmwin.c $(PM)/pm_win/pmwinmm.c \
          $(PM)/porttime/ptwinmm.c
PDC := thirdparty/pdcurses
PDC_SRC := $(wildcard $(PDC)/pdcurses/*.c) $(wildcard $(PDC)/wincon/*.c)

INC := -Isrc -I$(SP_DIR) -Ithirdparty/miniaudio -I$(PM)/pm_common -I$(PM)/porttime
WARN := -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare \
        -Wno-missing-field-initializers
DEFS := -DNDEBUG -DFEAT_PORTMIDI

LINUX_CC ?= gcc
LINUX_CFLAGS := -std=c99 -O2 $(WARN) $(DEFS) -D_XOPEN_SOURCE_EXTENDED=1 \
                -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -DPMALSA \
                $(INC) -I$(PM)/pm_linux
LINUX_LIBS := -lncursesw -lasound -lpthread -lm -ldl

WIN_CC ?= x86_64-w64-mingw32-gcc
# PDC_RGB: ANSI colour numbering (red = 1, cyan = 6), which Orca-c's colour
# code assumes. Without it Windows showed cyan as yellow and vice versa.
# PDC_NCMOUSE (app only; the library exports both mouse APIs): the
# ncurses-style getmouse(MEVENT*) that Orca-c's code uses.
WIN_PDC_DEFS := -DPDC_WIDE -DPDC_FORCE_UTF8 -DPDC_RGB -DOSCA_PDCURSES
WIN_CFLAGS := -std=c99 -O2 $(WARN) $(DEFS) $(WIN_PDC_DEFS) -DPDC_NCMOUSE \
              -D_WIN32_WINNT=0x0601 -DWIN32 $(INC) -I$(PM)/pm_win -I$(PDC)
WIN_LIBS := -static -lwinmm -lole32 -luuid -lm

# Third-party C code isn't ours to lint.
TP_WARN := -w

.PHONY: all linux windows test clean

all: linux windows

linux: build/linux/osca

windows: build/windows/osca.exe

build/linux/osca: $(SRC) $(SP_SRC) $(PM_LINUX) $(wildcard src/*.h)
	@mkdir -p build/linux/obj
	@set -e; objs=""; \
	for f in $(SRC); do o=build/linux/obj/$$(basename $$f .c).o; \
	  $(LINUX_CC) $(LINUX_CFLAGS) -c $$f -o $$o; objs="$$objs $$o"; done; \
	for f in $(SP_SRC) $(PM_LINUX); do o=build/linux/obj/tp_$$(basename $$f .c).o; \
	  $(LINUX_CC) $(LINUX_CFLAGS) $(TP_WARN) -c $$f -o $$o; objs="$$objs $$o"; done; \
	$(LINUX_CC) -o $@ $$objs $(LINUX_LIBS)
	@echo "built $@"

build/windows/libpdcurses.a: $(PDC_SRC) Makefile
	@mkdir -p build/windows/pdc
	@set -e; objs=""; \
	for f in $(PDC_SRC); do o=build/windows/pdc/$$(basename $$f .c).o; \
	  $(WIN_CC) -O2 $(TP_WARN) $(WIN_PDC_DEFS) -I$(PDC) -c $$f -o $$o; objs="$$objs $$o"; done; \
	x86_64-w64-mingw32-ar rcs $@ $$objs

build/windows/osca.exe: $(SRC) $(SP_SRC) $(PM_WIN) $(wildcard src/*.h) build/windows/libpdcurses.a
	@mkdir -p build/windows/obj
	@set -e; objs=""; \
	for f in $(SRC); do o=build/windows/obj/$$(basename $$f .c).o; \
	  $(WIN_CC) $(WIN_CFLAGS) -c $$f -o $$o; objs="$$objs $$o"; done; \
	for f in $(SP_SRC) $(PM_WIN); do o=build/windows/obj/tp_$$(basename $$f .c).o; \
	  $(WIN_CC) $(WIN_CFLAGS) $(TP_WARN) -c $$f -o $$o; objs="$$objs $$o"; done; \
	$(WIN_CC) -o $@ $$objs build/windows/libpdcurses.a $(WIN_LIBS)
	@echo "built $@"

test: linux
	sh tests/run_tests.sh

clean:
	rm -rf build
