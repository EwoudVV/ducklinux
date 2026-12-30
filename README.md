# ducklinux

I got challenged to design the smallest board that can boot linux, and these two are mine.

| with flash | no flash |
| --- | --- |
| ![front](images/front.png) | ![no flash front](images/noflash-front.png) |
| ![back](images/back.png) | ![no flash back](images/noflash-back.png) |
| 3.6 x 3.0 mm | 3.4 x 2.2 mm |
| linux is stored on the board | linux is sent over serial every time it turns on |
| about 4.5 minutes to boot | 1.5 minutes to send, 4.5 to boot |
| `ducklinux.kicad_pro` | `noflash/ducklinux-noflash.kicad_pro` |

these times are from the simulator

## Status:

the boards are done but not ordered yet. the firmware boots linux in a simulator, i haven't tested it on the actual chip. im going to buy the breadboard parts to try that first

## how it works

the processor is an STM32C011D6, it's 1.4 x 1.7 mm and has 32 KB of flash and 6 KB of RAM. linux can't run on that directly, so the firmware emulates a RISC-V cpu (rv32ima) and boots linux on the emulated one

the emulated cpu uses an 8 MB SPI RAM chip as its memory. reading that over SPI is slow, so 4 KB of the STM32's own RAM is used as a cache

the kernel is linux 6.8 without MMU support. it's compressed with LZMA to about 800 KB to fit on a 1 MB SPI flash. on power up the STM32 unpacks it into the RAM, which takes about a minute, then it takes linux another 3.5 minutes to get to a shell (both times are from the simulator)

you get a busybox shell as root over serial. the normal login needs more than 8 MB so it's skipped. `/proc` isn't mounted and files are gone when you turn it off

## parts

| ref | part | LCSC |
| --- | --- | --- |
| U1 | STM32C011D6Y6TR | C6689571 |
| U2 | APS6404L-3SQR-ZR, 8 MB RAM | C3040877 |
| U3 | ZD25WQ80CNIGR, 1 MB flash | C42412960 |
| C1 | 4.7 uF 0201 | |
| C2, C4 | 100 nF 0201 | |
| C3 | 1 uF 0201 | |
| R1 | 10k 0201, pull-up on the RAM's chip select | |

the no flash version doesn't have U3 and C4

## pcb

both are 4 layers, 0.8 mm thick, with parts on both sides. tracks are 0.1 mm and vias are 0.2 mm with a 0.1 mm hole. JLC can make this, but some vias are in pads so it needs filled and capped vias, and ENIG. their minimum board size is 3 x 3 mm, so the no flash version needs a panel

| | with flash | no flash |
| --- | --- | --- |
| front | ![front routing](images/routing-front.png) | ![no flash front routing](images/noflash-routing-front.png) |
| back | ![back routing](images/routing-back.png) | ![no flash back routing](images/noflash-routing-back.png) |

there are no connectors, only 4 pads:

| pad | |
| --- | --- |
| J1 | 3.3 V, max 3.6 V |
| J2 | GND |
| J3 | SWCLK, then serial TX |
| J4 | SWDIO, then serial RX |

J3 and J4 are SWD for the first 3 seconds after power on. after that the firmware switches them to serial, 115200 baud

this is the schematic with flash. in the no flash version the RAM's chip select is on PC15 instead of PC14

![schematic](images/schematic.png)

## breadboard

the same firmware works on an STM32C011F6P6 (TSSOP20). for the RAM use an APS6404L-3SQR-SN, for the flash any 3.3 V SPI flash in SOP-8 that's at least 1 MB, like a W25Q80

| STM32 pin | | RAM pin | flash pin |
| --- | --- | --- | --- |
| 2 (PC14) | RAM CS, with 10k to 3.3 V | 1 | |
| 20 (PB6) | flash CS | | 1 |
| 12 (PA5) | SCK | 6 | 6 |
| 14 (PA7) | MOSI | 5 | 5 |
| 16 (PA11) | MISO | 2 | 2 |
| 4 | 3.3 V | 8 | 8, 3, 7 |
| 5 | GND | 4, 3, 7 | 4 |
| 18 (PA13) | SWDIO, serial RX | | |
| 19 (PA14) | SWCLK, serial TX | | |

put 100 nF next to each chip and 4.7 uF somewhere on the 3.3 V. SPI runs at 24 MHz, so im going to use short wires. if the RAM test fails at 24 MHz it tries again at 12.

for the no flash version, leave out the flash and connect RAM CS to pin 3 (PC15) instead of pin 2

## flashing

you need an ST-Link, a 3.3 V usb serial adapter (5 V breaks the RAM and flash), `arm-none-eabi-gcc`, python 3 and `xz`

```
cd firmware
make
python3 tools/pack.py
```

1. flash `build/ducklinux.hex` with the ST-Link and STM32CubeProgrammer
2. turn it off and connect the serial adapter instead of the ST-Link
3. run `python3 tools/load.py PORT` and turn it on when it says so. this writes linux to the SPI flash over serial, about 1.5 minutes

for the no flash version, use `make NOFLASH=1` and flash `build/ducklinux-noflash.hex`. `load.py` works the same, but you have to run it again every time the board turns on or reboots

other commands:

- `load.py PORT term` opens the console. ctrl-] exits, ctrl-\ reboots the board
- `load.py PORT swd` keeps J3 and J4 in SWD mode, for flashing the STM32 again

the ST-Link and the serial adapter can't be connected at the same time, they use the same pads

if something doesn't work it prints `STOP:` and the reason over serial

## simulator

I couldn't find a simulator for the STM32C011, so there's one in `firmware/sim`. it simulates the cpu, SPI, serial, the RAM and the flash, and prints an error if the firmware does something the datasheets don't allow

```
make
make NOFLASH=1
make sim
python3 sim/tests.py
```

this boots linux in it, and also tests things like a disconnected flash, broken RAM and losing power while flashing

## files

- `ducklinux.kicad_pro`: KiCad 10 project
- `noflash`: KiCad project for the no flash version
- `ducklinux.kicad_sym`, `ducklinux.pretty`, `3d`: symbols, footprints and 3D models
- `firmware/src`: STM32 firmware
- `firmware/tools`: `pack.py` makes the linux image, `load.py` writes it to the flash
- `firmware/sim`: simulator and tests

## license

[AGPL-3.0](LICENSE)

the RISC-V emulator is [mini-rv32ima](https://github.com/cnlohr/mini-rv32ima) by cnlohr ([license](firmware/src/mini-rv32ima.LICENSE)). the linux image is from [mini-rv32ima-images](https://github.com/cnlohr/mini-rv32ima-images), `pack.py` downloads it
