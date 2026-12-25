// SPDX-License-Identifier: Zlib
// SPDX-FileNotice: Modified from the original version (https://github.com/profi200/dsi_sdmmc)
//
// Copyright (C) 2023 profi200
//
// ALTERED for OpenDSi (T210), it replaces the library's object of the same name:
// - the interrupt handlers acknowledge only the events they have read (the original cleared all: an event that came between its read
//   and its write was lost, and the wait for it had no end);
// - every wait has an end: the controller is idle for SD_IDLE frames and the event has not come (it was lost), or the transfer runs much
//   longer than its size allows; then the command fails;
// - sector reads and writes of the SD card are repeated after an error (linker option --wrap in Makefile.arm7).

#include <stdatomic.h>
#include <nds.h>
#include <nds/fifomessages.h>
#include <nds/arm7/sdmmc.h>
#include <nds/arm7/tmio.h>
#include <stdio.h>
#include "../../common/odsi_shared.h"


// Using atomic load/store produces better code than volatile
// but still ensures that the status is always read from memory.
#define GET_STATUS(ptr)       atomic_load_explicit((ptr), memory_order_relaxed)
#define SET_STATUS(ptr, val)  atomic_store_explicit((ptr), (val), memory_order_relaxed)

// ARM7 timer clock = controller clock = CPU clock.
// swiDelay() doesn't seem to be cycle accurate meaning
// one cycle is 4 (?) CPU cycles.
#define INIT_DELAY_FUNC()  swiDelay(TMIO_CLK2DIV(400000u) * 74 / 4)


static _Atomic u32 g_status[2] = {0};

// true if the SD card is inserted. Used to detect insertions or removals of the
// SD card and trigger a callback on the ARM9.
static bool g_sd_inserted;

// Counters for the ARM9 (own cache line of the black box page): 104 time limits, 105 last command, 106 its argument, 107 test: lose the
// n-th "data end", 108 repeats that worked, 109 that did not, 110 events that came during an acknowledge (the original lost them),
// 111 longest idle time of a wait that ended well << 16 | longest wait that ended well (frames).
#define SDN(i) (ODSI_BOX[104 + (i)])
#define SD_FRAMES (ODSI_A7DIAG->vbl_n)        // VBlank interrupts: they run also while this code waits
// Never a fixed limit for a whole transfer: a game start reads the ROM with ONE command (10.5 MB = 81 frames on the DSi; a limit of 75
// frames broke every start from power-on, 2026-12-25).
#define SD_IDLE 30u                           // 0.5 s: the controller had begun the command and is idle since then
#define SD_LIMIT(blocks) ((g_again ? 45u : 120u) + (blocks) / 16u)   // 2 s + 0.5 MB/s (a card reads 8 MB/s); a repeat
                                              // 0.75 s: both together stay below the 3 s of the ARM9 watchdog
#define SD_EVENTS (SD_STATUS_RESP_END | SD_STATUS_DATA_END | SD_STATUS_REMOVE | SD_STATUS_INSERT | SD_STATUS_MASK_ERR)
static bool g_stuck;                          // the last failed command was still running
static bool g_again;                          // this is a repeat
static bool g_hard;                           // start the card again: with a reset of the controller

LIBNDS_ALWAYS_INLINE
static inline u8 port2Controller(const u8 portNum)
{
    return portNum / 2;
}

// Read the events, acknowledge exactly these (write 0 = acknowledge, 1 = no change), look again.
static void takeEvents(Tmio *const regs, const u32 c)
{
    for (u32 n = 0; n < 8; n++)
    {
        u32 s = regs->sd_status;
        if (n && !(s & SD_EVENTS))
            break;
        if (n && c == 0)
            SDN(6)++;
        regs->sd_status = ~s | SD_STATUS_CMD_BUSY;
        if (c == 0 && (s & SD_STATUS_DATA_END) && SDN(3) && (--SDN(3) & 0xFFFF) == 0)
        {
            s &= ~SD_STATUS_DATA_END;         // test (autorun SDLOSE n + 65536 * more losses after it)
            SDN(3) = SDN(3) ? SDN(3) - 0xFFFF : 0;
        }
        SET_STATUS(&g_status[c], GET_STATUS(&g_status[c]) | s);
    }
}

