// STM32C011, RAM and flash simulator. prints an error if something is out of spec
// sim [-p] [-q] [-s option] ducklinux.bin linux.img, -p makes a serial port for load.py
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <util.h>
#include <sys/ioctl.h>
#include <time.h>
#include <signal.h>
#define HZ 48000000ull
static uint64_t cyc; static uint8_t rom[32768], sram[6144], psr[8 << 20], nor[1 << 20]; static int fdi = 0, fdo = 1, quiet;
static const char *norfile; static int o_nopinmux, o_ramdead, o_noflash, o_ramslow, o_noise, o_dirty, ram_cs = 14; static uint64_t o_cut;
static uint32_t r[16], ps_n, ps_z, ps_c, ps_v, primask, ipsr; static uint64_t instret; static int warned; static uint32_t lowsp = ~0u;
static void warn(const char *f, long a, long b) { if (warned++ < 25) { fprintf(stderr, "\nRULE BROKEN at %.6f s, pc %08x: ", cyc / (double)HZ, r[15]); fprintf(stderr, f, a, b); fputc('\n', stderr); } }
static void die(const char *f, long a) { fprintf(stderr, "\nSIM STOP at %.6f s pc %08x lr %08x: ", cyc / (double)HZ, r[15], r[14]); fprintf(stderr, f, a); fputc('\n', stderr); exit(3); }

// GPIO
static struct { uint32_t moder, ospeed, pupd, odr, af[2]; } gp[3]; static uint32_t cfgr3, iopen, apb1, apb2, acr = 0x40600, rcc_cr = 0x1540;
static int mode(int p, int n) { return gp[p].moder >> (n * 2) & 3; } static int af(int p, int n) { return gp[p].af[n >> 3] >> ((n & 7) * 4) & 15; }
static int pin_on(int n)            // some pins share a ball, this is the one that's picked
{
	if (o_nopinmux) return 1;
	if (n >= 3 && n <= 6) return (int)(cfgr3 >> 10 & 3) == n - 3;
	if (n == 7) return (cfgr3 >> 8 & 3) == 0;
	if (n == 11) return (cfgr3 >> 4 & 3) == 1;
	return 1;
}
static int cs_level(int p, int n) { return mode(p, n) == 1 ? gp[p].odr >> n & 1 : 1; }   // pull-up

