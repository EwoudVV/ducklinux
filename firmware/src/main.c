// ducklinux, the hardware side. the risc-v computer is in vm.c
// SCK PA5, MISO PA11, MOSI PA7, RAM select PC14, flash select PB6
// NOFLASH is for the board without a flash chip: RAM select is PC15 and linux comes over serial every time
// PA14 is SWCLK and then serial TX, PA13 is SWDIO and then serial RX
#include "stm32c011.h"
#include "vm.h"

#define BAUD        115200u
#define CPU_HZ      48000000u
#define SWD_MS      3000        // how long the pads are for programming
#define KEY_MS      1000        // how long to wait for an L
#define DTB_ADDR    0x2c0000u   // linux runs out of memory if this is at the top of RAM
#define MAGIC       0x31584c44u // "DLX1"
#define KEY_REBOOT  0x1c        // the ctrl-backslash key

#ifdef NOFLASH
#define STORE "in the ram"
#define RAM_ID "ram id "
#else
#define STORE "on the flash"
#define RAM_ID ", ram id "
#endif

struct header { uint32_t magic, packed, kernel, dtb, crc_packed, crc_kernel, spare[2]; };

// small helpers
static void irq_off(void) { __asm volatile("cpsid i" ::: "memory"); }
static void irq_on(void) { __asm volatile("cpsie i" ::: "memory"); }
void *memcpy(void *d, const void *s, unsigned n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; return d; }
void *memset(void *d, int c, unsigned n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)c; return d; }

static void ms(uint32_t n)
{
	SYST_RVR = CPU_HZ / 1000 - 1; SYST_CVR = 0; SYST_CSR = 5;
	while (n) if (SYST_CSR & (1u << 16)) n--;
}
static uint32_t crc_step(uint32_t c, uint32_t b)
{
	static const uint32_t t[16] = { 0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
		0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c };
	c ^= b; c = c >> 4 ^ t[c & 15]; return c >> 4 ^ t[c & 15];
}
__attribute__((noreturn)) static void reboot(void)
{
	while (!(USART2_ISR & (1u << 6))) ;              // wait for the last character
	SCB_AIRCR = 0x05fa0004; for (;;) ;
}

// serial console
static volatile uint8_t ring[256], head, tail;
static uint8_t paused;
void usart2_irq(void)
{
	if (USART2_ISR & 0x0f) USART2_ICR = 0x0f;        // clear errors
	if (USART2_ISR & (1u << 5)) {
		uint8_t c = (uint8_t)USART2_RDR, n = (uint8_t)(head + 1);
		if (n != tail) { ring[head] = c; head = n; }
	}
}
void con_put(uint8_t c) { while (!(USART2_ISR & (1u << 7))) ; USART2_TDR = c; }
static int rx_ready(void) { return head != tail; }
static uint8_t rx(void) { uint8_t c = ring[tail]; tail = (uint8_t)(tail + 1); return c; }
int con_ready(void)
{
	if (!rx_ready()) return 0;
	if (ring[tail] == KEY_REBOOT) reboot();
	return 1;
}
int con_get(void) { return rx(); }
void con_tick(void)                                  // flow control
{
	uint8_t n = (uint8_t)(head - tail);
	if (!paused && n > 96) { con_put(0x13); paused = 1; }        // xoff
	else if (paused && n < 24) { con_put(0x11); paused = 0; }    // xon
}
static void str(const char *s) { while (*s) con_put((uint8_t)*s++); }
static void hex(uint32_t v, int digits) { while (digits--) con_put((uint8_t)"0123456789abcdef"[v >> (digits * 4) & 15]); }
static void line(const char *s) { str(s); str("\r\n"); }

// SPI
struct chip { uint32_t port, on, off; };
#ifdef NOFLASH
#define RAM_PIN 15
static const struct chip RAM = { GPIOC, 1u << 31, 1u << 15 };
#else
#define RAM_PIN 14
static const struct chip RAM = { GPIOC, 1u << 30, 1u << 14 }, ROM = { GPIOB, 1u << 22, 1u << 6 };   // PC14 and PB6
#endif
#define ON(c)  (BSRR((c).port) = (c).on)
#define OFF(c) (BSRR((c).port) = (c).off)
#define WAIT() while (!(SPI1_SR & 1)) ;
static inline uint32_t spi_rx(void) { WAIT(); return SPI1_DR; }