static void tmio1Isr(void) // SD/eMMC.
{
    Tmio *const regs = getTmioRegs(0);
    takeEvents(regs, 0);

    // Check if the card detect status has changed. SD_STATUS_INSERT and
    // SD_STATUS_REMOVE are never 1 when this interrupt handler is called, so we
    // need to check the SD_STATUS_DETECT bit manually.
    bool sd_inserted = regs->sd_status & SD_STATUS_DETECT ? true : false;
    if (g_sd_inserted != sd_inserted)
    {
        g_sd_inserted = sd_inserted;
        fifoSendValue32(FIFO_SYSTEM, sd_inserted ? SDMMC_INSERT : SDMMC_REMOVE);
    }
}

static void tmio2Isr(void) // WiFi SDIO.
{
    Tmio *const regs = getTmioRegs(1);
    takeEvents(regs, 1);
}

static void resetController(Tmio *const regs)
{
    // Setup 32 bit FIFO.
    regs->sd_fifo32_cnt   = SD_FIFO32_CLEAR | SD_FIFO32_EN;
    regs->sd_blocklen32   = 512;
    regs->sd_blockcount32 = 1;
    regs->dma_ext_mode    = TMIO_DMA_EXT_DMA_MODE;

    // Reset. Unlike similar controllers no delay is needed.
    // Resets the following regs:
    // REG_SD_STOP, REG_SD_RESP0-7, REG_SD_STATUS1-2, REG_SD_ERR_STATUS1-2,
    // REG_SD_CLK_CTRL, REG_SD_OPTION, REG_SDIO_STATUS.
    regs->soft_rst = TMIO_SOFT_RST_RST;
    regs->soft_rst = TMIO_SOFT_RST_NORST;

    regs->sd_portsel         = SD_PORTSEL_P0;
    regs->sd_blockcount      = 1;
    regs->sd_status_mask     = SD_STATUS_MASK_DEFAULT;
    regs->sd_clk_ctrl        = SD_CLK_DEFAULT;
    regs->sd_blocklen        = 512;
    regs->sd_option          = SD_OPTION_BUS_WIDTH1 | SD_OPTION_UNK14 | SD_OPTION_DEFAULT_TIMINGS;
    regs->ext_cdet_mask      = EXT_CDET_MASK_ALL;
    regs->ext_cdet_dat3_mask = EXT_CDET_DAT3_MASK_ALL;

    // Disable SDIO.
    regs->sdio_mode        = 0;
    regs->sdio_status_mask = SDIO_STATUS_MASK_ALL;
    regs->ext_sdio_irq     = EXT_SDIO_IRQ_MASK_ALL;
}

void TMIO_init(void)
{
    // If we have access to the SCFG registers we need to enable a few things,
    // just in case. This is required because some loaders and emulators don't
    // set the SCFG bits correctly.
    if (REG_SCFG_EXT & SCFG_EXT_SCFG_MBK_REG)
    {
        // TODO: What about SCFG_EXT_I2C?
        REG_SCFG_EXT |= SCFG_EXT_SDMMC | SCFG_EXT_INTERRUPT | SCFG_EXT_AES | SCFG_EXT_DMA;
    }
    else
    {
        // We may have access to what we need, but we don't have access to
        // REG_SCFG_EXT to check it, so we need to keep going. If we don't have
        // access to the hardware, the code will fail later.
    }

    for (u32 i = 0; i < 8; i++)
        SDN(i) = 0;                           // (random after power-on, and word 107 loses events)

    // Save initial state so that no callback is called when IRQs are enabled.
    g_sd_inserted = TMIO_cardDetected();

    // Register ISR and enable IRQs.
    irqSetAUX(IRQ_SDMMC, tmio1Isr);
    irqSetAUX(IRQ_SDIO, tmio2Isr); // Controller 2.
    irqEnableAUX(IRQ_SDMMC | IRQ_SDIO);

    // Reset all controllers.
    for (u32 i = 0; i < 2; i++)
    {
        resetController(getTmioRegs(i));
    }
}

