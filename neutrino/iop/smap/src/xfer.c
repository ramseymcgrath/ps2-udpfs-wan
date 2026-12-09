#include <dmacman.h>
#include <dev9.h>
#include <thbase.h>
#include <thevent.h>
#include <thsemap.h>
#include <smapregs.h>

#include "xfer.h"
#include "main.h"

extern struct SmapDriverData SmapDriverData;
extern u16 g_dma_max_block_size;

static int tx_sema = -1;

/* RX callback state */
static u16 g_current_frame_ptr = 0;
static uint8_t g_hdr_buf[64] __attribute__((aligned(4)));
static uint16_t g_hdr_read_bytes = 0;
static int (*g_rx_callback)(uint16_t len, const uint8_t *hdr, uint16_t hdr_len) = NULL;

/* Frame-relative offset the hardware RX read pointer is at, or RD_UNKNOWN.
 * Reads that continue where the last one ended do not touch RD_PTR: like
 * ps2sdk and OPL, a frame is then read once, front to back. The adapter
 * appears to derive free FIFO space from RD_PTR, so moving it backwards
 * while the FIFO is full can let new frames overwrite unread ones. */
#define RD_UNKNOWN 0xffff
static u16 g_rd_off = RD_UNKNOWN;

/* Thread that holds tx_sema for the frame being received (-1 = none): its
 * own transmits (ARP replies from the RX callback) must not wait on it. */
static int g_rx_tid = -1;

struct smap_rx_stats g_smap_rx_stats;

const struct smap_rx_stats *smap_get_rx_stats(void)
{
    return &g_smap_rx_stats;
}


static void Dev9PreDmaCbHandler(int bcr, int dir)
{
    volatile u8 *smap_regbase;
    u16 SliceCount;

    smap_regbase = SmapDriverData.smap_regbase;
    SliceCount = bcr >> 16;
    if (dir != DMAC_TO_MEM) {
        SMAP_REG16(SMAP_R_TXFIFO_SIZE) = SliceCount;
        SMAP_REG8(SMAP_R_TXFIFO_CTRL) = SMAP_TXFIFO_DMAEN;
    } else {
        SMAP_REG16(SMAP_R_RXFIFO_SIZE) = SliceCount;
        SMAP_REG8(SMAP_R_RXFIFO_CTRL) = SMAP_RXFIFO_DMAEN;
    }
}

static void Dev9PostDmaCbHandler(int bcr, int dir)
{
    volatile u8 *smap_regbase;

    smap_regbase = SmapDriverData.smap_regbase;
    if (dir != DMAC_TO_MEM) {
        while (SMAP_REG8(SMAP_R_TXFIFO_CTRL) & SMAP_TXFIFO_DMAEN) {};
    } else {
        while (SMAP_REG8(SMAP_R_RXFIFO_CTRL) & SMAP_RXFIFO_DMAEN) {};
    }
}

void xfer_init(void)
{
    iop_sema_t sema_info;

    sema_info.attr    = 0;
    sema_info.initial = 1; /* Unlocked.  */
    sema_info.max     = 1;
    tx_sema = CreateSema(&sema_info);

    dev9RegisterPreDmaCb(1, &Dev9PreDmaCbHandler);
    dev9RegisterPostDmaCb(1, &Dev9PostDmaCbHandler);
}

static int SmapDmaTransfer(volatile u8 *smap_regbase, void *buffer, unsigned int size, int direction)
{
    unsigned int NumBlocks;
    int result;

    /*  Non-Sony: the original block size was (32*4 = 128) bytes.
        However, that resulted in slightly lower performance due to the IOP needing to copy more data.    */
    if ((NumBlocks = size >> 6) > 0) {
        if (dev9DmaTransfer(1, buffer, NumBlocks << 16 | 0x10, direction) >= 0) {
            result = NumBlocks << 6;
        } else
            result = 0;
    } else
        result = 0;

    return result;
}

static inline void CopyToFIFO(volatile u8 *smap_regbase, const void *buffer, unsigned int length)
{
    int i, result;

    if ((result = SmapDmaTransfer(smap_regbase, (void *)buffer, length, DMAC_FROM_MEM)) < 0) {
        result = 0;
    }

    for (i = result; i < length; i += 4) {
        SMAP_REG32(SMAP_R_TXFIFO_DATA) = ((u32 *)buffer)[i / 4];
    }
}

int smap_register_rx_callback(int (*cb)(uint16_t len, const uint8_t *hdr, uint16_t hdr_len), uint16_t n_bytes)
{
    g_rx_callback = cb;
    g_hdr_read_bytes = (n_bytes > sizeof(g_hdr_buf)) ? sizeof(g_hdr_buf) : n_bytes;
    return 0;
}