// RAM CS can be low for max 8 us and reading 16 bytes takes 6.7, so there can't be gaps between bytes
static inline __attribute__((always_inline)) void spi_read(const struct chip c, uint32_t cmd, uint32_t a, uint16_t *d, uint32_t n)
{
	uint16_t *e = d + n / 2; uint32_t h0 = cmd | (a >> 16 & 0xff) << 8, h1 = (a >> 8 & 0xff) | (a & 0xff) << 8, v;
	ON(c); SPI1_DR = (uint16_t)h0; SPI1_DR = (uint16_t)h1;
	spi_rx(); SPI1_DR = 0;
	spi_rx(); if (n > 2) SPI1_DR = 0;
	while (d + 2 < e) { v = spi_rx(); SPI1_DR = 0; *d++ = (uint16_t)v; }
	if (n > 2) *d++ = (uint16_t)spi_rx();
	v = spi_rx(); OFF(c); *d = (uint16_t)v;
}
static inline __attribute__((always_inline)) void spi_write(const struct chip c, uint32_t cmd, uint32_t a, const uint16_t *d, uint32_t n)
{
	const uint16_t *e = d + n / 2; uint32_t h0 = cmd | (a >> 16 & 0xff) << 8, h1 = (a >> 8 & 0xff) | (a & 0xff) << 8;
	ON(c); SPI1_DR = (uint16_t)h0; SPI1_DR = (uint16_t)h1;
	while (d < e) { spi_rx(); SPI1_DR = *d++; }
	spi_rx(); spi_rx(); OFF(c);
}
static void spi_cmd(uint32_t c)                      // just one byte
{
	SPI1_CR2 |= 1u << 12; *(volatile uint8_t *)0x4001300C = (uint8_t)c;
	WAIT();
	(void)*(volatile uint8_t *)0x4001300C;
	SPI1_CR2 &= ~(1u << 12);
}

static uint32_t slow_ram;                            // 12 MHz, 4 bytes at a time
void psram_read(uint32_t a, void *d, uint32_t n)
{
	uint8_t *p = d; uint32_t k = slow_ram ? 4 : 16;
	for (; n; n -= k, a += k, p += k) { irq_off(); if (k == 16) spi_read(RAM, 0x03, a, (uint16_t *)p, 16); else spi_read(RAM, 0x03, a, (uint16_t *)p, 4); irq_on(); }
}
void psram_write(uint32_t a, const void *s, uint32_t n)
{
	const uint8_t *p = s; uint32_t k = slow_ram ? 4 : 16;
	for (; n; n -= k, a += k, p += k) { irq_off(); if (k == 16) spi_write(RAM, 0x02, a, (const uint16_t *)p, 16); else spi_write(RAM, 0x02, a, (const uint16_t *)p, 4); irq_on(); }
}
#ifdef NOFLASH
#define IMAGE 0x500000u                              // the packed linux waits here in RAM until it's unpacked
void flash_read(uint32_t a, void *d, uint32_t n) { psram_read(IMAGE + a, d, n); }
#else
void flash_read(uint32_t a, void *d, uint32_t n) { spi_read(ROM, 0x03, a, d, n); }
#endif

static void spi_speed(int slow)
{
	SPI1_CR1 = 0;
	SPI1_CR2 = 7u << 8;                              // 8 bit
	SPI1_CR1 = 1u << 2 | 1u << 8 | 1u << 9 | (slow ? 1u : 0u) << 3;   // master, 24 or 12 MHz
	SPI1_CR1 |= 1u << 6; slow_ram = (uint32_t)slow;
}