void TMIO_deinit(void)
{
    // Unregister ISR and disable IRQs.
    irqClearAUX(IRQ_SDMMC | IRQ_SDIO);

    // Mask all IRQs.
    for (u32 i = 0; i < 2; i++)
    {
        // 32 bit FIFO IRQs.
        Tmio *const regs = getTmioRegs(i);
        regs->sd_fifo32_cnt = 0; // FIFO and all IRQs disabled/masked.

        // Regular IRQs.
        regs->sd_status_mask = SD_STATUS_MASK_ALL;

        // SDIO IRQs.
        regs->sdio_status_mask = SDIO_STATUS_MASK_ALL;
    }
}

void TMIO_initPort(TmioPort *const port, const u8 portNum)
{
    // Reset port state.
    port->portNum     = portNum;
    port->sd_clk_ctrl = SD_CLK_DEFAULT;
    port->sd_blocklen = 512;
    port->sd_option   = SD_OPTION_BUS_WIDTH1 | SD_OPTION_UNK14 | SD_OPTION_DEFAULT_TIMINGS;
}

// TODO: What if we get rid of setPort() and only use one port per controller?
static void setPort(Tmio *const regs, const TmioPort *const port)
{
    // TODO: Can we somehow prevent all these reg writes each time?
    //       Maybe some kind of dirty flag + active port check?
    regs->sd_portsel    = port->portNum % 2u;
    regs->sd_clk_ctrl   = port->sd_clk_ctrl;
    const u16 blocklen  = port->sd_blocklen;
    regs->sd_blocklen   = blocklen;
    regs->sd_option     = port->sd_option;
    regs->sd_blocklen32 = blocklen;
}

bool TMIO_cardDetected(void)
{
    return getTmioRegs(0)->sd_status & SD_STATUS_DETECT;
}

bool TMIO_cardWritable(void)
{
    return getTmioRegs(0)->sd_status & SD_STATUS_NO_WRPROT;
}

void TMIO_powerupSequence(TmioPort *const port)
{
    port->sd_clk_ctrl = SD_CLK_EN | SD_CLK_DEFAULT;
    setPort(getTmioRegs(port2Controller(port->portNum)), port);
    INIT_DELAY_FUNC();
}

static void getResponse(const Tmio *const regs, TmioPort *const port, const u16 cmd)
{
    // We could check for response type none as well but it's not worth it.
    if ((cmd & CMD_RESP_MASK) != CMD_RESP_R2)
    {
        port->resp[0] = regs->sd_resp[0];
    }
    else // 136 bit R2 responses need special treatment...
    {
        u32 resp[4];
        for (u32 i = 0; i < 4; i++)
            resp[i] = regs->sd_resp[i];

        port->resp[0] = (resp[3] << 8) | (resp[2] >> 24);
        port->resp[1] = (resp[2] << 8) | (resp[1] >> 24);
        port->resp[2] = (resp[1] << 8) | (resp[0] >> 24);
        port->resp[3] = resp[0] << 8; // TODO: Add the missing CRC7 and bit 0?
    }
}

// Note: Using SD_STATUS_DATA_END to detect transfer end doesn't work reliably
//       because SD_STATUS_DATA_END fires before we even read anything from FIFO
//       on single block read transfer.
// One wait. begun: the controller has shown "busy" (an emulator may never do that: then only the long limit counts).
typedef struct { u32 start, idle, limit; bool begun; } Wait;
static void waitNew(Wait *const w) { w->start = w->idle = SD_FRAMES; }
static void waitEnd(const Wait *const w)
{
    const u32 now = SD_FRAMES, i = now - w->idle, d = now - w->start, o = SDN(7);
    if (i > (o >> 16) || d > (o & 0xFFFF))
        SDN(7) = (i > (o >> 16) ? i : o >> 16) << 16 | (d > (o & 0xFFFF) ? d : o & 0xFFFF);
}
// One step. False: the event will not come.
static bool waitStep(Tmio *const regs, Wait *const w)
{
    swiHalt();
    const u32 now = SD_FRAMES, s = regs->sd_status;
    if (s & SD_STATUS_CMD_BUSY)
        w->begun = true;
    if ((s & SD_STATUS_CMD_BUSY) || !(s & SD_STATUS_SD_BUSY))      // the command runs, or the card holds DAT0 low (it writes)
        w->idle = now;
    if (now - w->start < 2)
        return true;
    const int o = enterCriticalSection();     // an event without its interrupt
    if (regs->sd_status & SD_EVENTS)
        takeEvents(regs, regs == getTmioRegs(1));
    leaveCriticalSection(o);
    if (w->begun && now - w->idle >= SD_IDLE)
        return g_stuck = false;               // idle: the event was lost
    g_stuck = w->begun;                       // (matters only after the limit)
    return now - w->start < (w->begun || g_again ? w->limit : w->limit - 45u);   // (never busy: an emulator, or nothing began)
}