/*
 * Read bytes from the current RX frame (frame-relative offset).
 * Uses DMA (64-byte blocks, as ps2sdk and OPL do) for the bulk, PIO for the
 * rest. Seeks only when the read does not continue the previous one.
 */
void smap_fifo_read(uint16_t offset, void *dst, uint32_t bytes)
{
    volatile u8 *smap_regbase = SmapDriverData.smap_regbase;
    u32 dma_bytes = 0;
    u8 *d = (u8 *)dst;
    u32 i;

    if (offset != g_rd_off) {
        if (g_rd_off != RD_UNKNOWN) {
            if (offset < g_rd_off)
                g_smap_rx_stats.back_seek++;
            else
                g_smap_rx_stats.seek++;
        }
        SMAP_REG16(SMAP_R_RXFIFO_RD_PTR) = g_current_frame_ptr + offset;
    }

    if (bytes >= 64) {
        dma_bytes = bytes & ~63;
        if (dev9DmaTransfer(1, dst, (dma_bytes >> 6) << 16 | 16, DMAC_TO_MEM) < 0) {
            SMAP_REG16(SMAP_R_RXFIFO_RD_PTR) = g_current_frame_ptr + offset;
            dma_bytes = 0;
        }
    }

    /* PIO remaining bytes (u32 chunks, then u16 for trailing 2 bytes) */
    for (i = dma_bytes; i + 4 <= bytes; i += 4)
        *(u32 *)(d + i) = SMAP_REG32(SMAP_R_RXFIFO_DATA);
    if (i + 2 <= bytes) {
        *(u16 *)(d + i) = SMAP_REG16(SMAP_R_RXFIFO_DATA);
        g_rd_off = RD_UNKNOWN; /* a 16-bit read: do not assume the step */
    } else {
        g_rd_off = offset + i;
    }
}

int HandleRxIntr(struct SmapDriverData *SmapDrivPrivData)
{
    USE_SMAP_RX_BD;
    int NumPacketsReceived;
    volatile smap_bd_t *PktBdPtr;
    volatile u8 *smap_regbase;
    u16 ctrl_stat, length, pointer, LengthRounded;

    smap_regbase = SmapDrivPrivData->smap_regbase;

    NumPacketsReceived = 0;

    /*  Non-Sony: Workaround for the hardware BUG whereby the Rx FIFO of the MAL becomes unresponsive or loses frames when under load.
        Check that there are frames to process, before accessing the BD registers. */
    while (1) {
        u8 fcnt = SMAP_REG8(SMAP_R_RXFIFO_FRAME_CNT);
        if (fcnt == 0)
            break;
        if (fcnt > g_smap_rx_stats.max_fcnt)
            g_smap_rx_stats.max_fcnt = fcnt;
        PktBdPtr = &rx_bd[SmapDrivPrivData->RxBDIndex % SMAP_BD_MAX_ENTRY];
        ctrl_stat = PktBdPtr->ctrl_stat;
        if (!(ctrl_stat & SMAP_BD_RX_EMPTY)) {
            length = PktBdPtr->length;
            LengthRounded = (length + 3) & ~3;
            pointer = PktBdPtr->pointer;

            /* No transmit may touch the adapter while this frame is read
             * (ps2sdk and OPL cannot overlap the two either). */
            WaitSema(tx_sema);
            g_rx_tid = GetThreadId();

            if (ctrl_stat & (SMAP_BD_RX_INRANGE | SMAP_BD_RX_OUTRANGE | SMAP_BD_RX_FRMTOOLONG | SMAP_BD_RX_BADFCS | SMAP_BD_RX_ALIGNERR | SMAP_BD_RX_SHORTEVNT | SMAP_BD_RX_RUNTFRM | SMAP_BD_RX_OVERRUN)) {
                g_smap_rx_stats.bd_err++;
                if (ctrl_stat & SMAP_BD_RX_OVERRUN)
                    g_smap_rx_stats.bd_overrun++;
                SMAP_REG16(SMAP_R_RXFIFO_RD_PTR) = pointer + LengthRounded;
            } else {
                int r;
                g_smap_rx_stats.frames++;
                g_current_frame_ptr = pointer;
                SMAP_REG16(SMAP_R_RXFIFO_RD_PTR) = pointer;
                g_rd_off = 0;
                if (g_hdr_read_bytes > 0) {
                    uint16_t hdr_len = (g_hdr_read_bytes < length) ? g_hdr_read_bytes : length;
                    smap_fifo_read(0, g_hdr_buf, hdr_len);
                    r = (g_rx_callback == NULL) ? -1 : g_rx_callback(length, g_hdr_buf, hdr_len);
                } else {
                    r = (g_rx_callback == NULL) ? -1 : g_rx_callback(length, NULL, 0);
                }
                (void)r;
                /* Leave the read pointer at the frame end before releasing
                 * the frame, whether or not all of it was read. */
                if (g_rd_off != LengthRounded)
                    SMAP_REG16(SMAP_R_RXFIFO_RD_PTR) = pointer + LengthRounded;
            }
            g_rd_off = RD_UNKNOWN;

            SMAP_REG8(SMAP_R_RXFIFO_FRAME_DEC) = 0;
            PktBdPtr->ctrl_stat = SMAP_BD_RX_EMPTY;
            SmapDrivPrivData->RxBDIndex++;
            NumPacketsReceived++;

            g_rx_tid = -1;
            SignalSema(tx_sema);
        } else
            break;
    }

    return NumPacketsReceived;
}

