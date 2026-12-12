// OpenDSi GBA runner on the DSi. Clean-room code.
#ifndef ODSI_GBA_RUN_H
#define ODSI_GBA_RUN_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t frames;
    unsigned long long instructions;
    uint32_t real_ms;
    uint32_t fps_x10;
    int stop;
    uint32_t stop_pc;
    uint32_t page_misses;
    uint32_t state_crc;         // same checksum as GBA_RUN_END / the Mac probe
    uint32_t min_fps_x10;       // slowest 60-frame window (from frame 120)
    uint32_t fast;              // fast mode run
    uint32_t cpu_x10;           // fast mode: mean emulated CPU share in the measure window, x10 % (exact: 1000)
    uint32_t over;              // fast mode: frames over one DSi frame time
    uint32_t want_x10;          // v148j fast mode: mean CPU share the governor asked for, x10 % (vs cpu_x10 = given)
    uint32_t busy_pct;          // v148j: mean frame work time, % of one DSi frame
    uint32_t ft_hist[9], ft_max;  // fast mode: frame work time histogram (% of a DSi frame, see gba_run.c gov_hist), max %
    uint32_t stack_used;        // DTCM stack bytes used by the run (watermark)
    uint32_t why[7];            // fast mode, line ends: halt, IRQ mode, IRQ stack, System-mode handler, stalled, stall pending or DMA, scratch SP
    char reason[48];
} gba_run_result_t;

// Runs the GBA core for max_frames frames, no input (test runs; B stops).
// Returns true when the frame limit was reached without a fault.
extern char gba_state_file[128];
extern uint32_t gba_measure_from;   // autorun MEASURE n     // savestate for the next run ("": none)
bool gba_run_probe(const char *path, uint32_t max_frames, int save_type, gba_run_result_t *out);

// Plays a game: DS buttons -> GBA buttons, <rom>.sav loaded and written back
// when the game saves, speed limited to the GBA's 59.73 fps.
// Exit: hold L + R + START + SELECT.
bool gba_play(const char *path, int save_type, uint32_t max_frames, gba_run_result_t *out);  // max 0xFFFFFFFF = endless
extern const char *gba_key_script;   // autorun KEYS: scripted buttons (benchmarks)
extern bool gba_no_save;
extern bool gba_fast;               // fast mode (settings.cfg): CPU throttle keeps the DSi frame rate
extern bool gba_cart_rtc;           // from the analysis: the game has a cartridge clock
extern bool gba_memhash;
extern uint32_t gba_mh_lo, gba_mh_hi;
extern uint32_t gba_iwdump;
extern uint32_t gba_tr_lo, gba_tr_hi;
extern uint32_t gba_iprof_lo, gba_iprof_hi;   // DEV: interpreted-pc histogram window   // DEV: trace window           // DEV: dump IWRAM at this frame   // DEV: per-region hashes per frame in [lo, hi]             // DEV: state hash every 60 frames             // DEV: play mode without .sav load/write
extern const char *gba_shot_frames;  // DEV: screenshot frames ",600,1200,"

#endif