static bool doCpuTransfer(Tmio *const regs, const u16 cmd, u8 *buf,
                          _Atomic const u32 *const statusPtr, tmio_callback_t callback_function, Wait *const w)
{
    const u32 blockLen = regs->sd_blocklen;
    u32 blockCount     = regs->sd_blockcount;
    vu32 *const fifo = getTmioFifo(regs);
    if (cmd & CMD_DATA_R)
    {
        while ((GET_STATUS(statusPtr) & SD_STATUS_MASK_ERR) == 0 && blockCount > 0)
        {
            if (regs->sd_fifo32_cnt & SD_FIFO32_FULL) // RX ready.
            {
                if(callback_function)
                {
                    (*callback_function)((u32)fifo, buf, blockLen, true);
                    buf += blockLen;
                }
                else
                {
                    const u8 *const blockEnd = buf + blockLen;
                    if (!(((uintptr_t) buf) & 3))
                    {
                        do
                        {
                            *((u32 *)buf) = *fifo;
                            buf += 4;
                        } while (buf < blockEnd);
                    }
                    else
                    {
                        do
                        {
                            const u32 tmp = *fifo;
                            buf[0] = tmp;
                            buf[1] = tmp >> 8;
                            buf[2] = tmp >> 16;
                            buf[3] = tmp >> 24;
                            buf += 4;
                        } while (buf < blockEnd);
                    }
                }
                blockCount--;
                w->start = SD_FRAMES;
            }
            else if (!waitStep(regs, w))
                return false;
        }
    }
    else
    {
        // TODO: Write first block ahead of time?
        // gbatek Command/Param/Response/Data at bottom of page.
        while ((GET_STATUS(statusPtr) & SD_STATUS_MASK_ERR) == 0 && blockCount > 0)
        {
            if (!(regs->sd_fifo32_cnt & SD_FIFO32_NOT_EMPTY)) // TX request.
            {
                if(callback_function)
                {
                    (*callback_function)((u32)fifo, buf, blockLen, false);
                    buf += blockLen;
                }
                else
                {
                    const u8 *const blockEnd = buf + blockLen;
                    if (!(((uintptr_t) buf) & 3))
                    {
                        do
                        {
                            *fifo = *((u32 *)buf);
                            buf += 4;
                        } while (buf < blockEnd);
                    }
                    else
                    {
                        do
                        {
                            u32 tmp = buf[0];
                            tmp |= (u32)buf[1] << 8;
                            tmp |= (u32)buf[2] << 16;
                            tmp |= (u32)buf[3] << 24;
                            *fifo = tmp;
                            buf += 4;
                        } while (buf < blockEnd);
                    }
                }

                blockCount--;
                w->start = SD_FRAMES;
            }
            else if (!waitStep(regs, w))
                return false;
        }
    }
    return true;
}

static u32 timeLimit(Tmio *const regs, TmioPort *const port, const u16 cmd, const u32 arg)
{
    SDN(0)++; SDN(1) = cmd; SDN(2) = arg;
    if (g_stuck || g_hard)                    // (a lost event is no fault of the card, its transfer is complete: no reset)
        resetController(regs);
    port->resp[0] = 0;
    return SD_STATUS_ERR_CMD_TIMEOUT;
}

