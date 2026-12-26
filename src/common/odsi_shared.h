// OpenDSi - shared ARM9/ARM7 definitions. Clean-room code.
#ifndef ODSI_SHARED_H
#define ODSI_SHARED_H

#include <stdint.h>

#ifndef ODSI_VERSION
#define ODSI_VERSION "0.5.5"
#endif

// FIFO channel for OpenDSi commands (ARM9 -> ARM7).
#define ODSI_FIFO           FIFO_USER_01
#define ODSI_CMD_PING       0x01  // ARM7 answers with heartbeat value
#define ODSI_CMD_BOOT       0x02  // ARM7 moves to the VRAM stub and boots
#define ODSI_CMD_CRASHTEST  0x03  // ARM7 executes an undefined instruction
#define ODSI_CMD_SND_START  0x04  // ARM7 starts the two GBA sound streams (mailbox snd_*)
#define ODSI_CMD_SND_STOP   0x05  // ARM7 stops them
#define ODSI_CMD_SND_RATE   0x06  // ARM7 sets both channel timers to mailbox snd_timer
#define ODSI_CMD_PSG        0x07  // ARM7 applies the GBA PSG channel settings (mailbox psg_*)
#define ODSI_CMD_JINGLE     0x08  // ARM7 plays mailbox snd_src[0] once on channel 0 (UI boot jingle)
#define ODSI_CMD_HW_GET     0x09  // ARM7 reads volume / backlight / battery into mailbox hw, sets hw.valid
#define ODSI_CMD_HW_SET     0x0A  // DSi: ARM7 writes mailbox hw.vol (0-31) / hw.bright (0-4) over I2C
#define ODSI_CMD_SND_SET    0x0C  // T199: ARM7 applies mailbox ds[2] (start / settings of each GBA sound stream)
#define ODSI_CMD_RTC_SET    0x0B  // ARM7 writes mailbox rtc (year 0-99, 24 h) to the RTC, resyncs, sets rtc.done

// Mailbox in main RAM. ARM7 has no cache. ARM9 must flush the range.
// DSi mode (16 MB): below DTCM (0x02FF4000). libnds lets the heap grow up to
//   DTCM, so main() caps it here (reduceHeapSize). Address proven on the DSi
//   (a move would need a hardware test: nothing can fix a boot.nds that does
//   not start).
// DS mode (4 MB): the top 64 KB below the system area (0x023FF000).
#define ODSI_MBOX_ADDR_DSI  0x02F80000u
#define ODSI_MBOX_ADDR_DS   0x023F0000u
#define ODSI_MBOX_ADDR      (isDSiMode() ? ODSI_MBOX_ADDR_DSI : ODSI_MBOX_ADDR_DS)
// The boot command line (argv) sits 1 KB above the mailbox.
#define ODSI_ARGV_OFFSET    0x400u
// ARM7 watchdog of the ARM9 (own 32-byte cache line: an ARM9 cache flush of
// it never overwrites words that ARM7 writes). ARM9 copies its main-loop beat
// here from its 4 Hz watchdog IRQ; if the beat stops for ODSI_WD7_S seconds
// while armed, ARM7 restarts the console (I2C reset; Unlaunch starts
// boot.nds again). Covers ARM9 hangs that the ARM9 itself cannot leave (IRQs
// off, nested exceptions: the ARM9 reboot path needs a FIFO message).
#define ODSI_WD7_OFFSET     0x200u
#define ODSI_WD7_MAGIC      0x37445741u  // "AWD7": armed
#define ODSI_WD7_S          60
typedef struct {
    volatile uint32_t armed;       // ODSI_WD7_MAGIC = armed
    volatile uint32_t arm9_beat;   // copy of the ARM9 main-loop beat
    volatile uint32_t pad[6];
} odsi_wd7_t;
#define ODSI_WD7 ((odsi_wd7_t *)(ODSI_MBOX_ADDR + ODSI_WD7_OFFSET))
// Black box (T209): what the ARM9 did last, for a stop that cannot reach CRASH.LOG (a fault in the SD or heap code: the crash
// handler uses the same code). The ARM9 fills it (exceptions, 4 Hz tick), the ARM7 watchdog writes it to ONE sector of the card, that
// of /OpenDSi/logs/BLACKBOX.BIN (512 bytes, made by the ARM9), and only when that sector already holds the marker and its own number.
// Words: 0 magic, 1 sector, 2 ~sector, 3 written (ARM7) | 8 beat, 9 pc, 10 spsr of the last tick, 11 stage, 12 rom (pointers), 13 SD busy,
// 112-119 Wi-Fi driver of the ARM7 (own cache line; the words: third_party/dswifi_ipv4/arm7_safe.patch, sdio.h)
// 14 exceptions | 16-33 first fault r0-r15 cpsr spsr | 34-51 second | 52-75 stack | 80-95 stage, rom text (ARM7) | 96-103 ARM7 markers
#define ODSI_BOX_OFFSET     0x800u
#define ODSI_BOX_MAGIC      0x584F424Fu  // "OBOX"
#define ODSI_BOX ((volatile uint32_t *)(ODSI_MBOX_ADDR + ODSI_BOX_OFFSET))
#define ODSI_WIFI_DIAG      112
#define ODSI_WD7_DEAD       0x44414544u  // odsi_wd7_t.pad[0]: the ARM9 gave up (fault in its fault handler): restart now
#define ODSI_MBOX_MAGIC     0x4953444Fu  // "ODSI"
// ARM7 stage markers (own 32-byte cache line; the ARM7 writes, the ARM9 only
// invalidates and reads). When the ARM7 stops (red bottom screen) the ARM9
// watchdog shows them on the bottom screen: SD and Wi-Fi need the ARM7, so
// the screen is the only way out. 2026-11-30: ARM7 stops at game start.
#define ODSI_A7DIAG_OFFSET  0x1E0u
typedef struct {
    volatile uint32_t vbl;         // VBlank handler: 1 in, 2 input done, 3 Wi-Fi done, 0 out
    volatile uint32_t fifo;        // own FIFO command: 0x100 | cmd inside, cmd after
    volatile uint32_t sd_in;       // libnds SD FIFO handlers: entries
    volatile uint32_t sd_out;      //   and exits (sd_in != sd_out: stopped inside)
    volatile uint32_t sd_last;     // last SD value32 / datamsg byte count (bit 31)
    volatile uint32_t main;        // main loop: 1 before swiWaitForVBlank, 2 after
    volatile uint32_t ime_ie;      // at VBlank: REG_IME << 31 | REG_IE (low bits)
    volatile uint32_t vbl_n;       // VBlank handler count
} odsi_a7diag_t;
#define ODSI_A7DIAG ((odsi_a7diag_t *)(ODSI_MBOX_ADDR + ODSI_A7DIAG_OFFSET))

