// OpenDSi stress ROM: Thumb division helpers (own code). They replace the
// ARM routines of this toolchain's libgcc: games built by decomp toolchains
// and CFRU divide in Thumb code (agbcc's libgcc) or with the BIOS Div call,
// and run almost no ARM code from ROM (measured: 0-1.6 % of instructions).
#include <stdint.h>
typedef uint32_t u32; typedef int32_t s32; typedef uint64_t u64;

static u64 udivmod(u32 n, u32 d)
{
    u32 q = 0, bit = 1;
    if (d == 0) return 0;
    while (d < n && !(d & 0x80000000u)) { d <<= 1; bit <<= 1; }
    while (bit) {
        if (n >= d) { n -= d; q |= bit; }
        d >>= 1; bit >>= 1;
    }
    return q | (u64)n << 32;
}

u64 __aeabi_uidivmod(u32 n, u32 d) { return udivmod(n, d); }
u32 __aeabi_uidiv(u32 n, u32 d) { return (u32)udivmod(n, d); }
u64 __aeabi_idivmod(s32 n, s32 d)
{
    u32 an = n < 0 ? -(u32)n : (u32)n, ad = d < 0 ? -(u32)d : (u32)d;
    u64 v = udivmod(an, ad);
    u32 q = (u32)v, r = (u32)(v >> 32);
    if ((n < 0) != (d < 0)) q = -q;
    if (n < 0) r = -r;
    return q | (u64)r << 32;
}
s32 __aeabi_idiv(s32 n, s32 d) { return (s32)(u32)__aeabi_idivmod(n, d); }
