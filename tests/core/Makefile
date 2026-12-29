# Host-side unit tests for the px68k emulation core.
# These compile selected core translation units with libc stubs, so they
# run on any platform with a C compiler (no Xcode required).

CC ?= cc
PX68K = ../../X68000 Shared/px68k
# Sanitizers catch renderer buffer overruns (e.g. 1024-dot line rendering
# into Text_TrFlag/ScrBuf). Override with SAN= on toolchains without them.
SAN ?= -fsanitize=address,undefined
CFLAGS += -Wall -g $(SAN) \
	-I "$(PX68K)/x68k" -I "$(PX68K)/x11" \
	-I "$(PX68K)/win32api" -I "$(PX68K)/m68000"

# Test binaries are phony so edits to the (space-containing) core source
# paths always trigger a rebuild; the builds are cheap.
.PHONY: all run clean test_disk_d88 test_crtc_timing test_mfp_hsync test_scrbuf test_fast_clear test_fast_clear_xdf test_gvram_sp test_fdd_mount test_fdc_readid test_hdd_save test_sasi_multi test_scsi_targets test_sasi_opt1_boot test_sram_scsi test_sram_memsize test_dc_block test_adpcm test_sysport test_scc_rs232c test_c68k_buserr test_c68k_illegal test_c68k_fetch test_sprite_decode test_c68k_ops test_fuk test_windrv_fs test_windrv test_keyboard_scancode test_keyboard_reset_hold test_c68k_singlestep singlestep

all: run

test_disk_d88:
	$(CC) $(CFLAGS) -o $@ test_disk_d88.c stubs.c "$(PX68K)/x68k/disk_d88.c"

test_crtc_timing:
	$(CC) $(CFLAGS) -o $@ test_crtc_timing.c \
		"$(PX68K)/x68k/crtc_timing.c" "$(PX68K)/x68k/crtc.c" \
		"$(PX68K)/x68k/sysport.c" -lm

test_mfp_hsync:
	$(CC) $(CFLAGS) -o $@ test_mfp_hsync.c "$(PX68K)/x68k/mfp.c" "$(PX68K)/x11/keyboard.c"

test_gvram_sp:
	$(CC) $(CFLAGS) -o $@ test_gvram_sp.c "$(PX68K)/x68k/gvram.c"

FAST_CLEAR_SRC = fast_clear_fixture.c \
		"$(PX68K)/x11/scrbuf.c" "$(PX68K)/x11/windraw.c" \
		"$(PX68K)/x68k/crtc_timing.c" "$(PX68K)/x68k/crtc.c" \
		"$(PX68K)/x68k/gvram.c" "$(PX68K)/x68k/tvram.c" \
		"$(PX68K)/x68k/palette.c"

test_fast_clear:
	$(CC) $(CFLAGS) -o $@ test_fast_clear.c $(FAST_CLEAR_SRC) -lm

# Optional. Takes a prebuilt image so normal test runs need no cross tools.
test_fast_clear_xdf:
	$(CC) $(CFLAGS) -DHAVE_MUSASHI -O1 -o $@ test_fast_clear_xdf.c stubs.c \
		"$(PX68K)/x68k/disk_xdf.c" $(FAST_CLEAR_SRC) $(MUSASHI_SRC) -lm

test_scrbuf:
	$(CC) $(CFLAGS) -o $@ test_scrbuf.c \
		"$(PX68K)/x11/scrbuf.c" "$(PX68K)/x11/windraw.c" \
		"$(PX68K)/x68k/crtc_timing.c" "$(PX68K)/x68k/crtc.c" -lm

test_fdd_mount:
	$(CC) $(CFLAGS) -o $@ test_fdd_mount.c "$(PX68K)/x68k/fdd.c"

test_fdc_readid:
	$(CC) $(CFLAGS) -o $@ test_fdc_readid.c "$(PX68K)/x68k/fdc.c"

test_hdd_save:
	$(CC) $(CFLAGS) -pthread -o $@ test_hdd_save.c "$(PX68K)/x68k/sasi.c"

test_sasi_multi:
	$(CC) $(CFLAGS) -pthread -o $@ test_sasi_multi.c "$(PX68K)/x68k/sasi.c"

# scsi.c includes IOKit on macOS. Its ULONG clashes with win32api's unless the
# framework headers come in as modules, as they do in the Xcode build.
ifeq ($(shell uname -s),Darwin)
SCSI_HOST_FLAGS = -fmodules -framework IOKit -framework CoreFoundation
endif
test_scsi_targets:
	$(CC) $(CFLAGS) -DHAVE_C68K $(SCSI_HOST_FLAGS) -pthread -o $@ test_scsi_targets.c \
		"$(PX68K)/x68k/scsi.c" "$(PX68K)/x68k/sasi.c"

