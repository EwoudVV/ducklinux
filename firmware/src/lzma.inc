// lzma unpacker, only for lc=0 lp=0 pb=2. uses the SPI RAM for everything
#define PB 0x700000u                       // the probabilities go here
enum { IsMatch = 0, IsRep = 192, IsRepG0 = 204, IsRepG1 = 216, IsRepG2 = 228, IsRep0Long = 240, PosSlot = 432, SpecPos = 688, Align = 802, LenC = 818, RepLenC = 1332, Lit = 1846, NPROB = 2614 };
static uint32_t rng, code;
static void norm(void) { if (rng < (1u << 24)) { rng <<= 8; code = code << 8 | gb(); } }
static uint32_t bit(uint32_t p)
{
	uint32_t a = PB + p * 2, v = ld2(a), b; norm(); b = (rng >> 11) * v;
	if (code < b) { rng = b; st2(a, v + ((2048 - v) >> 5)); return 0; }
	rng -= b; code -= b; st2(a, v - (v >> 5)); return 1;
}
static uint32_t tree(uint32_t p, uint32_t n) { uint32_t m = 1; for (uint32_t i = 0; i < n; i++) m = m << 1 | bit(p + m); return m - (1u << n); }
static uint32_t rtree(uint32_t p, uint32_t n) { uint32_t m = 1, r = 0; for (uint32_t i = 0; i < n; i++) { uint32_t b = bit(p + m); m = m << 1 | b; r |= b << i; } return r; }
static uint32_t lenc(uint32_t p, uint32_t ps)
{
	if (!bit(p)) return tree(p + 2 + (ps << 3), 3);
	if (!bit(p + 1)) return 8 + tree(p + 130 + (ps << 3), 3);
	return 16 + tree(p + 258, 8);
}
int vm_unlzma(uint32_t src, uint32_t olen)
{
	uint32_t o = 0, st = 0, r0 = 0, r1 = 0, r2 = 0, r3 = 0;
	in_a = src; in_i = 32; rng = 0xffffffffu; code = 0;
	for (uint32_t i = 0; i < NPROB; i++) st2(PB + i * 2, 1024);
	for (int i = 0; i < 5; i++) code = code << 8 | gb();
	while (o < olen) {
		uint32_t ps = o & 3, len;
		if (!bit(IsMatch + (st << 4) + ps)) {
			uint32_t s = 1;
			if (st >= 7) {
				uint32_t mb = ld1(o - r0 - 1);
				do { uint32_t m = (mb >> 7) & 1, b; mb <<= 1; b = bit(Lit + ((1 + m) << 8) + s); s = s << 1 | b; if (m != b) break; } while (s < 256);
			}
			while (s < 256) s = s << 1 | bit(Lit + s);
			st1(o++, s); st = st < 4 ? 0 : st < 10 ? st - 3 : st - 6;
			continue;
		}
		if (bit(IsRep + st)) {
			if (!bit(IsRepG0 + st)) {
				if (!bit(IsRep0Long + (st << 4) + ps)) { st = st < 7 ? 9 : 11; st1(o, ld1(o - r0 - 1)); o++; continue; }
			} else {
				uint32_t d;
				if (!bit(IsRepG1 + st)) d = r1;
				else { if (!bit(IsRepG2 + st)) d = r2; else { d = r3; r3 = r2; } r2 = r1; }
				r1 = r0; r0 = d;
			}
			len = lenc(RepLenC, ps); st = st < 7 ? 8 : 11;
		} else {
			r3 = r2; r2 = r1; r1 = r0;
			len = lenc(LenC, ps); st = st < 7 ? 7 : 10;
			uint32_t sl = tree(PosSlot + ((len < 3 ? len : 3) << 6), 6);
			if (sl < 4) r0 = sl;
			else {
				uint32_t n = (sl >> 1) - 1; r0 = (2 | (sl & 1)) << n;
				if (sl < 14) r0 += rtree(SpecPos + r0 - sl - 1, n);
				else {
					uint32_t x = 0; for (uint32_t i = 0; i < n - 4; i++) { norm(); rng >>= 1; uint32_t t = code >= rng; if (t) code -= rng; x = x << 1 | t; }
					r0 += x << 4; r0 += rtree(Align, 4);
				}
			}
			if (r0 == 0xffffffffu) break;
		}
		if (r0 >= o) return -1;
		len += 2;
		while (len-- && o < olen) { st1(o, ld1(o - r0 - 1)); o++; }
	}
	return o == olen ? 0 : -2;
}
