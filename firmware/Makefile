CC = arm-none-eabi-gcc
CF = -mcpu=cortex-m0plus -mthumb -O2 -ffreestanding -fno-tree-loop-distribute-patterns -Wall -Wextra -Wno-unused-parameter -Wno-unused-variable -Wno-sign-compare -Wno-override-init -ffunction-sections -fdata-sections -nostdlib -Wl,--gc-sections -Isrc -Isrc/inc
# make NOFLASH=1 is for the board without a flash chip
ifdef NOFLASH
CF += -DNOFLASH
N = ducklinux-noflash
else
N = ducklinux
endif
all: build/$N.bin
build/$N.elf: $(wildcard src/*)
	@mkdir -p build
	$(CC) $(CF) -T src/stm32c011.ld -Wl,-Map=build/$N.map -o $@ src/main.c src/vm.c -lgcc
	arm-none-eabi-size $@
build/$N.bin: build/$N.elf
	arm-none-eabi-objcopy -O binary $< $@
	arm-none-eabi-objcopy -O ihex $< build/$N.hex
sim: build/sim
build/sim: sim/stm32sim.c
	@mkdir -p build
	cc -O3 -Wall -Wno-unused -o $@ $<
.PHONY: all sim