// RAM chip
static struct { int sel, n; uint8_t cmd; uint32_t a; uint64_t t0, tend; int rsten, ready; uint64_t rd, wr, longest, sels; } P;
static void p_sel(int on)
{
	if (on) { P.sel = 1; P.n = 0; P.t0 = cyc; P.sels++; if (cyc < HZ * 150 / 1000000) warn("RAM used before its 150 us power up time", 0, 0); if (P.tend && cyc - P.tend < 1) warn("RAM select high too short", 0, 0); }
	else { P.sel = 0; P.tend = cyc; uint64_t d = cyc - P.t0; if (d > P.longest) P.longest = d; if (d * 1000000 > 8 * HZ) warn("RAM selected for %ld ns, the limit is 8000", (long)(d * 1000000000ull / HZ), 0);
		if (P.n == 1 && P.cmd == 0x66) P.rsten = 1; else if (P.n == 1 && P.cmd == 0x99 && P.rsten) { P.ready = 1; P.rsten = 0; } else P.rsten = 0; }
}
static int p_byte(int in)
{
	int out = -1, n = P.n++;
	if (n == 0) { P.cmd = (uint8_t)in; P.a = 0; if (in != 0x66 && in != 0x99 && !P.ready) warn("RAM used before its reset command (%02lx)", in, 0); return -1; }
	if (n < 4) { P.a = P.a << 8 | (uint32_t)in; if (n == 3) P.a &= 0x7fffff; return -1; }
	if (P.cmd == 0x03) { out = psr[P.a]; P.a = (P.a + 1) & 0x7fffff; P.rd++; }
	else if (P.cmd == 0x02) { if (!o_ramdead) psr[P.a] = (uint8_t)in; P.a = (P.a + 1) & 0x7fffff; P.wr++; }
	else if (P.cmd == 0x9f) out = n == 4 ? 0x0d : n == 5 ? 0x5d : 0x40;
	else if (n == 4) warn("RAM got an unknown command %02lx", P.cmd, 0);
	return out;
}
// flash chip
static struct { int sel, n, wel; uint8_t cmd, buf[256]; uint32_t a; uint64_t busy, rd, erases, pages; int cnt; } F;
static void f_sel(int on)
{
	if (on) { F.sel = 1; F.n = 0; F.cnt = 0; return; }
	F.sel = 0; int busy = cyc < F.busy;
	if (busy) return;
	if (F.n == 1 && F.cmd == 0x06) F.wel = 1;
	else if (F.n == 4 && (F.cmd == 0xd8 || F.cmd == 0x20)) {
		if (!F.wel) { warn("flash erase without write enable", 0, 0); return; }
		uint32_t s = F.cmd == 0xd8 ? 65536 : 4096; memset(nor + (F.a & 0xfffff & ~(s - 1)), 0xff, s); F.busy = cyc + HZ * 6 / 1000; F.wel = 0; F.erases++;
	} else if (F.cmd == 0x02 && F.n > 4) {
		if (!F.wel) { warn("flash write without write enable", 0, 0); return; }
		for (int i = 0; i < 256 && i < F.cnt; i++) { uint32_t p = (F.a & 0xfff00) | ((F.a + (uint32_t)i) & 255); if (o_dirty && F.pages == 5) continue; nor[p] &= F.buf[i]; }
		F.busy = cyc + HZ * 15 / 10000; F.wel = 0; F.pages++;
	}
}
static int f_byte(int in)
{
	int n = F.n++; if (o_noflash) return -1;
	if (n == 0) { F.cmd = (uint8_t)in; F.a = 0; if (cyc < F.busy && in != 0x05) warn("flash got command %02lx while still busy", in, 0); return -1; }
	if (F.cmd == 0x05) return (cyc < F.busy) | F.wel << 1;
	if (F.cmd == 0x9f) return n == 1 ? 0xba : n == 2 ? 0x60 : 0x14;      // maker, type, size
	if (n < 4) { F.a = F.a << 8 | (uint32_t)in; return -1; }
	if (F.cmd == 0x03) { F.rd++; return nor[F.a++ & 0xfffff]; }
	if (F.cmd == 0x02) { F.buf[F.cnt++ & 255] = (uint8_t)in; return -1; }
	return -1;
}
// SPI1
static uint32_t cr1, cr2 = 0x700; static uint8_t tq[4], rq[4]; static int tn, rn, shifting, sh_out, sh_in, ovr; static uint64_t sh_end, spibits;
static void spi_begin(uint64_t t)
{
	int b = tq[0], ok_ck = pin_on(5) && mode(0, 5) == 2 && af(0, 5) == 0, ok_mo = pin_on(7) && mode(0, 7) == 2 && af(0, 7) == 0, ok_mi = pin_on(11) && mode(0, 11) == 2 && af(0, 11) == 0;
	memmove(tq, tq + 1, 3); tn--; shifting = 1; int pr = 2 << (cr1 >> 3 & 7); sh_end = t + 8ull * (uint64_t)pr; sh_in = 0;
	if (!ok_mo) b = 0;
	if (ok_ck) {
		int got = -1; spibits += 8;
		if (P.sel && F.sel) warn("both chips selected at once", 0, 0);
		if (P.sel) { int v = p_byte(b); if (v >= 0 && o_ramslow && pr == 2 && (rand() & 63) == 0) v ^= 1 << (rand() & 7); if (v >= 0) got = v; }
		if (F.sel) { int v = f_byte(b); if (v >= 0) got = v; }
		if (got >= 0 && ok_mi) sh_in = got;
	}
}
static void spi_sync(void)
{
	while (shifting && sh_end <= cyc) {
		if (rn < 4) rq[rn++] = (uint8_t)sh_in; else { ovr = 1; warn("SPI receive queue overflowed", 0, 0); }
		shifting = 0; if (tn && (cr1 & 64)) spi_begin(sh_end);
	}
}
static void spi_push(int b) { if (!(cr1 & 64)) warn("SPI used while off", 0, 0); if (tn >= 4) { warn("SPI send queue overflowed", 0, 0); return; } tq[tn++] = (uint8_t)b; if (!shifting) spi_begin(cyc); }
static int spi_pop(void) { if (!rn) { warn("SPI read with nothing there", 0, 0); return 0; } int v = rq[0]; memmove(rq, rq + 1, 3); rn--; return v; }
static void cs_sync(void)
{
	int p = !cs_level(2, ram_cs), f = !cs_level(1, 6);
	if ((p != P.sel || f != F.sel) && (shifting || tn)) warn("chip select changed in the middle of a transfer", 0, 0);
	if (p != P.sel) p_sel(p); if (f != F.sel) f_sel(f);
}
// USART2
static uint32_t ucr1, ubrr, uisr = 0xc0, urdr; static uint64_t tx_end, rx_next, poll_next; static int txd = -1, tshift = -1, inq = -1; static uint64_t rxlost;
static void u_out(int c) { static int nl; if (c == '\n' && nl++ < 9 && !quiet) fprintf(stderr, "SIM: line %d at %.1f s\n", nl, cyc / (double)HZ); static char w[4]; static int once; w[0] = w[1]; w[1] = w[2]; w[2] = (char)c; if (!once && !quiet && w[0] == '~' && w[1] == ' ' && w[2] == '#') { once = 1; fprintf(stderr, "SIM: linux prompt after %.1f s of chip time\n", cyc / (double)HZ); } if (mode(0, 14) == 2 && af(0, 14) == 1) { uint8_t b = (uint8_t)c; while (write(fdo, &b, 1) < 0) usleep(100); } else warn("serial sent while its pin is not set up", 0, 0); }
static void usart_sync(void)
{
	uint64_t bit = ubrr ? ubrr : 1;
	while (tshift >= 0 && tx_end <= cyc) { u_out(tshift); tshift = -1; if (txd >= 0) { tshift = txd; txd = -1; tx_end += bit * 10; } }
	uisr = (uisr & ~0xc0u) | (txd < 0 ? 0x80 : 0) | (tshift < 0 && txd < 0 ? 0x40 : 0);
	if (cyc >= rx_next) {
		if (inq < 0 && cyc >= poll_next) { poll_next = cyc + HZ / 4000; uint8_t b; if (read(fdi, &b, 1) == 1) { inq = b; rx_next = cyc + bit * 10; return; } }
		if (inq >= 0) {
			if ((ucr1 & 5) == 5 && mode(0, 13) == 2 && af(0, 13) == 4) {
				if (o_noise && (rand() % 3000) == 0) inq ^= 4;
				if (uisr & 32) { uisr |= 8; rxlost++; } else { urdr = (uint32_t)inq; uisr |= 32; }
			}
			inq = -1; uint8_t b; if (read(fdi, &b, 1) == 1) { inq = b; rx_next = cyc + bit * 10; }
		}
	}
}
// core peripherals
static uint32_t st_csr, st_rvr, nvic; static uint64_t st_t0; static uint64_t next_ev;
static int st_flag(void) { if (!(st_csr & 1)) return 0; uint64_t p = st_rvr + 1ull, k = (cyc - st_t0) / p; if (k) { st_t0 += k * p; return 1; } return 0; }
static void boot(void);
static uint32_t io_read(uint32_t a, int sz)
{
	if (a >= 0x50000000 && a < 0x50000c00) { int p = (a >> 10) & 3; uint32_t o = a & 0x3ff; if (!(iopen >> p & 1)) warn("GPIO %ld read with its clock off", p, 0);
		switch (o) { case 0: return gp[p].moder; case 8: return gp[p].ospeed; case 12: return gp[p].pupd; case 0x14: return gp[p].odr; case 0x20: return gp[p].af[0]; case 0x24: return gp[p].af[1]; } die("GPIO read %lx", a); }
	switch (a) {
	case 0x40022000: return acr; case 0x40021000: return rcc_cr; case 0x40021034: return iopen; case 0x4002103c: return apb1; case 0x40021040: return apb2;
	case 0x40013000: return cr1; case 0x40013004: return cr2;
	case 0x40013008: spi_sync(); return (uint32_t)((rn >= (cr2 & 4096 ? 1 : 2)) | (tn <= 2) << 1 | ovr << 6 | (shifting || tn) << 7 | (rn > 3 ? 3 : rn) << 9 | (tn > 3 ? 3 : tn) << 11);
	case 0x4001300c: spi_sync(); if (sz == 1) return (uint32_t)spi_pop(); { int l = spi_pop(); return (uint32_t)(l | spi_pop() << 8); }
	case 0x40004400: return ucr1; case 0x4000441c: usart_sync(); return uisr; case 0x40004424: usart_sync(); uisr &= ~32u; return urdr;
	case 0xe000e010: { uint32_t v = st_csr | (uint32_t)st_flag() << 16; return v; }
	}
	die("read from %lx, which the simulator does not know", a); return 0;
}
static void io_write(uint32_t a, uint32_t v, int sz)
{
	if (a >= 0x50000000 && a < 0x50000c00) { int p = (a >> 10) & 3; uint32_t o = a & 0x3ff; if (!(iopen >> p & 1)) warn("GPIO %ld written with its clock off", p, 0); spi_sync();
		switch (o) { case 0: gp[p].moder = v; break; case 8: gp[p].ospeed = v; break; case 12: gp[p].pupd = v; break; case 0x18: gp[p].odr = (gp[p].odr & ~(v >> 16)) | (v & 0xffff); break; case 0x20: gp[p].af[0] = v; break; case 0x24: gp[p].af[1] = v; break; default: die("GPIO write %lx", a); }
		cs_sync(); return; }
	if (a >= 0x40013000 && a < 0x40013400 && !(apb2 & 4096)) warn("SPI written with its clock off", 0, 0);
	if (a >= 0x40004400 && a < 0x40004800 && !(apb1 & 1 << 17)) warn("USART written with its clock off", 0, 0);
	switch (a) {
	case 0x40022000: acr = v; return;
	case 0x40021000: if (!(v >> 11 & 7) && !(acr & 7)) warn("48 MHz without a flash wait state", 0, 0); rcc_cr = v; return;
	case 0x40021034: iopen = v; return; case 0x4002103c: apb1 = v; return; case 0x40021040: apb2 = v; return;
	case 0x4001003c: if (!(apb2 & 1)) warn("SYSCFG written with its clock off", 0, 0); cfgr3 = v; return;
	case 0x40013000: spi_sync(); if ((cr1 & 64) && !(v & 64) && (shifting || tn)) warn("SPI turned off during a transfer", 0, 0); cr1 = v; if (v & 64) { if ((v & 0x304) != 0x304) warn("SPI not set up as a master (%lx)", v, 0); } else rn = tn = 0; return;
	case 0x40013004: cr2 = v; return;
	case 0x4001300c: spi_sync(); spi_push(v & 255); if (sz == 2) spi_push(v >> 8 & 255); return;
	case 0x40004400: usart_sync(); ucr1 = v; return; case 0x40004408: return; case 0x4000440c: ubrr = v; if (llabs((long long)(HZ / v) - 115200) > 1500) warn("serial speed is off: %ld", (long)(HZ / v), 0); return;
	case 0x40004420: if (v & 8) uisr &= ~8u; return;
	case 0x40004428: usart_sync(); if ((ucr1 & 9) != 9) warn("serial used while off", 0, 0); if (tshift < 0) { tshift = v & 255; tx_end = cyc + (ubrr ? ubrr : 1) * 10ull; } else if (txd < 0) txd = v & 255; else warn("serial character overwritten", 0, 0); return;
	case 0xe000e010: st_csr = v & 7; st_t0 = cyc; if (v & 2) die("SysTick interrupt is not modelled %lx", v); return; case 0xe000e014: st_rvr = v & 0xffffff; return; case 0xe000e018: st_t0 = cyc; return;
	case 0xe000e100: nvic |= v; return;
	case 0xe000ed0c: if (v == 0x05fa0004) { usart_sync(); boot(); } return;
	}
	die("write to %lx, which the simulator does not know", a);
}
// memory
static uint32_t ln[4] = { ~0u, ~0u, ~0u, ~0u };
static inline void fline(uint32_t a) { uint32_t l = a >> 3; if (l == ln[0]) return; if (l == ln[1] || l == ln[2]) { uint32_t t = ln[0]; if (l == ln[2]) ln[2] = ln[1]; ln[1] = t; ln[0] = l; return; } if (l != ln[0] + 1 && (rcc_cr >> 11 & 7) == 0) cyc++; ln[2] = ln[1]; ln[1] = ln[0]; ln[0] = l; }
static uint32_t rd(uint32_t a, int sz)
{
	if (a & (uint32_t)(sz - 1)) die("unaligned read %lx", a);
	const uint8_t *p;
	if (a - 0x20000000 < sizeof sram) p = sram + (a - 0x20000000);
	else if (a - 0x08000000 < sizeof rom) { p = rom + (a - 0x08000000); fline(a); }
	else if (a < sizeof rom) p = rom + a;
	else return io_read(a, sz);
	return sz == 4 ? *(const uint32_t *)p : sz == 2 ? *(const uint16_t *)p : *p;
}
static void wr(uint32_t a, uint32_t v, int sz)
{
	if (a & (uint32_t)(sz - 1)) die("unaligned write %lx", a);
	if (a - 0x20000000 < sizeof sram) { uint8_t *p = sram + (a - 0x20000000); if (sz == 4) *(uint32_t *)p = v; else if (sz == 2) *(uint16_t *)p = (uint16_t)v; else *p = (uint8_t)v; }
	else io_write(a, v, sz);
}
// Cortex-M0+
static uint32_t adc(uint32_t a, uint32_t b, uint32_t c) { uint64_t u = (uint64_t)a + b + c; uint32_t s = (uint32_t)u; ps_c = (uint32_t)(u >> 32); ps_v = (~(a ^ b) & (a ^ s)) >> 31; ps_n = s >> 31; ps_z = s == 0; return s; }
static uint32_t nz(uint32_t v) { ps_n = v >> 31; ps_z = v == 0; return v; }
#ifdef PROFILE
static uint64_t hot[16384], last; static uint32_t lpc;
#define PROF hot[lpc] += cyc - last; last = cyc; lpc = (pc - 0x08000000) >> 1;
#else
#define PROF
#endif
static void irq_check(void)
{
	usart_sync();
	if (!primask && !ipsr && (nvic >> 28 & 1) && (ucr1 & 32) && (uisr & 0x28)) {
		uint32_t sp = r[13], al = sp >> 2 & 1; sp = (sp & ~4u) - 32; uint32_t f[8] = { r[0], r[1], r[2], r[3], r[12], r[14], r[15], ps_n << 31 | ps_z << 30 | ps_c << 29 | ps_v << 28 | al << 9 };
		for (int i = 0; i < 8; i++) wr(sp + 4u * (uint32_t)i, f[i], 4);
		r[13] = sp; if (sp < lowsp) lowsp = sp; r[14] = 0xfffffff9; ipsr = 44; r[15] = rd(0x08000000 + 44 * 4, 4) & ~1u; cyc += 15;
	}
	next_ev = cyc + 1200;
}
static void bx(uint32_t a)
{
	if (a >= 0xfffffff0) { uint32_t sp = r[13]; r[0] = rd(sp, 4); r[1] = rd(sp + 4, 4); r[2] = rd(sp + 8, 4); r[3] = rd(sp + 12, 4); r[12] = rd(sp + 16, 4); r[14] = rd(sp + 20, 4); r[15] = rd(sp + 24, 4); uint32_t x = rd(sp + 28, 4); r[13] = sp + 32 + (x >> 9 & 1) * 4; ps_n = x >> 31; ps_z = x >> 30 & 1; ps_c = x >> 29 & 1; ps_v = x >> 28 & 1; ipsr = 0; cyc += 13; return; }
	if (!(a & 1)) die("jump to ARM code %lx", a); r[15] = a & ~1u;
}
static uint64_t start_cyc, resets;
static void boot(void)
{
	memset(gp, 0, sizeof gp); gp[0].moder = 0xebffffff; gp[1].moder = gp[2].moder = 0xffffffff; gp[0].pupd = 0x24000000; gp[0].ospeed = 0x0c000000; cfgr3 = iopen = apb1 = apb2 = 0; acr = 0x40600; rcc_cr = 0x1540; cr1 = 0; cr2 = 0x700; tn = rn = shifting = 0; ucr1 = 0; uisr = 0xc0; txd = tshift = -1; nvic = primask = ipsr = 0; st_csr = 0;
	cs_sync(); r[13] = *(uint32_t *)rom; r[15] = *(uint32_t *)(rom + 4) & ~1u; resets++;
}
static inline int cond(int c) { int t; switch (c >> 1) { case 0: t = (int)ps_z; break; case 1: t = (int)ps_c; break; case 2: t = (int)ps_n; break; case 3: t = (int)ps_v; break; case 4: t = ps_c && !ps_z; break; case 5: t = ps_n == ps_v; break; case 6: t = !ps_z && ps_n == ps_v; break; default: t = 1; } return t ^ (c & 1); }
#define B(h, l) ((op >> l) & ((1u << (h - l + 1)) - 1))
static void run(void)
{
	for (;;) {
		if (cyc >= next_ev) { irq_check(); if (o_cut && cyc > o_cut) { fprintf(stderr, "\npower cut\n"); return; } }
		uint32_t pc = r[15], op; if (pc - 0x08000000 >= sizeof rom) die("ran off into %lx", pc);
		fline(pc); op = *(uint16_t *)(rom + pc - 0x08000000); r[15] = pc + 2; cyc++; instret++; PROF
		uint32_t d = B(2, 0), n = B(5, 3), m = B(8, 6), a, b, s;
		switch (op >> 11) {
		case 0: s = B(10, 6); if (s) ps_c = r[n] >> (32 - s) & 1; r[d] = nz(r[n] << s); break;
		case 1: s = B(10, 6); if (!s) { ps_c = r[n] >> 31; r[d] = nz(0); } else { ps_c = r[n] >> (s - 1) & 1; r[d] = nz(r[n] >> s); } break;
		case 2: s = B(10, 6); if (!s) { ps_c = r[n] >> 31; r[d] = nz((uint32_t)((int32_t)r[n] >> 31)); } else { ps_c = r[n] >> (s - 1) & 1; r[d] = nz((uint32_t)((int32_t)r[n] >> s)); } break;
		case 3: b = op & 1024 ? m : r[m]; r[d] = op & 512 ? adc(r[n], ~b, 1) : adc(r[n], b, 0); break;
		case 4: r[B(10, 8)] = nz(op & 255); break;
		case 5: adc(r[B(10, 8)], ~(op & 255), 1); break;
		case 6: r[B(10, 8)] = adc(r[B(10, 8)], op & 255, 0); break;
		case 7: r[B(10, 8)] = adc(r[B(10, 8)], ~(op & 255), 1); break;
		case 8:
			if (op & 1024) { uint32_t rm = B(6, 3), rdn = d | (op >> 4 & 8), v = rm == 15 ? pc + 4 : r[rm];
				switch (B(9, 8)) { case 0: if (rdn == 15) { r[15] = (pc + 4 + v) & ~1u; cyc++; } else r[rdn] += v; if (rdn == 13) r[13] &= ~3u; break; case 1: adc(rdn == 15 ? pc + 4 : r[rdn], ~v, 1); break; case 2: if (rdn == 15) { r[15] = v & ~1u; cyc++; } else r[rdn] = rdn == 13 ? v & ~3u : v; break;
				case 3: if (op & 128) r[14] = (pc + 2) | 1; cyc++; bx(v); break; } break; }
			a = r[d]; b = r[n];
			switch (B(9, 6)) {
			case 0: r[d] = nz(a & b); break; case 1: r[d] = nz(a ^ b); break;
			case 2: s = b & 255; if (s) { ps_c = s > 32 ? 0 : a >> (32 - s) & 1; a = s > 31 ? 0 : a << s; } r[d] = nz(a); break;
			case 3: s = b & 255; if (s) { ps_c = s > 32 ? 0 : s == 32 ? a >> 31 : a >> (s - 1) & 1; a = s > 31 ? 0 : a >> s; } r[d] = nz(a); break;
			case 4: s = b & 255; if (s) { if (s > 31) { ps_c = a >> 31; a = (uint32_t)((int32_t)a >> 31); } else { ps_c = a >> (s - 1) & 1; a = (uint32_t)((int32_t)a >> s); } } r[d] = nz(a); break;
			case 5: r[d] = adc(a, b, ps_c); break; case 6: r[d] = adc(a, ~b, ps_c); break;
			case 7: s = b & 255; if (s) { s &= 31; if (s) a = a >> s | a << (32 - s); ps_c = a >> 31; } r[d] = nz(a); break;
			case 8: nz(a & b); break; case 9: r[d] = adc(~b, 0, 1); break; case 10: adc(a, ~b, 1); break; case 11: adc(a, b, 0); break;
			case 12: r[d] = nz(a | b); break; case 13: r[d] = nz(a * b); break; case 14: r[d] = nz(a & ~b); break; case 15: r[d] = nz(~b); break; } break;
		case 9: cyc++; r[B(10, 8)] = rd(((pc + 4) & ~3u) + B(7, 0) * 4, 4); break;
		case 10: case 11: a = r[n] + r[m]; cyc += a >> 28 != 5; switch (B(11, 9)) { case 0: wr(a, r[d], 4); break; case 1: wr(a, r[d], 2); break; case 2: wr(a, r[d], 1); break; case 3: r[d] = (uint32_t)(int8_t)rd(a, 1); break; case 4: r[d] = rd(a, 4); break; case 5: r[d] = rd(a, 2); break; case 6: r[d] = rd(a, 1); break; case 7: r[d] = (uint32_t)(int16_t)rd(a, 2); break; } break;
		case 12: a = r[n] + B(10, 6) * 4; cyc += a >> 28 != 5; wr(a, r[d], 4); break; case 13: a = r[n] + B(10, 6) * 4; cyc += a >> 28 != 5; r[d] = rd(a, 4); break;
		case 14: cyc++; wr(r[n] + B(10, 6), r[d], 1); break; case 15: cyc++; r[d] = rd(r[n] + B(10, 6), 1); break;
		case 16: cyc++; wr(r[n] + B(10, 6) * 2, r[d], 2); break; case 17: cyc++; r[d] = rd(r[n] + B(10, 6) * 2, 2); break;
		case 18: cyc++; wr(r[13] + B(7, 0) * 4, r[B(10, 8)], 4); break; case 19: cyc++; r[B(10, 8)] = rd(r[13] + B(7, 0) * 4, 4); break;
		case 20: r[B(10, 8)] = ((pc + 4) & ~3u) + B(7, 0) * 4; break; case 21: r[B(10, 8)] = r[13] + B(7, 0) * 4; break;
		case 22: case 23:
			switch (B(11, 8)) {
			case 0: if (op & 128) { r[13] -= B(6, 0) * 4; if (r[13] < lowsp) lowsp = r[13]; } else r[13] += B(6, 0) * 4; break;
			case 2: switch (B(7, 6)) { case 0: r[d] = (uint32_t)(int16_t)r[n]; break; case 1: r[d] = (uint32_t)(int8_t)r[n]; break; case 2: r[d] = r[n] & 0xffff; break; case 3: r[d] = r[n] & 255; break; } break;
			case 4: case 5: { uint32_t l = (op & 255) | (op & 256) << 6; int c = __builtin_popcount(l); r[13] -= 4u * (uint32_t)c; a = r[13]; for (int i = 0; i < 15; i++) if (l >> i & 1) { wr(a, r[i], 4); a += 4; } cyc += (uint64_t)c; if (r[13] < lowsp) lowsp = r[13]; break; }
			case 6: primask = op >> 4 & 1; if (!primask) next_ev = cyc; break;
			case 10: switch (B(7, 6)) { case 0: r[d] = __builtin_bswap32(r[n]); break; case 1: r[d] = (r[n] >> 8 & 0xff00ff) | (r[n] & 0xff00ff) << 8; break; case 3: r[d] = (uint32_t)(int16_t)__builtin_bswap16((uint16_t)r[n]); break; } break;
			case 12: case 13: { a = r[13]; for (int i = 0; i < 8; i++) if (op >> i & 1) { r[i] = rd(a, 4); a += 4; cyc++; } if (op & 256) { uint32_t t = rd(a, 4); a += 4; r[13] = a; cyc += 3; bx(t); } else r[13] = a; break; }
			case 15: break;
			default: die("instruction %04lx", op); } break;
		case 24: { uint32_t p = B(10, 8); a = r[p]; for (int i = 0; i < 8; i++) if (op >> i & 1) { wr(a, r[i], 4); a += 4; cyc++; } r[p] = a; break; }
		case 25: { uint32_t p = B(10, 8); a = r[p]; for (int i = 0; i < 8; i++) if (op >> i & 1) { r[i] = rd(a, 4); a += 4; cyc++; } if (!(op >> p & 1)) r[p] = a; break; }
		case 26: case 27: if (B(11, 8) >= 14) die("instruction %04lx", op); if (cond((int)B(11, 8))) { r[15] = pc + 4 + (uint32_t)((int32_t)(int8_t)(op & 255) * 2); cyc++; } break;
		case 28: r[15] = pc + 4 + (uint32_t)((int32_t)(op << 21) >> 20); cyc++; break;
		case 30: { uint32_t o2 = *(uint16_t *)(rom + pc + 2 - 0x08000000);
			if ((o2 & 0xd000) == 0xd000) { uint32_t S = op >> 10 & 1, i1 = !((o2 >> 13 & 1) ^ S), i2 = !((o2 >> 11 & 1) ^ S); int32_t o = (int32_t)((S << 24 | i1 << 23 | i2 << 22 | (op & 1023) << 12 | (o2 & 2047) << 1) << 7) >> 7; r[14] = (pc + 4) | 1; r[15] = pc + 4 + (uint32_t)o; cyc += 2; }
			else { r[15] = pc + 4; cyc += 2; if (op != 0xf3bf) die("instruction %04lx", op); } break; }
		default: die("instruction %04lx", op);
		}
	}
}
static void bye(void)
{
#ifdef PROFILE
	FILE *h = fopen("build/profile.txt", "w"); for (int i = 0; i < 16384; i++) if (hot[i]) fprintf(h, "%x %llu\n", 0x08000000 + i * 2, (unsigned long long)hot[i]); fclose(h);
#endif
	if (quiet) return;
	fprintf(stderr, "\nSIM: %.1f s of chip time, %llu million instructions, %.2f clocks each, %llu resets, %d rules broken\n", cyc / (double)HZ, (unsigned long long)(instret / 1000000), (double)cyc / (double)instret, (unsigned long long)resets, warned);
	fprintf(stderr, "SIM: RAM selected for %.2f us at most, %.1f MB read, %.1f MB written. SPI busy %.1f s. Lost serial characters: %llu. Lowest stack %08x\n", (double)P.longest * 1e6 / (double)HZ, P.rd / 1e6, P.wr / 1e6, (double)spibits * 2 / (double)HZ, (unsigned long long)rxlost, lowsp);
}
static void quit(int x) { exit(0); }
static void now(int x) { fprintf(stderr, "NOW %.3f\n", cyc / (double)HZ); }
int main(int c, char **v)
{
	signal(SIGTERM, quit); signal(SIGUSR1, now); signal(SIGINT, quit);
	int i = 1, pty = 0; setvbuf(stderr, 0, _IONBF, 0);
	for (; i < c && v[i][0] == '-'; i++) { if (v[i][1] == 'p') pty = 1; if (v[i][1] == 'q') quiet = 1; if (v[i][1] == 's') { char *o = v[++i]; o_ramdead |= !strcmp(o, "ramdead"); o_noflash |= !strcmp(o, "noflash"); o_ramslow |= !strcmp(o, "ramslow"); o_noise |= !strcmp(o, "noise"); o_dirty |= !strcmp(o, "badpage"); if (!strcmp(o, "noflashboard")) { o_noflash = 1; ram_cs = 15; } if (!strncmp(o, "cut=", 4)) o_cut = (uint64_t)(atof(o + 4) * (double)HZ); } }
	FILE *f = fopen(v[i], "rb"); if (!f) return 1; memset(rom, 0xff, sizeof rom); size_t n = fread(rom, 1, sizeof rom, f); fclose(f);
	norfile = v[i + 1]; memset(nor, 0xff, sizeof nor); if ((f = fopen(norfile, "rb"))) { n = fread(nor, 1, sizeof nor, f); fclose(f); }
	for (uint32_t k = 0; k < sizeof psr; k++) psr[k] = (uint8_t)(rand() >> 7); for (uint32_t k = 0; k < sizeof sram; k++) sram[k] = (uint8_t)rand();
	if (pty) { int s; char nm[128]; struct termios t; openpty(&fdi, &s, nm, 0, 0); tcgetattr(s, &t); cfmakeraw(&t); tcsetattr(s, TCSANOW, &t); fdo = fdi; fprintf(stderr, "PORT %s\n", nm); }
	else { struct termios t; if (!tcgetattr(0, &t)) { t.c_lflag &= ~(tcflag_t)(ICANON | ECHO); tcsetattr(0, TCSANOW, &t); } }
	fcntl(fdi, F_SETFL, fcntl(fdi, F_GETFL) | O_NONBLOCK);
	atexit(bye); boot(); run();
	if ((f = fopen(norfile, "wb"))) { fwrite(nor, 1, sizeof nor, f); fclose(f); }
	return 0;
}