// flash chip
#ifdef NOFLASH
static int flash_erase64(uint32_t a) { return 0; }
static int flash_page(uint32_t a, const uint8_t *d) { psram_write(IMAGE + a, d, 256); return 0; }
#else
static void flash_cmd(uint32_t c) { ON(ROM); spi_cmd(c); OFF(ROM); }
static uint32_t flash_id(void)
{
	uint16_t v[2]; ON(ROM); SPI1_DR = 0x9f; SPI1_DR = 0; v[0] = (uint16_t)spi_rx(); v[1] = (uint16_t)spi_rx(); OFF(ROM);
	return (uint32_t)(v[0] >> 8) << 16 | (uint32_t)(v[1] & 0xff) << 8 | v[1] >> 8;
}
static int flash_wait(uint32_t limit)                // 0 is ready
{
	for (uint32_t i = 0; i < limit * 10; i++) {
		ON(ROM); SPI1_DR = 0x05; uint32_t v = spi_rx(); OFF(ROM);
		if (!(v >> 8 & 1)) return 0;
		for (volatile int k = 0; k < 400; k++) ;     // about 0.1 ms
	}
	return 1;
}
static int flash_erase64(uint32_t a)
{
	flash_cmd(0x06); spi_write(ROM, 0xd8, a, 0, 0); return flash_wait(3000);
}
static int flash_page(uint32_t a, const uint8_t *d)
{
	flash_cmd(0x06); spi_write(ROM, 0x02, a, (const uint16_t *)d, 256); return flash_wait(100);
}
#endif
static uint32_t flash_crc(uint32_t a, uint32_t n)
{
	uint32_t b[8], c = ~0u;
	while (n) {
		uint32_t k = n < 32 ? n : 32; flash_read(a, b, 32);
		for (uint32_t i = 0; i < k; i++) c = crc_step(c, ((uint8_t *)b)[i]);
		a += k; n -= k;
	}
	return ~c;
}

// RAM chip
static void ram_start(void)
{
	ON(RAM); spi_cmd(0x66); OFF(RAM); ON(RAM); spi_cmd(0x99); OFF(RAM); ms(1);
}
static uint32_t ram_id(void)
{
	uint32_t v = 0; spi_read(RAM, 0x9f, 0, (uint16_t *)&v, 2); return v;   // should be 0d 5d
}
static int ram_test(void)                            // checks every address bit
{
	uint32_t b[4], bad = 0;
	for (int pass = 0; pass < 2; pass++) {
		uint32_t x = pass ? 0xffffffffu : 0;
		for (uint32_t a = VM_RAM / 2; a >= 16; a >>= 1) { b[0] = a ^ x; b[1] = ~a ^ x; b[2] = 0x5aa500ff ^ x; b[3] = a * 0x01010101u ^ x; psram_write(a, b, 16); }
		b[0] = b[1] = b[2] = b[3] = x; psram_write(0, b, 16);
		for (uint32_t a = VM_RAM / 2; a >= 16; a >>= 1) { psram_read(a, b, 16); bad |= (b[0] ^ a ^ x) | (b[1] ^ ~a ^ x) | (b[2] ^ 0x5aa500ff ^ x) | (b[3] ^ a * 0x01010101u ^ x); }
		psram_read(0, b, 16); bad |= (b[0] ^ x) | (b[1] ^ x) | (b[2] ^ x) | (b[3] ^ x);
	}
	return bad == 0;
}
static int ram_soak(void)                            // 64 KB of random data
{
	uint32_t b[4], s = 0x1234567, bad = 0;
	for (uint32_t a = 0; a < 65536; a += 16) { for (int i = 0; i < 4; i++) b[i] = s = s * 1664525u + 1013904223u; psram_write(a, b, 16); }
	s = 0x1234567;
	for (uint32_t a = 0; a < 65536; a += 16) { psram_read(a, b, 16); for (int i = 0; i < 4; i++) { s = s * 1664525u + 1013904223u; bad |= b[i] ^ s; } }
	return bad == 0;
}

