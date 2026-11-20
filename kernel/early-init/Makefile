CROSS_COMPILE ?= arm-none-eabi-
BUILD := .build
CONFIG_SRC := ../../experiments/z500-minboot/config-ubi-boot-a1
CFLAGS := -std=c11 -marm -march=armv7-a -mfloat-abi=soft -ffreestanding \
	-fno-builtin -fno-stack-protector -Os -Wall -Wextra -Werror -DZ5_CONFIG_RAW_BANKS=1

.PHONY: all
all: $(BUILD)/init

$(BUILD):
	mkdir -p $@

$(BUILD)/start.o: start.S | $(BUILD)
	$(CROSS_COMPILE)as -march=armv7-a $< -o $@

$(BUILD)/root.o: root.c | $(BUILD)
	$(CROSS_COMPILE)gcc $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: $(CONFIG_SRC)/%.c $(CONFIG_SRC)/record.h | $(BUILD)
	$(CROSS_COMPILE)gcc $(CFLAGS) -c $< -o $@

$(BUILD)/init: $(addprefix $(BUILD)/,start.o root.o boot_config.o record.o) probe.ld
	$(CROSS_COMPILE)ld --build-id=none -z noexecstack -T probe.ld $(filter %.o,$^) -o $@