test_sasi_opt1_boot:
	$(CC) $(CFLAGS) -o $@ test_sasi_opt1_boot.c "$(PX68K)/x68k/sasi.c" "$(PX68K)/x68k/fdc.c"

test_sram_scsi:
	$(CC) $(CFLAGS) -o $@ test_sram_scsi.c "$(PX68K)/x68k/sram.c"

test_sram_memsize:
	$(CC) $(CFLAGS) -o $@ test_sram_memsize.c "$(PX68K)/x68k/sram.c"

test_dc_block:
	$(CC) $(CFLAGS) -o $@ test_dc_block.c -lm

test_adpcm:
	$(CC) $(CFLAGS) -o $@ test_adpcm.c "$(PX68K)/x68k/adpcm.c" -lm

test_sysport:
	$(CC) $(CFLAGS) -o $@ test_sysport.c "$(PX68K)/x68k/sysport.c"

# _GNU_SOURCE: scc.c's host serial backends use pty and usleep declarations
# that glibc only exposes with it.
test_scc_rs232c:
	$(CC) $(CFLAGS) -D_GNU_SOURCE -o $@ test_scc_rs232c.c "$(PX68K)/x68k/scc.c" -lpthread

test_fuk:
	$(CC) $(CFLAGS) -o $@ test_fuk.c "$(PX68K)/x68k/fuk.c"

# iconv is part of glibc, but a library of its own on macOS.
ifeq ($(shell uname -s),Darwin)
ICONV_LIBS = -liconv
endif
test_windrv_fs:
	$(CC) $(CFLAGS) -o $@ test_windrv_fs.c "$(PX68K)/x68k/windrv_fs.c" $(ICONV_LIBS)

# The Windrv device behind the real memory map, driven by 68000 code that uses
# the ports the way WindrvXM.SYS does.
WINDRV_SRC = test_windrv.c "$(PX68K)/x68k/windrv.c" "$(PX68K)/x68k/windrv_fs.c" \
		"$(PX68K)/x68k/mem_wrap.c" "$(PX68K)/x68k/crtc_timing.c"
test_windrv:
	$(CC) $(CFLAGS) -w -DC68K_NO_JUMP_TABLE -DHAVE_C68K -I "$(PX68K)/fmgen" -o $@ $(WINDRV_SRC) \
		"$(PX68K)/m68000/c68k/c68k.c" "$(PX68K)/m68000/c68k/c68kexec.c" $(ICONV_LIBS)

test_keyboard_scancode:
	$(CC) $(CFLAGS) -o $@ test_keyboard_scancode.c "$(PX68K)/x11/keyboard.c"

test_keyboard_reset_hold:
	$(CC) $(CFLAGS) -o $@ test_keyboard_reset_hold.c "$(PX68K)/x68k/mfp.c" "$(PX68K)/x11/keyboard.c"

# The 68000 core, built the way the app builds it.
test_c68k_buserr:
	$(CC) $(CFLAGS) -w -DC68K_NO_JUMP_TABLE -DHAVE_C68K -o $@ test_c68k_buserr.c \
		"$(PX68K)/m68000/c68k/c68k.c" "$(PX68K)/m68000/c68k/c68kexec.c"

test_c68k_illegal:
	$(CC) $(CFLAGS) -w -DC68K_NO_JUMP_TABLE -DHAVE_C68K -o $@ test_c68k_illegal.c \
		"$(PX68K)/m68000/c68k/c68k.c" "$(PX68K)/m68000/c68k/c68kexec.c"

test_c68k_fetch:
	$(CC) $(CFLAGS) -w -DC68K_NO_JUMP_TABLE -DHAVE_C68K -o $@ test_c68k_fetch.c \
		"$(PX68K)/m68000/c68k/c68k.c" "$(PX68K)/m68000/c68k/c68kexec.c"

# The real memory map (mem_wrap.c) and DMAC (dmac.c) on the 68000 core, every
# other device but the sprite controller stubbed.
test_sprite_decode:
	$(CC) $(CFLAGS) -w -DC68K_NO_JUMP_TABLE -DHAVE_C68K -I "$(PX68K)/fmgen" -o $@ test_sprite_decode.c \
		"$(PX68K)/x68k/mem_wrap.c" "$(PX68K)/x68k/dmac.c" "$(PX68K)/x68k/crtc_timing.c" \
		"$(PX68K)/m68000/c68k/c68k.c" "$(PX68K)/m68000/c68k/c68kexec.c"

test_c68k_ops:
	$(CC) $(CFLAGS) -w -DC68K_NO_JUMP_TABLE -DHAVE_C68K -o $@ test_c68k_ops.c \
		"$(PX68K)/m68000/c68k/c68k.c" "$(PX68K)/m68000/c68k/c68kexec.c"