// loader, for tools/load.py
// a message is a5 5a, a letter, a 4 byte number, 256 bytes if it's a W, and a crc32
//   E len   erase
//   W addr  write a page
//   V len   get the checksum
//   G       restart, or boot if there's no flash
//   S       back to programming mode
// replies: K ok, F flash error, N wrong crc
static int get(uint8_t *d, uint32_t n)               // gives up after half a second
{
	SYST_RVR = CPU_HZ / 1000 - 1; SYST_CVR = 0; SYST_CSR = 5;
	for (uint32_t quiet = 0; n; ) {
		if (rx_ready()) { *d++ = rx(); n--; quiet = 0; }
		else if ((SYST_CSR & (1u << 16)) && ++quiet > 500) return 1;
	}
	return 0;
}
static uint32_t w32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void swd_pins(void) { MODER(GPIOA) |= 0xau << 26; AFRH(GPIOA) &= ~(0xffu << 20); }
#ifndef NOFLASH
__attribute__((noreturn))
#endif
static void loader(void)
{
	uint8_t *b = vm_scratch(); uint32_t *check = (uint32_t *)(b + 512);   // the letter goes in b[3] so the rest is aligned
#ifdef NOFLASH
	int left = 0;                                    // ms until it asks for linux again
#else
	str("\r\nLOADER "); hex(flash_id(), 6); line("");
#endif
	for (uint8_t last = 0, c = 0; ; last = c) {
#ifdef NOFLASH
		while (!rx_ready()) { if (left-- == 0) { line("LOADER to ram, run load.py"); left = 1000; } ms(1); }
#else
		while (!rx_ready()) ;
#endif
		c = rx();
		if (last != 0xa5 || c != 0x5a) continue;
		if (get(b + 3, 5)) { con_put('N'); continue; }
		uint32_t n = 5, v = w32(b + 4), s = ~0u, bad = 0;
		if (b[3] == 'W') { if (get(b + 8, 256)) { con_put('N'); continue; } n += 256; }
		if (get(b + 3 + n, 4)) { con_put('N'); continue; }
		for (uint32_t i = 0; i < n; i++) s = crc_step(s, b[3 + i]);
		if (~s != w32(b + 3 + n)) { con_put('N'); continue; }
#ifdef NOFLASH
		left = 3000;
#endif
		switch (b[3]) {
		case 'E':
			for (uint32_t a = 0; a < v && a < (1u << 20) && !bad; a += 65536) bad = (uint32_t)flash_erase64(a);
			con_put(bad ? 'F' : 'K'); break;
		case 'W':
			if (v & 255) { con_put('F'); break; }
			bad = (uint32_t)flash_page(v, b + 8);
			flash_read(v, check, 256);
			for (uint32_t i = 0; i < 256; i++) bad |= ((uint8_t *)check)[i] ^ b[8 + i];
			con_put(bad ? 'F' : 'K'); break;
		case 'V': hex(flash_crc(0, v), 8); break;
#ifdef NOFLASH
		case 'G': return;                                // boots it, a restart would lose it
#else
		case 'G': reboot();
#endif
		case 'S':
			line("SWD mode"); while (!(USART2_ISR & (1u << 6))) ;
			irq_off(); swd_pins(); for (;;) ;
		}
	}
}
#ifdef NOFLASH
#define AGAIN reboot
#else
#define AGAIN loader
#endif
__attribute__((noreturn)) static void stop(const char *why)   // prints the error forever
{
	for (;;) {
		str("STOP: "); line(why);
		for (int i = 0; i < 30; i++) { ms(100); while (rx_ready()) { uint8_t c = rx(); if (c == 'L') AGAIN(); if (c == KEY_REBOOT) reboot(); } }
	}
}

