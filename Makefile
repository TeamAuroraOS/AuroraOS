TARGET     := Aurora
FIRM       := output/$(TARGET).firm

PREFIX     := arm-none-eabi-
CC         := $(PREFIX)gcc
AS         := $(PREFIX)gcc
LD         := $(PREFIX)gcc
OBJCOPY    := $(PREFIX)objcopy
PYTHON     ?= python3
# devkitPro's msys python is usually first on PATH and lacks firmtool, so use
# the first Python that can import it. Override with FIRMTOOL=... if needed.
FIRMTOOL_PY = $(firstword $(foreach p,python py python3 C:/Python314/python.exe,$(if $(shell $(p) -c "import firmtool" >/dev/null 2>&1 && echo y),$(p))))
FIRMTOOL   ?= $(or $(FIRMTOOL_PY),python) -m firmtool

SRC_DIR    := src
INC_DIR    := include
BUILD_DIR  := build
OUTPUT_DIR := output

C_SOURCES  := $(wildcard $(SRC_DIR)/*.c)
S_SOURCES  := $(wildcard $(SRC_DIR)/*.s)

ARM11_C_SRC := $(SRC_DIR)/screen11.c
ARM9_C_SRC := $(filter-out $(ARM11_C_SRC),$(C_SOURCES))
ARM9_S_SRC := $(SRC_DIR)/start.s $(SRC_DIR)/arm9_jump.s
ARM11_S_SRC := $(SRC_DIR)/arm11_start.s $(SRC_DIR)/arm11_jump.s

ARM9_C_OBJ := $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/arm9_%.o,$(ARM9_C_SRC))
ARM9_S_OBJ := $(patsubst $(SRC_DIR)/%.s,$(BUILD_DIR)/arm9_%.o,$(ARM9_S_SRC))
ARM11_S_OBJ := $(patsubst $(SRC_DIR)/%.s,$(BUILD_DIR)/arm11_%.o,$(ARM11_S_SRC))
ARM11_C_OBJ := $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/arm11_%.o,$(ARM11_C_SRC))

ARM9_OBJS  := $(ARM9_S_OBJ) $(ARM9_C_OBJ)
ARM11_OBJS := $(ARM11_S_OBJ) $(ARM11_C_OBJ)

ARM9_ELF   := $(BUILD_DIR)/arm9.elf
ARM9_BIN   := $(BUILD_DIR)/arm9.bin
ARM11_ELF  := $(BUILD_DIR)/arm11.elf
ARM11_BIN  := $(BUILD_DIR)/arm11.bin

ARM9_LD    := arm9.ld
ARM11_LD   := arm11.ld

ARM9_ARCH  := -mcpu=arm946e-s -march=armv5te -marm
ARM9_CFLAGS := $(ARM9_ARCH) \
               -mthumb-interwork \
               -ffreestanding \
               -fno-builtin \
               -nostdlib \
               -nostartfiles \
               -Wall -Wextra \
               -g -O2 \
               -I$(INC_DIR)

ARM9_ASFLAGS := $(ARM9_ARCH) -mthumb-interwork
ARM9_LDFLAGS := -T $(ARM9_LD) -nostdlib -nostartfiles -Wl,--build-id=none -Wl,--gc-sections

ARM11_ARCH := -mcpu=mpcore -march=armv6k -marm
ARM11_ASFLAGS := $(ARM11_ARCH) -mthumb-interwork
# The ARM11 runs with SCTLR.U clear (legacy alignment), where an unaligned
# halfword or word access silently goes to the aligned address, so GCC must
# not merge byte stores into unaligned ones.
ARM11_CFLAGS := $(ARM11_ARCH) \
                -mno-unaligned-access \
                -mthumb-interwork \
                -ffreestanding \
                -fno-builtin \
                -nostdlib \
                -nostartfiles \
                -Wall -Wextra \
                -g -O2 \
                -I$(INC_DIR)
ARM11_LDFLAGS := -T $(ARM11_LD) -nostdlib -nostartfiles -Wl,--build-id=none

ARM9_LOAD_ADDR  := 0x08006800
ARM9_ENTRY      := 0x08006800
ARM11_LOAD_ADDR := 0x1FF80000
ARM11_ENTRY     := 0x1FF80000

.PHONY: all clean rebuild dirs os greentest assets roots updater

all: dirs $(FIRM)
	@echo ""
	@echo "========================================"
	@echo "  Aurora OS build complete!"
	@echo "  Output: $(FIRM)"
	@echo "========================================"
	@echo ""

dirs:
	@mkdir -p $(BUILD_DIR)
	@mkdir -p $(OUTPUT_DIR)
	@mkdir -p Files

# -i sets the header's screen-init flag: Luma3DS (hotkey payloads), boot9strap
# and fastboot3DS then hand over with the screens on instead of off.
$(FIRM): $(ARM9_BIN) $(ARM11_BIN)
	@echo [FIRM] Building $@
	$(FIRMTOOL) build $@ \
		-n $(ARM9_ENTRY) -e $(ARM11_ENTRY) \
		-D $(ARM9_BIN) $(ARM11_BIN) \
		-A $(ARM9_LOAD_ADDR) $(ARM11_LOAD_ADDR) \
		-C NDMA XDMA -i

$(ARM9_ELF): $(ARM9_OBJS) $(ARM9_LD)
	@echo [LD9 ] Linking $@
	$(LD) $(ARM9_LDFLAGS) $(ARM9_OBJS) -o $@ -lgcc

$(ARM9_BIN): $(ARM9_ELF)
	@echo [BIN9] Creating $@
	$(OBJCOPY) -O binary $< $@

$(ARM11_ELF): $(ARM11_OBJS) $(ARM11_LD)
	@echo [LD11] Linking $@
	$(LD) $(ARM11_LDFLAGS) $(ARM11_OBJS) -o $@ -lgcc

$(ARM11_BIN): $(ARM11_ELF)
	@echo [BIN11] Creating $@
	$(OBJCOPY) -O binary $< $@

$(BUILD_DIR)/arm9_%.o: $(SRC_DIR)/%.c $(wildcard $(INC_DIR)/*.h)
	@echo [CC9 ] Compiling $<
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/arm9_%.o: $(SRC_DIR)/%.s
	@echo [AS9 ] Assembling $<
	$(AS) $(ARM9_ASFLAGS) -c $< -o $@

$(BUILD_DIR)/arm11_%.o: $(SRC_DIR)/%.s
	@echo [AS11] Assembling $<
	$(AS) $(ARM11_ASFLAGS) -c $< -o $@

$(BUILD_DIR)/arm11_%.o: $(SRC_DIR)/%.c $(wildcard $(INC_DIR)/*.h)
	@echo [CC11] Compiling $<
	$(CC) $(ARM11_CFLAGS) -c $< -o $@

# Rebuilds Aurora/assets.pak from icons/ and assets/fonts/.
assets:
	$(PYTHON) tools/mkassets.py -v

# Rebuilds the roots HTTPS trusts (src/os/TlsRoots.c) from assets/certs.
roots:
	$(PYTHON) tools/mkroots.py assets/certs/roots.pem $(SRC_DIR)/os/TlsRoots.c

# The system updater (updater/, docs/update.md), attached to every release as
# Update.bin. A C SDK app, with the AUR1 magic so the OS makes it no data
# folder. aurcc needs a Windows Python, as firmtool does.
updater: dirs
	$(or $(FIRMTOOL_PY),$(PYTHON)) sdk/aurcc.py build updater/main.c --icon updater/Update.icon \
	  -o $(OUTPUT_DIR)/Update.bin \
	  --magic AUR1 -I $(INC_DIR) -I lib/bearssl/inc


clean:
	@echo [CLEAN] Removing build artifacts...
	@rm -rf $(BUILD_DIR)
	@rm -rf $(OUTPUT_DIR)
	@echo [CLEAN] Done.

rebuild: clean all

OS_DIR  := src/os
OS_LD   := $(OS_DIR)/os.ld

# BearSSL (lib/bearssl, MIT), the TLS behind HTTPS: the files Tls.c's client
# uses, each function in a section of its own so --gc-sections keeps only
# what is called.
BEARSSL_DIR    := lib/bearssl
BEARSSL_SRC    := $(wildcard $(BEARSSL_DIR)/src/*/*.c)
BEARSSL_OBJS   := $(patsubst $(BEARSSL_DIR)/src/%.c,$(BUILD_DIR)/bearssl/%.o,$(BEARSSL_SRC))
BEARSSL_HDRS   := $(wildcard $(BEARSSL_DIR)/inc/*.h) $(BEARSSL_DIR)/src/inner.h \
                  $(BEARSSL_DIR)/src/config.h
BEARSSL_CFLAGS := $(ARM9_ARCH) -mthumb-interwork -ffreestanding -fno-builtin \
                  -nostdlib -Wall -Wextra -g -O2 -ffunction-sections \
                  -fdata-sections -I$(BEARSSL_DIR)/inc -I$(BEARSSL_DIR)/src

OS_OBJS := $(BUILD_DIR)/os_start.o $(BUILD_DIR)/os_main.o \
           $(BUILD_DIR)/os_setup.o $(BUILD_DIR)/os_audio9.o \
           $(BUILD_DIR)/os_crash.o $(BUILD_DIR)/os_crashasm.o \
           $(BUILD_DIR)/os_screen.o $(BUILD_DIR)/os_i2c.o \
           $(BUILD_DIR)/os_string.o $(BUILD_DIR)/os_container.o \
           $(BUILD_DIR)/os_sdmmc.o $(BUILD_DIR)/os_diskio.o \
           $(BUILD_DIR)/os_ff.o $(BUILD_DIR)/os_ffunicode.o \
           $(BUILD_DIR)/os_launch.o $(BUILD_DIR)/os_gpu9.o \
           $(BUILD_DIR)/os_power.o \
           $(BUILD_DIR)/os_wifi9.o \
           $(BUILD_DIR)/os_wifijoin.o \
           $(BUILD_DIR)/os_crypto.o \
           $(BUILD_DIR)/os_touch9.o \
           $(BUILD_DIR)/os_timer9.o $(BUILD_DIR)/os_assets.o \
           $(BUILD_DIR)/os_ui.o $(BUILD_DIR)/os_files.o \
           $(BUILD_DIR)/os_image.o $(BUILD_DIR)/os_jpeg.o \
           $(BUILD_DIR)/os_wav.o $(BUILD_DIR)/os_wavload.o \
           $(BUILD_DIR)/os_model.o \
           $(BUILD_DIR)/os_rendertest.o \
           $(BUILD_DIR)/os_soft3d.o $(BUILD_DIR)/os_model3d.o \
           $(BUILD_DIR)/os_p3d9.o $(BUILD_DIR)/os_stereo9.o \
           $(BUILD_DIR)/os_stereo2d.o $(BUILD_DIR)/os_ui3d.o \
           $(BUILD_DIR)/os_json.o $(BUILD_DIR)/os_glb.o \
           $(BUILD_DIR)/os_homemenu.o $(BUILD_DIR)/os_homelayout.o \
           $(BUILD_DIR)/os_theme.o $(BUILD_DIR)/os_amenu.o \
           $(BUILD_DIR)/os_camera.o \
           $(BUILD_DIR)/os_banner.o \
           $(BUILD_DIR)/os_statusbar.o $(BUILD_DIR)/os_fileview.o \
           $(BUILD_DIR)/os_fileops.o $(BUILD_DIR)/os_screenshot.o \
           $(BUILD_DIR)/os_touchcal.o $(BUILD_DIR)/os_terminal.o \
           $(BUILD_DIR)/os_termcmds.o $(BUILD_DIR)/os_anim.o \
           $(BUILD_DIR)/os_store.o \
           $(BUILD_DIR)/os_aes.o $(BUILD_DIR)/os_nand.o \
           $(BUILD_DIR)/os_fwdump.o \
           $(BUILD_DIR)/os_account.o $(BUILD_DIR)/os_qr.o \
           $(BUILD_DIR)/os_http.o $(BUILD_DIR)/os_uisound.o \
           $(BUILD_DIR)/os_update.o \
           $(BUILD_DIR)/os_wifitcp.o $(BUILD_DIR)/os_wifiudp.o \
           $(BUILD_DIR)/os_tls.o \
           $(BUILD_DIR)/os_tlsroots.o $(BUILD_DIR)/os_appnet.o \
           $(BEARSSL_OBJS)

CORE11_OBJS := $(BUILD_DIR)/audio11_start.o $(BUILD_DIR)/Core11.o                $(BUILD_DIR)/SystemMenu11.o $(BUILD_DIR)/Audio11.o $(BUILD_DIR)/Codec11.o                $(BUILD_DIR)/Touch11.o $(BUILD_DIR)/WiFi11.o $(BUILD_DIR)/Net11.o $(BUILD_DIR)/Wpa11.o $(BUILD_DIR)/Crypto.o                $(BUILD_DIR)/Gpu11.o $(BUILD_DIR)/Mmu11.o $(BUILD_DIR)/Smp11.o $(BUILD_DIR)/Video11.o $(BUILD_DIR)/Clock11.o $(BUILD_DIR)/Stereo11.o $(BUILD_DIR)/P3d11.o $(BUILD_DIR)/Run11.o $(BUILD_DIR)/Cam11.o $(BUILD_DIR)/FaceTrack.o                $(BUILD_DIR)/os_i2c11.o $(BUILD_DIR)/os_power11.o
AUDIO11_BIN  := $(BUILD_DIR)/audio11.bin
AUDIO11_BLOB := $(BUILD_DIR)/audio11_blob.h

$(BUILD_DIR)/os_start.o: $(OS_DIR)/os_start.s | dirs
	@echo [AS9 ] Assembling $<
	$(AS) $(ARM9_ASFLAGS) -c $< -o $@

$(BUILD_DIR)/os_main.o: $(OS_DIR)/os_main.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $<
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_setup.o: $(OS_DIR)/os_setup.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $<
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_crash.o: $(OS_DIR)/crash.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $<
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_crashasm.o: $(OS_DIR)/crash.s | dirs
	@echo [AS9 ] Assembling $<
	$(AS) $(ARM9_ASFLAGS) -c $< -o $@

$(BUILD_DIR)/audio11_start.o: $(OS_DIR)/audio11_start.s | dirs
	@echo [AS11] Assembling $<
	$(AS) $(ARM11_ASFLAGS) -c $< -o $@

$(BUILD_DIR)/os_i2c11.o: $(SRC_DIR)/i2c.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC11] Compiling $<
	$(CC) $(ARM11_CFLAGS) -I$(INC_DIR) -c $< -o $@

$(BUILD_DIR)/os_power11.o: $(SRC_DIR)/power.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC11] Compiling $<
	$(CC) $(ARM11_CFLAGS) -I$(INC_DIR) -c $< -o $@

$(BUILD_DIR)/%.o: $(OS_DIR)/%.c $(wildcard $(INC_DIR)/*.h) $(OS_DIR)/core11.h | dirs
	@echo [CC11] Compiling $<
	$(CC) $(ARM11_CFLAGS) -I$(OS_DIR) -c $< -o $@

$(BUILD_DIR)/audio11.elf: $(CORE11_OBJS) $(OS_DIR)/audio11.ld
	@echo [LD11] Linking ARM11 audio core
	$(LD) -T $(OS_DIR)/audio11.ld -nostdlib -nostartfiles -Wl,--build-id=none -Wl,--gc-sections $(CORE11_OBJS) -o $@ -lgcc

$(AUDIO11_BIN): $(BUILD_DIR)/audio11.elf
	@echo [BIN11] Creating $@
	$(OBJCOPY) -O binary $< $@

$(AUDIO11_BLOB): $(AUDIO11_BIN)
	@echo [BLOB] Embedding $< '->' $@
	$(PYTHON) tools/bin2c.py $< audio11_bin > $@

$(BUILD_DIR)/os_audio9.o: $(OS_DIR)/Audio9.c $(wildcard $(INC_DIR)/*.h) $(AUDIO11_BLOB) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -I$(BUILD_DIR) -c $< -o $@

$(BUILD_DIR)/os_gpu9.o: $(OS_DIR)/Gpu9.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_screen.o: $(SRC_DIR)/screen.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_assets.o: $(SRC_DIR)/assets.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_ui.o: $(SRC_DIR)/ui.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_files.o: $(OS_DIR)/Files.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_image.o: $(SRC_DIR)/image.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_jpeg.o: $(SRC_DIR)/jpeg.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_wav.o: $(SRC_DIR)/wav.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_wavload.o: $(SRC_DIR)/wavload.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_model.o: $(SRC_DIR)/model.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_rendertest.o: $(OS_DIR)/RenderTest.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_soft3d.o: $(OS_DIR)/Soft3D.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

# Vertex shaders: picasso (devkitPro's PICA200 assembler) makes the binary,
# tools/shbin2c.py turns it into a header for the screen that draws with it.
PICASSO ?= $(if $(DEVKITPRO),$(DEVKITPRO)/tools/bin/picasso,picasso)

$(BUILD_DIR)/model_shbin.h: $(OS_DIR)/model.v.pica tools/shbin2c.py | dirs
	@echo [PICA] Assembling $<
	$(PICASSO) -o $(BUILD_DIR)/model.shbin $<
	$(PYTHON) tools/shbin2c.py $(BUILD_DIR)/model.shbin model_shader > $@

$(BUILD_DIR)/os_model3d.o: $(OS_DIR)/Model3D.c $(wildcard $(INC_DIR)/*.h) $(BUILD_DIR)/model_shbin.h | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -I$(BUILD_DIR) -c $< -o $@

$(BUILD_DIR)/os_json.o: $(OS_DIR)/Json.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_glb.o: $(OS_DIR)/Glb.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_homemenu.o: $(OS_DIR)/HomeMenu.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_banner.o: $(OS_DIR)/Banner.c $(wildcard $(INC_DIR)/*.h) $(BUILD_DIR)/model_shbin.h | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -I$(BUILD_DIR) -c $< -o $@

$(BUILD_DIR)/os_homelayout.o: $(OS_DIR)/HomeLayout.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_theme.o: $(OS_DIR)/Theme.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_amenu.o: $(OS_DIR)/AmenuLoader.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_camera.o: $(OS_DIR)/Camera.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_store.o: $(OS_DIR)/Store.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_aes.o: $(OS_DIR)/Aes.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_nand.o: $(OS_DIR)/Nand.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_fwdump.o: $(OS_DIR)/FwDump.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_account.o: $(OS_DIR)/Account.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_qr.o: $(OS_DIR)/Qr.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_http.o: $(OS_DIR)/Http.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_update.o: $(OS_DIR)/Update.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_uisound.o: $(OS_DIR)/UiSound.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_wifitcp.o: $(OS_DIR)/WiFiTcp.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_wifiudp.o: $(OS_DIR)/WiFiUdp.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_appnet.o: $(OS_DIR)/AppNet.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_tls.o: $(OS_DIR)/Tls.c $(wildcard $(INC_DIR)/*.h) $(BEARSSL_HDRS) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -I$(BEARSSL_DIR)/inc -c $< -o $@

$(BUILD_DIR)/os_tlsroots.o: $(OS_DIR)/TlsRoots.c $(BEARSSL_HDRS) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -I$(BEARSSL_DIR)/inc -c $< -o $@

$(BUILD_DIR)/bearssl/%.o: $(BEARSSL_DIR)/src/%.c $(BEARSSL_HDRS) | dirs
	@mkdir -p $(dir $@)
	@echo [CC9 ] Compiling $<
	$(CC) $(BEARSSL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_p3d9.o: $(OS_DIR)/P3d9.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_stereo9.o: $(OS_DIR)/Stereo9.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_stereo2d.o: $(OS_DIR)/Stereo2d.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_ui3d.o: $(OS_DIR)/Ui3d.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_statusbar.o: $(OS_DIR)/StatusBar.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_fileview.o: $(OS_DIR)/FileView.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_fileops.o: $(OS_DIR)/FileOps.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_screenshot.o: $(OS_DIR)/Screenshot.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_touchcal.o: $(OS_DIR)/TouchCal.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_terminal.o: $(OS_DIR)/Terminal.c $(OS_DIR)/term.h $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_termcmds.o: $(OS_DIR)/TermCmds.c $(OS_DIR)/term.h $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_anim.o: $(OS_DIR)/Anim.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_wifi9.o: $(OS_DIR)/WiFi9.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_wifijoin.o: $(OS_DIR)/WiFiJoin.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_crypto.o: $(OS_DIR)/Crypto.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_touch9.o: $(OS_DIR)/Touch9.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_timer9.o: $(OS_DIR)/Timer9.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_power.o: $(SRC_DIR)/power.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_i2c.o: $(SRC_DIR)/i2c.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_string.o: $(SRC_DIR)/string.c | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_container.o: $(SRC_DIR)/container.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_sdmmc.o: $(SRC_DIR)/sdmmc.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_diskio.o: $(SRC_DIR)/diskio.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_ff.o: $(SRC_DIR)/ff.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_ffunicode.o: $(SRC_DIR)/ffunicode.c $(wildcard $(INC_DIR)/*.h) | dirs
	@echo [CC9 ] Compiling $< '(for OS)'
	$(CC) $(ARM9_CFLAGS) -c $< -o $@

$(BUILD_DIR)/os_launch.o: $(OS_DIR)/os_launch.s | dirs
	@echo [AS9 ] Assembling $<
	$(AS) $(ARM9_ASFLAGS) -c $< -o $@

os: $(OS_OBJS)
	@echo [LD9 ] Linking AuroraOS payload
	$(LD) -T $(OS_LD) -nostdlib -nostartfiles -Wl,--build-id=none -Wl,--gc-sections $(OS_OBJS) -o $(BUILD_DIR)/os.elf -lgcc
	$(OBJCOPY) -O binary $(BUILD_DIR)/os.elf $(BUILD_DIR)/os.bin
	@echo [PACK] Packing AURORAOS.BIN
	$(PYTHON) tools/aos_pack.py pack $(BUILD_DIR)/os.bin -o AURORAOS.BIN --arm9-load 0x22000000
	@echo "  -> AURORAOS.BIN (copy this to the SD card root)"

greentest: dirs
	$(AS) $(ARM9_ASFLAGS) -c tools/testpayload/payload.s -o $(BUILD_DIR)/payload.o
	$(LD) -T tools/testpayload/payload.ld -nostdlib -nostartfiles -Wl,--build-id=none $(BUILD_DIR)/payload.o -o $(BUILD_DIR)/payload.elf
	$(OBJCOPY) -O binary $(BUILD_DIR)/payload.elf $(BUILD_DIR)/payload.bin
	$(PYTHON) tools/aos_pack.py pack $(BUILD_DIR)/payload.bin -o greentest.bin --arm9-load 0x22000000
	@echo "  -> greentest.bin"