static int HandleTxReqs(struct SmapDriverData *SmapDrivPrivData, void *header, uint16_t headersize, const void *data, uint16_t datasize)
{
    USE_SMAP_EMAC3_REGS;
    USE_SMAP_TX_BD;
    volatile u8 *smap_regbase;
    volatile smap_bd_t *BD_ptr;
    u16 BD_data_ptr;
    unsigned int SizeRounded = (headersize + datasize + 3) & ~3;

    while (SmapDrivPrivData->NumPacketsInTx > 0) {
        u16 ctrl_stat = tx_bd[SmapDrivPrivData->TxDNVBDIndex % SMAP_BD_MAX_ENTRY].ctrl_stat;
        if (ctrl_stat & SMAP_BD_TX_READY)
            break;
        SmapDrivPrivData->TxBufferSpaceAvailable += (tx_bd[SmapDrivPrivData->TxDNVBDIndex & (SMAP_BD_MAX_ENTRY - 1)].length + 3) & ~3;
        SmapDrivPrivData->TxDNVBDIndex++;
        SmapDrivPrivData->NumPacketsInTx--;
    }

    if (SmapDrivPrivData->NumPacketsInTx >= SMAP_BD_MAX_ENTRY)
        return -1;

    if (SmapDrivPrivData->TxBufferSpaceAvailable < SizeRounded)
        return -2;

    smap_regbase = SmapDrivPrivData->smap_regbase;

    BD_data_ptr = SMAP_REG16(SMAP_R_TXFIFO_WR_PTR) + SMAP_TX_BASE;
    BD_ptr = &tx_bd[SmapDrivPrivData->TxBDIndex % SMAP_BD_MAX_ENTRY];

    if (headersize > 0)
        CopyToFIFO(SmapDrivPrivData->smap_regbase, header, headersize);
    if (datasize > 0)
        CopyToFIFO(SmapDrivPrivData->smap_regbase, data, datasize);

    BD_ptr->length = headersize + datasize;
    BD_ptr->pointer = BD_data_ptr;
    SMAP_REG8(SMAP_R_TXFIFO_FRAME_INC) = 0;
    BD_ptr->ctrl_stat = SMAP_BD_TX_READY | SMAP_BD_TX_GENFCS | SMAP_BD_TX_GENPAD;
    SmapDrivPrivData->TxBDIndex++;
    SmapDrivPrivData->NumPacketsInTx++;
    SmapDrivPrivData->TxBufferSpaceAvailable -= SizeRounded;

    SMAP_EMAC3_SET32(SMAP_R_EMAC3_TxMODE0, SMAP_E3_TX_GNP_0);

    return 1;
}

int smap_transmit(void *header, uint16_t headersize, const void *data, uint16_t datasize)
{
    // Wait up to 2 seconds for autonegotiation to complete.
    if (!SmapDriverData.SmapIsInitialized) {
        int i;
        for (i = 0; i < 2000 && !SmapDriverData.SmapIsInitialized; i++)
            DelayThread(1000);
    }

    while (1) {
        int r;
        if (g_rx_tid == GetThreadId()) {
            /* Sent from the RX callback: this thread already holds tx_sema. */
            r = HandleTxReqs(&SmapDriverData, header, headersize, data, datasize);
        } else {
            WaitSema(tx_sema);
            r = HandleTxReqs(&SmapDriverData, header, headersize, data, datasize);
            SignalSema(tx_sema);
        }
        if (r >= 0)
            break;

        // Wait for about 1KiB (at a speed of 100Mbps)
        // FIXME! We want a blocking write, this works but it's not ideal.
        DelayThread(100);
    }

    return 0;
}
