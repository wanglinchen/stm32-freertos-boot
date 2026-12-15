# STM32F429IGT6 bootloader
# 需要 arm-none-eabi-gcc 在 PATH 中；Windows 上也可以直接用 scripts/build.ps1

TARGET   := boot
BUILD    := build
LDSCRIPT := project/stm32f429_boot.ld

SRCS := apl/boot_main.c \
        bsl/bsl_board.c bsl/bsl_led.c bsl/bsl_time.c bsl/bsl_uart.c bsl/bsl_flash.c \
        fml/fml_image.c fml/fml_loader.c fml/fml_jump.c \
        project/startup_stm32f429xx.s

INCLUDES := -Iapl -Ibsl -Ifml -Iproject

CPU      := -mcpu=cortex-m4 -mthumb -mfloat-abi=soft
CFLAGS   := $(CPU) -std=c11 -O2 -g3 -Wall -Wextra -ffunction-sections -fdata-sections $(INCLUDES)
LDFLAGS  := $(CPU) -T$(LDSCRIPT) -nostartfiles -Wl,--gc-sections \
            -Wl,-Map=$(BUILD)/$(TARGET).map -specs=nano.specs -specs=nosys.specs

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
