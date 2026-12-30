// the risc-v computer that linux runs on. its memory is the SPI RAM, with a 4 KB cache in the STM32
#include <stdint.h>
#include <string.h>
#include "vm.h"

#ifndef LINE_BITS
#define LINE_BITS 4            // 16 bytes
#endif
#ifndef SET_BITS
#define SET_BITS 7             // 128 sets, 2 ways, 4 KB total
#endif
#define LINE (1u << LINE_BITS)
#define SETS (1u << SET_BITS)
#define T_VALID 0x8000u
#define T_DIRTY 0x4000u
#define T_MRU   0x2000u        // way 1 was used last
#define T_TAG   0x1fffu
#ifndef INLINE
#define INLINE inline
#endif

static uint8_t  cdata[SETS * 2][LINE] __attribute__((aligned(4)));
static uint16_t ctag[SETS * 2];
static uint32_t iline = 0xffffffffu; static uint8_t *iptr; static uint32_t islot;

static __attribute__((noinline)) uint32_t line_miss(uint32_t ln, uint32_t s)
{
	uint32_t a = ctag[s], w = (a & T_MRU) || !(a & T_VALID) ? 0 : 1, old = ctag[s + w];
	if ((old & (T_VALID | T_DIRTY)) == (T_VALID | T_DIRTY))
		psram_write((((old & T_TAG) << SET_BITS) | s / 2) << LINE_BITS, cdata[s + w], LINE);
	if (islot == s + w) iline = 0xffffffffu;
	psram_read(ln << LINE_BITS, cdata[s + w], LINE);
	ctag[s + w] = (uint16_t)(T_VALID | ln >> SET_BITS | (w ? 0 : a & T_MRU));
	return w;
}
static INLINE uint8_t *line_get(uint32_t ln, uint32_t dirty)
{
	uint32_t s = (ln & (SETS - 1)) * 2, want = T_VALID | ln >> SET_BITS, a = ctag[s], b;
	if ((a & ~(T_DIRTY | T_MRU)) == want) { if ((a & T_MRU) || (dirty && !(a & T_DIRTY))) ctag[s] = (uint16_t)((a & ~T_MRU) | dirty); return cdata[s]; }
	b = ctag[s + 1];
	if ((b & ~T_DIRTY) != want) {
		if (!line_miss(ln, s)) { ctag[s] = (uint16_t)((ctag[s] & ~T_MRU) | dirty); return cdata[s]; }
		b = ctag[s + 1]; a = ctag[s];
	}
	if (!(a & T_MRU)) ctag[s] = (uint16_t)(a | T_MRU);
	if (dirty && !(b & T_DIRTY)) ctag[s + 1] = (uint16_t)(b | dirty);
	return cdata[s + 1];
}

static INLINE uint32_t ifetch(uint32_t o)
{
	uint32_t ln = o >> LINE_BITS;
	if (ln != iline) {
		iptr = line_get(ln, 0); iline = ln;
		islot = (uint32_t)(iptr - cdata[0]) >> LINE_BITS;
	}
	return *(uint32_t *)(iptr + (o & (LINE - 1)));
}
static uint32_t ld1(uint32_t o) { return line_get(o >> LINE_BITS, 0)[o & (LINE - 1)]; }
static uint32_t ld2(uint32_t o)
{
	if (o & 1) return ld1(o) | ld1(o + 1) << 8;
	return *(uint16_t *)(line_get(o >> LINE_BITS, 0) + (o & (LINE - 1)));
}
static uint32_t ld4(uint32_t o)
{
	if (o & 3) return ld1(o) | ld1(o + 1) << 8 | ld1(o + 2) << 16 | ld1(o + 3) << 24;
	return *(uint32_t *)(line_get(o >> LINE_BITS, 0) + (o & (LINE - 1)));
}
static void st1(uint32_t o, uint32_t v) { line_get(o >> LINE_BITS, T_DIRTY)[o & (LINE - 1)] = (uint8_t)v; }
static void st2(uint32_t o, uint32_t v)
{
	if (o & 1) { st1(o, v); st1(o + 1, v >> 8); return; }
	*(uint16_t *)(line_get(o >> LINE_BITS, T_DIRTY) + (o & (LINE - 1))) = (uint16_t)v;
}
static void st4(uint32_t o, uint32_t v)
{
	if (o & 3) { st1(o, v); st1(o + 1, v >> 8); st1(o + 2, v >> 16); st1(o + 3, v >> 24); return; }
	*(uint32_t *)(line_get(o >> LINE_BITS, T_DIRTY) + (o & (LINE - 1))) = v;
}

