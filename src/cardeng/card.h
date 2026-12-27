// OpenDSi: DS card games from the SD card: memory plan and mailbox of the two card engines. Clean-room code (GBATEK, TMIO notes of the BlocksDS SDK header).
// All addresses are above the 4 MB that a DS game knows. ARM7: no cache. ARM9: through the cache (MPU region 1), so each side has its own 32-byte lines.
#ifndef CARD_H
#define CARD_H
#include <stdint.h>
#define CARD_SAVE    0x02F00000u           // save chip image, 512 KB
#define CARD_SAVE_1M 0x02E80000u           // T269: a 1 MB chip: the image starts here (the last 16 slots of the ROM cache)
#define CARD_SLOTS_1M (CARD_SLOTS - 16u)
#define CARD_ENG9    0x02F90000u
#define CARD_W9      0x02F98000u           // tables of the ARM9 engine, 32 KB (not in the image; the loader clears them)
#define CARD_ENG7    0x03700000u           // runs here: new shared WRAM, bank C0, seen by the ARM7 only. In main RAM each wake-up of the ARM7 took RAM time from the ARM9.
#define CARD_ENG7_LD 0x02FA0000u           // the loader puts it here; the start stub (boot7.s) copies it
#define CARD_ENG7_N  0x4000u
#define CARD_SH      0x02FB0000u
#define CARD_BOOT    0x02FB7C00u           // 1 KB for 02000800h at the restart: Unlaunch starts OpenDSi again (ui_setup.h restart_block)
#define CARD_MAP     0x02FB8000u           // uint16_t [16384]: ROM block (32 KB) -> slot + 1; 512 MB, up to CARD_TRACE
#define CARD_BLKS    16384u
#define CARD_SLOTS_A 120u                  // 02400000h-027BFFFFh
#define CARD_SLOTS_B 224u                  // 02800000h-02EFFFFFh
#define CARD_SLOTS   (CARD_SLOTS_A + CARD_SLOTS_B)
#define CARD_BLK     0x8000u
#define CARD_SLOT(k) ((k) < CARD_SLOTS_A ? 0x02400000u + (k) * CARD_BLK : 0x02800000u + ((k) - CARD_SLOTS_A) * CARD_BLK)
#define CARD_EXT_MAX 1024u
typedef struct { uint32_t file, disk, n; } cardext_t;                 // file sector, card sector, sectors
typedef struct {
    volatile uint32_t req, sector, dst, count, vbl9, p0[3];            // ARM9 writes: request number, first file sector, address, sectors (| first SD command << 8 | the others << 16); test: its interrupts
    volatile uint32_t cur, prog, errs, polls, p1[4];                          // ARM7 writes: request in work, its sectors ready, SD errors
    uint32_t stream, sdhc, rom_exts, sav_exts, sav_sectors, test, p2[2];     // the loader writes; test: VBlanks until the picture and the restart (0: a normal start)
    volatile uint32_t sv_width, sv_page, sv_cmds, sv_flush, vbl7, shot, p3[2];     // ARM7: what the save chip emulation saw (log, tests)
    uint32_t k9, k9_off, k9_size, k9_n, k7, k7_off, k7_size, kslots;         // the loader writes: the patched program, kept for the game's own soft reset (address, ROM offset, size in the ROM, real size), and the slots it takes from 02800000h on
    cardext_t sav[64], rom[CARD_EXT_MAX];
    uint32_t log_exts, box, sv_at, sv_mask, slots, pad[3]; cardext_t log[8];                       // the loader writes: the player's run is recorded into this file (0: no record)
    volatile uint32_t fin, p4[7];                                            // ARM7 writes: how many sectors of the request before "cur" were read
} cardsh_t;
// The note about a crash or a freeze of the game (T253): one sector of /OpenDSi/logs/NDSBOX.BIN (SH->box: its place on the card, 0: none). The loader fills it, the ARM7
// writes it to the card only when something is wrong, OpenDSi reads it at its next start (nds_loader.c nds_box_read).
#define CARD_BOX 0x02FB7A00u
typedef struct {
    uint32_t magic, state, kind, pc, vbl7, vbl9, ie7, ie9, cur, req, errs, found, free7[20];   // state 1: the game runs, 2: see kind; the ARM7 writes. free7: IF + IME << 31, program counter of the ARM7, last file sector, IPCFIFOCNT; [8]: SDK version (the loader)
    volatile uint32_t mark9, r[12], sp, lr, bios[4], pad9[13];                         // the ARM9 writes (its crash handler); bios: control register, spsr, r12, lr of the exception
    uint32_t stack[24], pad8[36];                                      // the ARM9 writes: words above the stack pointer that are addresses in the game program
    char ver[16];
} cardbox_t;
#define BOX ((cardbox_t *)CARD_BOX)
#define BOX_MAGIC 0x31584F42u
#define BOX_WHITE 0x32584F42u              // mark9: blank screens (the game goes on)
enum { BOX_ARM7 = 1, BOX_ARM9 = 2, BOX_STILL = 3, BOX_CARD = 4, BOX_BLANK = 5 };                    // crash of the ARM7 program, of the ARM9 program; the ARM9 takes no picture interrupts any more; the same card request for 10 s; both screens blank for 20 s
_Static_assert(sizeof(cardbox_t) == 512, "CARD_BOX");
_Static_assert(sizeof(cardsh_t) <= CARD_BOX - CARD_SH, "CARD_BOX");
#define SH ((cardsh_t *)CARD_SH)
#define CARD_TRACE   0x02FC0000u           // test: {file sector, start time, end time, -} per request (time: VBlanks * 263 + line), 2048 entries
#define CARD_SPILOG  0x02FC8000u           // test: {bytes sent, bytes read, width, first 8 bytes} per save chip command, 2048 entries of 16 bytes
#define CARD_SHOT    0x02D00000u           // test: what the ARM9 saw (eng9.c shot)
#define CARD_SHOT_N  0x60000u
#define CARD_REC9    CARD_TRACE             // a recorded player's run: 16 bytes per picture from each CPU, the last 2048 pictures
#define CARD_REC7    CARD_SPILOG
#define CARD_REC_N   2048u
#define CARD_REC_FILE (512u + 0x10000u)
#define CARD_TEST_FILE (512u + 0x8000u + CARD_SHOT_N)
#endif
