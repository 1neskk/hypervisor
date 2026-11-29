BUILD_DIR := build
TARGET := $(BUILD_DIR)/kernel.elf

CC := gcc
AS := nasm

CFLAGS := -ffreestanding -fno-stack-protector -fno-pie -fno-pic \
           -mno-red-zone -mcmodel=kernel -Wall -Wextra -MMD -MP
LDFLAGS := -nostdlib -static -no-pie -mcmodel=kernel -T link.ld

SOURCES := $(wildcard src/*.c)
ASM_SOURCES := $(wildcard src/**/*.asm)
OBJECTS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SOURCES)) \
		   $(patsubst src/%.asm,$(BUILD_DIR)/%.o,$(ASM_SOURCES))
DEPS := $(OBJECTS:.o=.d)

DEPFLAGS = -MT $@ -MMD -MP -MF $(BUILD_DIR)/$*.d

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJECTS) link.ld
	$(CC) $(CFLAGS) $(OBJECTS) -o $(TARGET) $(LDFLAGS)

$(BUILD_DIR)/%.o: src/%.c
	mkdir -p $(@D)
	$(CC) $(CFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: src/%.asm
	mkdir -p $(@D)
	$(AS) -f elf64 $< -o $@

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)