static uint8_t in[32] __attribute__((aligned(4))); static uint32_t in_a, in_i = 32;
static uint32_t gb(void) { if (in_i == 32) { flash_read(in_a, in, 32); in_a += 32; in_i = 0; } return in[in_i++]; }
#include "lzma.inc"

static uint32_t ctl_store(uint32_t a, uint32_t v);
static uint32_t ctl_load(uint32_t a);

#define MINIRV32_DECORATE static
#define MINI_RV32_RAM_SIZE VM_RAM
#define MINIRV32_IMPLEMENTATION
#define MINIRV32_CUSTOM_MEMORY_BUS
#define MINIRV32_FETCH4(o) ifetch(o)
#define MINIRV32_LOAD4(o) ld4(o)
#define MINIRV32_LOAD2(o) ld2(o)
#define MINIRV32_LOAD1(o) ld1(o)
#define MINIRV32_LOAD2_SIGNED(o) (int32_t)(int16_t)ld2(o)
#define MINIRV32_LOAD1_SIGNED(o) (int32_t)(int8_t)ld1(o)
#define MINIRV32_STORE4(o, v) st4(o, v)
#define MINIRV32_STORE2(o, v) st2(o, v)
#define MINIRV32_STORE1(o, v) st1(o, v)
#define MINIRV32_HANDLE_MEM_STORE_CONTROL(a, v) if (ctl_store(a, v)) return v;
#define MINIRV32_HANDLE_MEM_LOAD_CONTROL(a, r) r = ctl_load(a);
#include "mini-rv32ima.h"

static struct MiniRV32IMAState core;

static uint32_t ctl_store(uint32_t a, uint32_t v)
{
	if (a == 0x10000000) con_put((uint8_t)v);
	else if (a == 0x11004004) core.timermatchh = v;
	else if (a == 0x11004000) core.timermatchl = v;
	else if (a == 0x11100000) { core.pc += 4; return v; }
	return 0;
}
static uint32_t ctl_load(uint32_t a)
{
	if (a == 0x10000005) return 0x60 | (con_ready() ? 1 : 0);
	if (a == 0x10000000) return con_ready() ? (uint32_t)con_get() : 0;
	if (a == 0x1100bffc) return core.timerh;
	if (a == 0x1100bff8) return core.timerl;
	return 0;
}

void vm_run(uint32_t dtb)
{
	core.pc = MINIRV32_RAM_IMAGE_OFFSET;
	core.regs[11] = MINIRV32_RAM_IMAGE_OFFSET + dtb;
	core.extraflags = 3;
	uint32_t last = 0;
	for (;;) {
		// time is based on instructions, with real time it's too slow to keep up with the timer interrupt
		uint32_t el = core.cyclel - last; last = core.cyclel;
		int32_t r = MiniRV32IMAStep(&core, 0, 0, el, 1024);
		if (r == 1) {              // linux is idle, skip to the next timer tick
			if (core.timermatchh == core.timerh && core.timermatchl > core.timerl)
				core.timerl = core.timermatchl;
		} else if (r) return;
		con_tick();
	}
}

uint32_t vm_byte(uint32_t a) { return ld1(a); }
void vm_put(uint32_t a, uint32_t v) { st1(a, v); }
// the loader also uses the cache as a buffer
uint8_t *vm_scratch(void) { return cdata[0]; }
void vm_reset(void) { for (uint32_t i = 0; i < SETS * 2; i++) ctag[i] = 0; iline = 0xffffffffu; }