# SingleStepTests/680x0 vectors against the 68000 core. Not part of `run`:
# the vectors (~200MB) live outside the repo. Point SST at a checkout's
# 68000/v1 directory:  make singlestep SST=/path/to/680x0/68000/v1
SST ?= 680x0/68000/v1
test_c68k_singlestep:
	$(CC) -O2 -Wall -w -DC68K_NO_JUMP_TABLE -DHAVE_C68K \
		-I "$(PX68K)/m68000" -o $@ test_c68k_singlestep.c \
		"$(PX68K)/m68000/c68k/c68k.c" "$(PX68K)/m68000/c68k/c68kexec.c" -lz

singlestep: test_c68k_singlestep
	./test_c68k_singlestep "$(SST)"/*.json.gz

run: test_disk_d88 test_crtc_timing test_mfp_hsync test_scrbuf test_fast_clear test_gvram_sp test_fdd_mount test_fdc_readid test_hdd_save test_sasi_multi test_scsi_targets test_sasi_opt1_boot test_sram_scsi test_sram_memsize test_dc_block test_adpcm test_sysport test_scc_rs232c test_c68k_buserr test_c68k_illegal test_c68k_fetch test_sprite_decode test_c68k_ops test_fuk test_windrv_fs test_windrv test_keyboard_scancode test_keyboard_reset_hold
	./test_disk_d88
	./test_crtc_timing
	./test_mfp_hsync
	./test_scrbuf
	./test_fast_clear
	./test_gvram_sp
	./test_fdd_mount
	./test_fdc_readid
	./test_hdd_save
	./test_sasi_multi
	./test_scsi_targets
	./test_sasi_opt1_boot
	./test_sram_scsi
	./test_sram_memsize
	./test_dc_block
	./test_adpcm
	./test_sysport
	./test_scc_rs232c
	./test_c68k_buserr
	./test_c68k_illegal
	./test_c68k_fetch
	./test_sprite_decode
	./test_c68k_ops
	./test_fuk
	./test_windrv_fs
	./test_windrv
	./test_keyboard_scancode
	./test_keyboard_reset_hold

clean:
	rm -f test_disk_d88 test_crtc_timing test_mfp_hsync test_scrbuf test_fast_clear test_fast_clear_xdf test_gvram_sp test_fdd_mount test_fdc_readid test_hdd_save test_sasi_multi test_scsi_targets test_sasi_opt1_boot test_sram_scsi test_sram_memsize test_dc_block test_adpcm test_sysport test_scc_rs232c test_c68k_buserr test_c68k_illegal test_c68k_fetch test_sprite_decode test_c68k_ops test_fuk test_windrv_fs test_windrv test_keyboard_scancode test_keyboard_reset_hold test_c68k_singlestep $(MUSASHI_TESTS) test_musashi_singlestep _test_image.d88

# The core the macOS app runs, on the same fixtures as C68K. CI runs `musashi`.
MUSASHI = $(PX68K)/m68000/musashi
MUSASHI_SRC = "$(PX68K)/m68000/musashi_adapter.c" "$(MUSASHI)/m68kcpu.c" \
    "$(MUSASHI)/m68kops.c" "$(MUSASHI)/softfloat/softfloat.c"
MUSASHI_TESTS = test_musashi_ops test_musashi_illegal test_musashi_buserr test_musashi_sprite test_musashi_windrv
.PHONY: musashi musashi-singlestep $(MUSASHI_TESTS) test_musashi_singlestep
test_musashi_ops test_musashi_illegal test_musashi_buserr test_musashi_singlestep: test_musashi_%: test_c68k_%.c
	$(CC) $(CFLAGS) -DHAVE_MUSASHI -O2 -o $@ $< $(MUSASHI_SRC) -lm $(MUSASHI_LIBS)

# Only the vector runner reads .json.gz files.
test_musashi_singlestep: MUSASHI_LIBS = -lz

test_musashi_sprite:
	$(CC) $(CFLAGS) -DHAVE_MUSASHI -I "$(PX68K)/fmgen" -o $@ test_sprite_decode.c \
		"$(PX68K)/x68k/mem_wrap.c" "$(PX68K)/x68k/dmac.c" "$(PX68K)/x68k/crtc_timing.c" \
		$(MUSASHI_SRC) -lm

test_musashi_windrv:
	$(CC) $(CFLAGS) -w -DHAVE_MUSASHI -I "$(PX68K)/fmgen" -o $@ $(WINDRV_SRC) \
		$(MUSASHI_SRC) -lm $(ICONV_LIBS)

musashi: $(MUSASHI_TESTS)
	@set -e; for test in $^; do ./$$test; done

musashi-singlestep: test_musashi_singlestep
	./test_musashi_singlestep "$(SST)"/*.json.gz
