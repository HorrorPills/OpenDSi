// Development tool: built only with make DEV=1 (ODSI_DEV).
#ifdef ODSI_DEV
// OpenDSi: native-execution feasibility test (JIT_POC). Clean-room code.
// Translates a small GBA Thumb loop into ARM9 code and runs it natively.
// GBA r0-r7 live in host r4-r11; GBA NZCV live in the host CPSR (the ARM9
// computes the same flags as the ARM7TDMI). IWRAM loads/stores use an
// inline path. The result (registers, IWRAM) is compared with the
// interpreter on the same program. This is a measurement, not the core.
#include <nds.h>
#include <stdlib.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "crash.h"
#include "telemetry.h"

#define H(r) ((u32)(r) + 4)           // GBA r0-r7 -> host r4-r11

static u32 *code_buf;                   // heap, only while JIT_POC runs
static int n_code;

static void emit(u32 w) { code_buf[n_code++] = w; }

// Host registers: r0-r3 scratch, r12 = IWRAM base (host address), lr = budget
// counter (iterations left).
// IWRAM word access, flags kept: mrs r3,cpsr; add r0,Hb,#off; bic r0,r0,#0xFF000000;
// bic r0,r0,#0x00FF0000; bic r0,r0,#0x8000 (keep 15 bits); bic r0,r0,#3; ldr/str Hd,[r12,r0]; msr cpsr_f,r3
static void emit_iwram_word(bool load, u32 hd, u32 hb, u32 off)
{
    emit(0xE10F3000);                                   // mrs r3, cpsr
    emit(0xE2800000 | (hb << 16) | (0 << 12) | off);    // add r0, Hb, #off
    emit(0xE3C004FF);                                   // bic r0, r0, #0xFF000000
    emit(0xE3C008FF);                                   // bic r0, r0, #0x00FF0000
    emit(0xE3C00902);                                   // bic r0, r0, #0x00008000
    emit(0xE3C00003);                                   // bic r0, r0, #3
    if (load) emit(0xE79C0000 | (hd << 12));            // ldr Hd, [r12, r0]
    else      emit(0xE78C0000 | (hd << 12));            // str Hd, [r12, r0]
    emit(0xE128F003);                                   // msr cpsr_f, r3
}

// Translate the loop body (Thumb ops at pc..) until the backward branch.
// Supported: MOV/ADD/SUB/CMP imm8, ADD/SUB reg, LSL/LSR/ASR imm, EOR/AND/ORR
// reg, LDR/STR imm (IWRAM only), B backward (loop end).
static bool translate(const u16 *ops, int n_ops, int *insn_per_pass)
{
    n_code = 0;
    // Prologue: push host regs, load GBA r0-r7 from g->r, iwram base, budget, flags.
    emit(0xE92D4FF0);                                   // push {r4-r11, lr}
    emit(0xE1A0C001);                                   // mov r12, r1 (iwram)
    emit(0xE1A0E002);                                   // mov lr, r2 (passes)
    emit(0xE8900FF0);                                   // ldm r0, {r4-r11}
    emit(0xE5903040);                                   // ldr r3, [r0, #64] (cpsr)
    emit(0xE52D0004);                                   // push {r0}
    emit(0xE128F003);                                   // msr cpsr_f, r3
    int loop_start = n_code;
    for (int i = 0; i < n_ops; i++) {
        u16 op = ops[i];
        u32 rd = op & 7, rs = (op >> 3) & 7;
        switch (op >> 11) {
        case 0x00: emit(0xE1B00000 | (H(rd) << 12) | (((op >> 6) & 31) << 7) | (0 << 5) | H(rs)); break; // LSLS
        case 0x01: emit(0xE1B00000 | (H(rd) << 12) | (((op >> 6) & 31) << 7) | (1 << 5) | H(rs)); break; // LSRS
        case 0x02: emit(0xE1B00000 | (H(rd) << 12) | (((op >> 6) & 31) << 7) | (2 << 5) | H(rs)); break; // ASRS
        case 0x03: {
            u32 rn = (op >> 6) & 7;
            bool imm = op & (1 << 10), sub = op & (1 << 9);
            u32 base = sub ? 0xE0500000 : 0xE0900000;   // SUBS/ADDS reg
            if (imm) emit((base | 0x02000000) | (H(rs) << 16) | (H(rd) << 12) | rn);
            else emit(base | (H(rs) << 16) | (H(rd) << 12) | H(rn));
            break;
        }
        case 0x04: emit(0xE3B00000 | (H((op >> 8) & 7) << 12) | (op & 0xFF)); break;                  // MOVS imm
        case 0x05: emit(0xE3500000 | (H((op >> 8) & 7) << 16) | (op & 0xFF)); break;                  // CMP imm
        case 0x06: emit(0xE2900000 | (H((op >> 8) & 7) << 16) | (H((op >> 8) & 7) << 12) | (op & 0xFF)); break; // ADDS imm
        case 0x07: emit(0xE2500000 | (H((op >> 8) & 7) << 16) | (H((op >> 8) & 7) << 12) | (op & 0xFF)); break; // SUBS imm
        case 0x08:
            if ((op >> 6) == 0x101) { emit(0xE0300000 | (H(rd) << 16) | (H(rd) << 12) | H(rs)); break; } // EORS
            if ((op >> 6) == 0x100) { emit(0xE0100000 | (H(rd) << 16) | (H(rd) << 12) | H(rs)); break; } // ANDS
            if ((op >> 6) == 0x10C) { emit(0xE1900000 | (H(rd) << 16) | (H(rd) << 12) | H(rs)); break; } // ORRS
            return false;
        case 0x0C: emit_iwram_word(false, H(rd), H(rs), ((op >> 6) & 31) * 4); break;                 // STR imm
        case 0x0D: emit_iwram_word(true, H(rd), H(rs), ((op >> 6) & 31) * 4); break;                  // LDR imm
        case 0x1C:                                                                                    // B (loop end)
            // Budget: lr = passes left. Keep GBA flags: mrs/subs/msr.
            emit(0xE10F3000);                           // mrs r3, cpsr
            emit(0xE25EE001);                           // subs lr, lr, #1
            emit(0x0A000001);                           // beq +1 (exit, skip msr+b)
            emit(0xE128F003);                           // msr cpsr_f, r3
            {
                int here = n_code;
                int off = loop_start - (here + 2);
                emit(0xEA000000 | ((u32)off & 0x00FFFFFF));          // b loop_start
            }
            // Exit: restore flags, store GBA regs back.
            emit(0xE128F003);                           // msr cpsr_f, r3
            emit(0xE49D0004);                           // pop {r0}
            emit(0xE8800FF0);                           // stm r0, {r4-r11}
            emit(0xE10F3000);                           // mrs r3, cpsr
            emit(0xE5902040);                           // ldr r2, [r0, #64]
            emit(0xE3C2220F);                           // bic r2, r2, #0xF0000000
            emit(0xE203320F);                           // and r3, r3, #0xF0000000
            emit(0xE1822003);                           // orr r2, r2, r3
            emit(0xE5802040);                           // str r2, [r0, #64]
            emit(0xE8BD8FF0);                           // pop {r4-r11, pc}
            *insn_per_pass = i + 1;
            DC_FlushRange(code_buf, sizeof(code_buf));
            IC_InvalidateRange(code_buf, sizeof(code_buf));
            return true;
        default:
            return false;
        }
    }
    return false;
}