u32 TMIO_sendCommand(TmioPort *const port, const u16 cmd, const u32 arg)
{
    const u8 controller = port2Controller(port->portNum);
    Tmio *const regs = getTmioRegs(controller);

    // Clear status before sending another command.
    _Atomic u32 *const statusPtr = &g_status[controller];
    SET_STATUS(statusPtr, 0);

    setPort(regs, port);
    const u16 blocks = port->blocks;
    regs->sd_blockcount = blocks;         // sd_blockcount32 doesn't need to be set.
    regs->sd_stop       = SD_STOP_AUTO_STOP; // Auto STOP_TRANSMISSION (CMD12) on multi-block transfer.
    regs->sd_arg        = arg;

    // We don't need FIFO IRQs when using DMA. buf = NULL means DMA.
    u8 *buf = port->buf;
    u16 f32Cnt = SD_FIFO32_CLEAR | SD_FIFO32_EN;
    if (buf != NULL)
        f32Cnt |= (cmd & CMD_DATA_R ? SD_FIFO32_FULL_IE : SD_FIFO32_NOT_EMPTY_IE);
    regs->sd_fifo32_cnt = f32Cnt;
    regs->sd_cmd        = (blocks > 1 ? CMD_MULTI_DATA | cmd : cmd); // Start.

    // TODO: Benchmark if this order is ideal?
    // Response end comes immediately after the
    // command so we need to check before __wfi().
    // On error response end still fires.
    Wait w = { .limit = !(cmd & CMD_DATA_EN) ? (g_hard ? 30u : SD_LIMIT(0)) : SD_LIMIT(blocks) };
    waitNew(&w);
    while ((GET_STATUS(statusPtr) & SD_STATUS_RESP_END) == 0)
        if (!waitStep(regs, &w))
            return timeLimit(regs, port, cmd, arg);

    getResponse(regs, port, cmd);

    if ((cmd & CMD_DATA_EN) != 0)
    {
        // If we have to transfer data do so now.
        waitNew(&w);
        if (buf != NULL && !doCpuTransfer(regs, cmd, buf, statusPtr, port->callback_function, &w))
            return timeLimit(regs, port, cmd, arg);

        // Wait for data end if needed.
        // On error data end still fires.
        waitNew(&w);
        while ((GET_STATUS(statusPtr) & SD_STATUS_DATA_END) == 0)
            if (!waitStep(regs, &w))
                return timeLimit(regs, port, cmd, arg);
        waitEnd(&w);
    }

    // SD_STATUS_CMD_BUSY is no longer set at this point.

    return GET_STATUS(statusPtr) & SD_STATUS_MASK_ERR;
}

// Sector transfers of the SD card, repeated after an error. The whole request is repeated (sdmmcMsgHandler), NOT SDMMC_readSectors /
// SDMMC_writeSectors: the request sets the DMA channel to the start of the buffer, and the DMA pointer has moved after a try (a repeat below
// it wrote the memory BEHIND the buffer to the card: losetest.py). A sector write has the same result twice.
int __real_sdmmcMsgHandler(int bytes, void *user_data, FifoMessage *msg);
static bool sd_restart(void)
{
    g_hard = true;
    for (const u32 start = SD_FRAMES; !TMIO_cardDetected();)   // after a reset the detection needs a moment
    {
        if (SD_FRAMES - start > 15)
            return false;                     // no card
        swiHalt();
    }
    SDMMC_deinit(SDMMC_DEV_CARD);
    return SDMMC_init(SDMMC_DEV_CARD) == SDMMC_ERR_NONE;
}
int __wrap_sdmmcMsgHandler(int bytes, void *user_data, FifoMessage *msg)
{
    int res = __real_sdmmcMsgHandler(bytes, user_data, msg);
    if (res != SDMMC_ERR_SECT_RW || (msg->type != SDMMC_SD_READ_SECTORS && msg->type != SDMMC_SD_WRITE_SECTORS))
        return res;
    g_again = true;
    if (!g_stuck)
        res = __real_sdmmcMsgHandler(bytes, user_data, msg);    // the same again
    if (res == SDMMC_ERR_SECT_RW && sd_restart())               // then with a new start of the card
        res = __real_sdmmcMsgHandler(bytes, user_data, msg);
    g_again = g_hard = g_stuck = false;
    SDN(res ? 5 : 4)++;
    return res;
}
