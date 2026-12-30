CC = arm-none-eabi-gcc
CF = -mcpu=cortex-m0plus -mthumb -O2 -ffreestanding -fno-tree-loop-distribute-patterns -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-override-init -ffunction-sections -fdata-sections -nostdlib -Wl,--gc-sections -Isrc -Isrc/inc
all: build/ducklinux.bin
build/ducklinux.elf: $(wildcard src/*)
	@mkdir -p build
	$(CC) $(CF) -T src/stm32c011.ld -Wl,-Map=build/ducklinux.map -o $@ src/main.c src/vm.c -lgcc
	arm-none-eabi-size $@
build/ducklinux.bin: build/ducklinux.elf
	arm-none-eabi-objcopy -O binary $< $@
	arm-none-eabi-objcopy -O ihex $< build/ducklinux.hex
sim: build/sim
build/sim: sim/stm32sim.c
	@mkdir -p build
	cc -O3 -Wall -Wno-unused -o $@ $<
.PHONY: all sim