enum {
    BOOT7_IDLE = 0,
    BOOT7_IN_STUB = 1,   // ARM7 runs from VRAM, IRQs off
    BOOT7_COPIED = 2,    // ARM7 binary is at its destination
    BOOT9_GO = 3,        // ARM9 tells ARM7 to jump
    BOOT7_LEFT = 5,      // card game: ARM7 is about to jump out of VRAM bank C (some instructions left)
    BOOT9_IN_STUB = 4,   // ARM9 runs from ITCM, IRQs off: ARM7 may copy
};

typedef struct {
    uint32_t magic;
    // ARM7 heartbeat (incremented by ARM7 each VBlank).
    volatile uint32_t arm7_heartbeat;
    // ARM7 crash record. ARM7 writes it in its exception handler.
    volatile uint32_t arm7_crash_valid;
    volatile uint32_t arm7_regs[17];   // R0-R15, CPSR
    volatile uint32_t arm7_spsr;
    // Boot handshake.
    volatile uint32_t boot_state;
    uint32_t arm7_src, arm7_dst, arm7_len, arm7_entry;
    uint32_t arm7i_src, arm7i_dst, arm7i_len;
    uint32_t mbk_arm7[3];      // MBK6..MBK8 for ARM7 (0 = keep)
    uint32_t mbk_global[5];    // MBK1..MBK5 (0 = keep)
    uint32_t mbk9;
    uint32_t apply_mbk;        // 1 = apply DSi MBK settings
    uint32_t stub7_errors;
    // GBA Direct Sound streams (ARM9 writes, flushes, then ODSI_CMD_SND_START).
    uint32_t snd_src[2];       // ring buffers: 8-bit signed PCM, looped
    uint32_t snd_words;        // ring length in words
    uint32_t snd_timer;        // DS channel timer value (0x10000 - period)
    uint8_t snd_vol[2], snd_pan[2];
    uint8_t snd_master;        // DS master volume 1-127 (0: full, 127); ARM9 volume.cfg
    volatile uint32_t wd7_fired;   // ARM7 watchdog: set just before its restart (test: CRASH wd7probe)
    // GBA PSG channels 1-4 on DS channels 8, 9 (square), 2 (wave), 3 (noise).
    // Own cache lines: the ARM9 flushes only these (it writes them each frame;
    // a flush of a line shared with words the ARM7 writes would undo those).
    struct { uint8_t on, restart, duty, vol, pan, pad; uint16_t timer; } psg[4] __attribute__((aligned(32)));
    uint32_t psg_wave_src, psg_noise_src[2];   // PCM8: 32 samples; 15-bit and 7-bit noise
    // DSi volume (0-31) and backlight (0-4) of the power management chip (own cache line).
    // batt: bit 6 = read, bits 0-3 = level (DSi: 0/1/3/7/15; DS: 1 = low, 15 = ok), bit 7 = charging
    struct { volatile uint8_t vol, bright, valid, batt; } hw __attribute__((aligned(32)));
    // Internet clock: the ARM9 writes local time here, then ODSI_CMD_RTC_SET (own cache line).
    struct { volatile uint8_t year, month, day, wday, hour, min, sec, done; } rtc __attribute__((aligned(32)));
    // T199: the two GBA Direct Sound streams, each with its own rate, volume and side (own cache line).
    // act: 0 nothing, 1 start (from the ring start), 2 timer / volume / pan of the running channel
    struct { uint16_t timer; uint8_t vol, pan, act, pad[3]; } ds[2] __attribute__((aligned(32)));
} odsi_mbox_t;
// (checked on both CPUs: the mailbox must end before the ARM7 marker line)
_Static_assert(sizeof(odsi_mbox_t) <= ODSI_A7DIAG_OFFSET, "mailbox size");

#define ODSI_MBOX ((odsi_mbox_t *)ODSI_MBOX_ADDR)

#endif