// start
static void hardware(void)
{
	FLASH_ACR |= 1; while (!(FLASH_ACR & 1)) ;       // needed for 48 MHz
	FLASH_ACR |= 1u << 8;                            // prefetch
	RCC_CR &= ~(7u << 11);
	RCC_IOPENR |= 7; RCC_APBENR1 |= 1u << 17; RCC_APBENR2 |= 1u | 1u << 12; (void)RCC_APBENR2;
	// multiple pins are on the same ball, this selects PA5, PA7 and PA11. the default for SCK's ball is PA3
	SYSCFG_CFGR3 = 2u << 10 | 0u << 8 | 1u << 4;
	OFF(RAM);
#ifndef NOFLASH
	OFF(ROM);
#endif
	MODER(GPIOC) = (MODER(GPIOC) & ~(3u << RAM_PIN * 2)) | 1u << RAM_PIN * 2; OSPEEDR(GPIOC) |= 2u << RAM_PIN * 2;
#ifndef NOFLASH
	MODER(GPIOB) = (MODER(GPIOB) & ~(3u << 12)) | 1u << 12; OSPEEDR(GPIOB) |= 2u << 12;
#endif
	AFRL(GPIOA) &= ~(0xfu << 20 | 0xfu << 28); AFRH(GPIOA) &= ~(0xfu << 12);          // SPI1
	OSPEEDR(GPIOA) |= 3u << 10 | 3u << 14;
	PUPDR(GPIOA) = (PUPDR(GPIOA) & ~(3u << 22)) | 2u << 22;                           // pull-down on MISO
	MODER(GPIOA) = (MODER(GPIOA) & ~(3u << 10 | 3u << 14 | 3u << 22)) | 2u << 10 | 2u << 14 | 2u << 22;
	spi_speed(0);
}
static void serial(void)
{
	USART2_BRR = (CPU_HZ + BAUD / 2) / BAUD; USART2_CR3 = 0; USART2_CR1 = 1u | 1u << 2 | 1u << 3 | 1u << 5;
	AFRH(GPIOA) = (AFRH(GPIOA) & ~(0xffu << 20)) | 4u << 20 | 1u << 24;               // PA13 is RX, PA14 is TX
	PUPDR(GPIOA) = (PUPDR(GPIOA) & ~(0xfu << 26)) | 1u << 26;                         // pull-up on RX
	MODER(GPIOA) = (MODER(GPIOA) & ~(0xfu << 26)) | 0xau << 26;
	NVIC_ISER = 1u << USART2_IRQ; irq_on();
}
int main(void)
{
	struct header h; uint32_t c, id;
	hardware();
	ms(SWD_MS);
	serial(); ms(2);
#ifdef NOFLASH
	str("\r\n\r\nducklinux, no flash version\r\n");
#else
	str("\r\n\r\nducklinux, press L for the loader\r\n");
	for (int i = 0; i < KEY_MS / 10; i++) { ms(10); while (rx_ready()) if (rx() == 'L') loader(); }

	flash_cmd(0xab); ms(1);                          // wake up the flash
	id = flash_id(); str("flash id "); hex(id, 6);
	if (id == 0 || id == 0xffffff) { line(""); stop("no answer from the flash, check the wiring"); }
#endif
	ram_start(); id = ram_id(); str(RAM_ID); hex(id & 0xff, 2); hex(id >> 8 & 0xff, 2); line("");
	if (!ram_test() || !ram_soak()) {
		line("ram test failed at 24 MHz, trying 12 MHz"); spi_speed(1); ram_start();
		if (!ram_test() || !ram_soak()) stop("ram test failed, check the wiring");
	}
#ifdef NOFLASH
	loader();
#endif
	flash_read(0, &h, sizeof h);
	if (h.magic != MAGIC || h.packed > (1u << 20) || h.kernel > DTB_ADDR || h.dtb > 4096) stop("no linux " STORE ", use load.py");
	if (flash_crc(sizeof h, h.packed + h.dtb) != h.crc_packed) stop("wrong checksum " STORE ", use load.py again");
	line("unpacking linux (1 min)");
	vm_reset();
	if (vm_unlzma(sizeof h, h.kernel)) stop("unpacking failed");
	c = ~0u; for (uint32_t a = 0; a < h.kernel; a++) c = crc_step(c, vm_byte(a));
	if (~c != h.crc_kernel) stop("wrong checksum in ram, check the wiring");
	for (uint32_t i = 0; i < h.dtb; i += 32) { uint32_t b[8]; flash_read(sizeof h + h.packed + i, b, 32); for (int k = 0; k < 32; k++) vm_put(DTB_ADDR + i + (uint32_t)k, ((uint8_t *)b)[k]); }
	line("booting linux (3 to 4 min)");
	vm_run(DTB_ADDR);
	line("\r\nlinux exited, rebooting"); reboot();
}

extern uint32_t _sidata, _sdata, _edata, _sbss, _ebss, _estack;
void fault(void) { irq_off(); USART2_CR1 = 1u | 1u << 3; line("\r\nCRASH"); reboot(); }
__attribute__((used)) static void start(void)
{
	uint32_t *s = &_sidata, *d = &_sdata; while (d < &_edata) *d++ = *s++;
	for (d = &_sbss; d < &_ebss; ) *d++ = 0;
	main(); for (;;) ;
}
// workaround for errata 2.2.5, first RAM access after reset can fail
__attribute__((naked, used)) void reset(void) { __asm volatile("ldr r0, =0x20000000\n ldr r1, [r0]\n ldr r0, =start\n bx r0\n"); }
#define F (void *)fault
__attribute__((section(".vec"), used)) void *const vec[48] = { &_estack, (void *)reset, [2 ... 47] = F, [16 + USART2_IRQ] = (void *)usart2_irq };
