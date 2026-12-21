# STM32F429IGT6 bootloader
# 需要 arm-none-eabi-gcc 在 PATH 中；Windows 上也可以直接用 scripts/build.ps1

TARGET   := boot
BUILD    := build
LDSCRIPT := project/stm32f429.ld
# 共用链接脚本：地址/长度靠 --defsym 传，这里编副本 A（48 KB 位）。
# 副本 B、S0 请用 scripts/build.ps1（-Slot b / s0），这里只保留 A 这一路。
LDMEM    := -Wl,--defsym,__FLASH_ORIGIN=0x08004080 -Wl,--defsym,__FLASH_LEN=49024

SRCS := apl/boot_main.c apl/boot_cli.c apl/boot_ind.c apl/boot_log.c \
        apl/boot_update.c apl/boot_recovery.c \
        bsl/bsl_board.c bsl/bsl_led.c bsl/bsl_time.c bsl/bsl_uart.c bsl/bsl_flash.c \
        bsl/bsl_buzzer.c bsl/bsl_reset.c bsl/bsl_wdt.c bsl/bsl_eeprom.c bsl/bsl_pvd.c bsl/bsl_sd.c bsl/bsl_usb.c \
        fml/fml_image.c fml/fml_meta.c fml/fml_ota.c fml/fml_ymodem.c fml/fml_jump.c fml/fml_panic.c \
        fml/fml_recov.c \
        fml/fml_sha256.c fml/fml_sign.c fml/fml_floor.c fml/fml_bootota.c fml/fml_bootslot.c \
        fml/fml_sdupdate.c fml/fml_fat32.c \
        project/startup_stm32f429xx.s

INCLUDES := -Iapl -Ibsl -Ifml -Iproject

# 升级口：1 = USART1(PA9/PA10)，3 = USART3(PC10/PC11)
UART     ?= 1
DEFS     := -DBSL_LOG_UART=$(UART)

CPU      := -mcpu=cortex-m4 -mthumb -mfloat-abi=soft
CFLAGS   := $(CPU) -std=c11 -O2 -g3 -Wall -Wextra -ffunction-sections -fdata-sections $(DEFS) $(INCLUDES)
LDFLAGS  := $(CPU) -T$(LDSCRIPT) $(LDMEM) -nostartfiles -Wl,--gc-sections \
            -Wl,-Map=$(BUILD)/$(TARGET).map -specs=nano.specs -specs=nosys.specs \
            -Wl,--no-warn-rwx-segments

PREFIX ?= arm-none-eabi-
CC     := $(PREFIX)gcc
OBJCOPY:= $(PREFIX)objcopy
SIZE   := $(PREFIX)size

all: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).bin $(BUILD)/$(TARGET).hex

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/$(TARGET).elf: $(SRCS) $(LDSCRIPT) | $(BUILD)
	$(CC) $(CFLAGS) $(SRCS) $(LDFLAGS) -o $@
	$(SIZE) $@

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/$(TARGET).hex: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O ihex $< $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