typedef void (*native_fn)(gba_t *g, u8 *iwram, u32 passes);

void gba_jit_poc(void)
{
    // Same program as CORE_BENCH (Thumb): adds r0,#1 ; adds r1,r1,r0 ;
    // lsls r2,r1,#3 ; eors r3,r2 ; ldr r4,[r5,#0] ; str r3,[r5,#4] ; b loop
    static const u16 prog[] = { 0x3001, 0x1809, 0x00CA, 0x4053, 0x682C, 0x606B, 0xE7F8 };
    int ipp = 0;
    code_buf = aligned_alloc(32, 256 * 4);
    gba_t *pair = malloc(2 * sizeof(gba_t));             // heap (was 2 x 5.8 KB static)
    if (!code_buf || !pair) { free(code_buf); free(pair); code_buf = NULL; return; }
    if (!translate(prog, 7, &ipp)) { TRAPLOG("JIT_POC", "translate_failed=1"); free(code_buf); free(pair); code_buf = NULL; return; }
    TRAPLOG("JIT_POC", "host_words=%d gba_insn_per_pass=%d", n_code, ipp);

    const u32 passes = 1000000 / 7;
    for (int k = 0; k < 2; k++) {
        gba_t *g = &pair[k];
        memset(g, 0, sizeof(*g));
        if (!gba_mem_alloc(g)) { TRAPLOG("JIT_POC", "alloc_failed=1"); return; }
        gba_reset(g);
        memcpy(g->iwram, prog, sizeof(prog));
        g->r[5] = 0x03001000;
        g->r[15] = 0x03000000;
        g->cpsr |= F_T;
        u32 t0 = cpuGetTiming();
        if (k == 0) {
            gba_run(g, 0xFFFFFFFF, (u64)passes * 7);
        } else {
            // Indirect call (blx reg): a direct bl from Thumb to a data
            // symbol stays in Thumb state (measured: undefined instruction).
            native_fn f = (native_fn)(uintptr_t)code_buf;
            asm volatile("" : "+r"(f));
            f(g, g->iwram, passes);
        }
        u32 dt = cpuGetTiming() - t0;
        crash_main_beat++;
        u32 us = (u32)((u64)dt * 1000000ull / BUS_CLOCK);
        u32 h = 0;
        for (int i = 0; i < 8; i++) h = h * 31 + g->r[i];
        h = h * 31 + (g->cpsr & 0xF0000000);
        h = h * 31 + *(u32 *)&g->iwram[0x1004];
        TRAPLOG("JIT_POC", "mode=%s gba_insn=%lu us=%lu arm9_cycles_per_insn_x10=%lu "
                "r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx nzcv=%lx iw1004=%08lx hash=%08lx",
                k ? "native" : "interpreter", (unsigned long)(passes * 7), (unsigned long)us,
                (unsigned long)((u64)us * 1340 / (passes * 7)),
                (unsigned long)g->r[0], (unsigned long)g->r[1], (unsigned long)g->r[2],
                (unsigned long)g->r[3], (unsigned long)g->r[4], (unsigned long)(g->cpsr >> 28),
                (unsigned long)*(u32 *)&g->iwram[0x1004], (unsigned long)h);
        gba_mem_free(g);
    }
    free(code_buf);
    free(pair);
    code_buf = NULL;
}

#endif // ODSI_DEV
