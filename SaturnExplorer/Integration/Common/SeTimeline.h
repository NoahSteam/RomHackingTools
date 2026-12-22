/* Saturn Explorer -- timeline profiler: the capture blob, its records, and the TLN verb's request, status
 * section and chunk reply. Shared by the emulator-side recorder, the export server, the live driver and the
 * front end so one definition of every offset exists. The contract is Docs/ProfilerTimelineSchema.md, which
 * is frozen: a change to a layout or value here is a schema version change.
 *
 * Pure C (C89 declarations, usable from C++14) and free of #includes, like SeHwEvents.h. Nothing is
 * serialized from a native struct: every field is written and read at its stated offset, little-endian, by
 * the functions below, so the structs here are only a convenient in-memory form.
 */
#ifndef SE_TIMELINE_H
#define SE_TIMELINE_H

#ifdef __cplusplus
extern "C" {
#endif

/* ---- sizes ---- */
#define SE_TL_SCHEMA_VERSION     1u
#define SE_TL_HEADER_LEN         128u
#define SE_TL_FRAME_DESC_LEN     64u
#define SE_TL_RECORD_BASE_LEN    48u
#define SE_TL_STATUS_LEN         72u
#define SE_TL_CHUNK_HEADER_LEN   36u
#define SE_TL_REQ_HEADER_LEN     12u
#define SE_TL_REQ_BEGIN_LEN      48u    /* header + the 36-byte Begin body */
#define SE_TL_REQ_READ_LEN       24u    /* header + u64 offset + u32 maxLen */
#define SE_TL_REQ_MIN_LEN        12u
#define SE_TL_REQ_MAX_LEN        256u
#define SE_TL_PAYLOAD_VERSION    1u
#define SE_TL_EXT_MAX_UNITS      255u

/* ---- limits (schema section 9). Record bytes and frames are provisional defaults. ---- */
#define SE_TL_RECORD_BYTES_MAX   (64u * 1024u * 1024u)
#define SE_TL_FRAMES_DEFAULT     60u
#define SE_TL_FRAMES_MAX         3600u
#define SE_TL_CHUNK_MAX          (1024u * 1024u)
#define SE_TL_FUNC_DEPTH         256u   /* per CPU; the exporter's SE_CALLSTACK_CAP */
#define SE_TL_SLOT_COUNT         16u    /* open spans that are not function spans */
#define SE_TL_SLOT_RECORD_MAX    72u    /* 48 base + a 3-unit extension */
#define SE_TL_CONTROL_RESERVE    (2u * SE_TL_FUNC_DEPTH * SE_TL_RECORD_BASE_LEN + SE_TL_SLOT_COUNT * SE_TL_SLOT_RECORD_MAX)

/* ---- request ---- */
#define SE_TL_OP_BEGIN    1u
#define SE_TL_OP_STOP     2u
#define SE_TL_OP_CANCEL   3u
#define SE_TL_OP_STATUS   4u
#define SE_TL_OP_READ     5u
#define SE_TL_OP_RELEASE  6u

#define SE_TL_MODE_HARDWARE   1u
#define SE_TL_MODE_FUNCTIONS  2u   /* Hardware + functions */

#define SE_TL_TRIGGER_FRAME   0u   /* next frame boundary; kinds 1 to 5 are reserved */

/* ---- status ---- */
#define SE_TL_STATE_IDLE        0u
#define SE_TL_STATE_ARMED       1u
#define SE_TL_STATE_RECORDING   2u
#define SE_TL_STATE_FINALIZING  3u
#define SE_TL_STATE_READY       4u
#define SE_TL_STATE_CANCELLING  5u

#define SE_TL_RES_OK            0u
#define SE_TL_RES_BUSY          1u
#define SE_TL_RES_UNSUPPORTED   2u
#define SE_TL_RES_BAD_REQUEST   3u
#define SE_TL_RES_WRONG_CAPTURE 4u
#define SE_TL_RES_NOT_OWNER     5u
#define SE_TL_RES_NOT_READY     6u
#define SE_TL_RES_NO_SLOT       7u

#define SE_TL_STATUS_F_OWNER    1u
#define SE_TL_STATUS_F_RETRY    2u

#define SE_TL_END_FRAME_LIMIT   1u
#define SE_TL_END_STOPPED       2u
#define SE_TL_END_BUFFER_FULL   3u
#define SE_TL_END_STATE_LOAD    4u
#define SE_TL_END_MACHINE_RESET 5u
#define SE_TL_END_INTERNAL      6u

/* ---- tracks and producers (equal ids where both exist) ---- */
#define SE_TL_TRACK_CPU_STATE(cpu)  (1u + 3u * (unsigned)(cpu))
#define SE_TL_TRACK_CPU_INT(cpu)    (2u + 3u * (unsigned)(cpu))
#define SE_TL_TRACK_CPU_FUNC(cpu)   (3u + 3u * (unsigned)(cpu))
#define SE_TL_TRACK_VDP1            7u
#define SE_TL_TRACK_DISPLAY         8u
#define SE_TL_TRACK_SCU_DMA(level)  (9u + (unsigned)(level))
#define SE_TL_TRACK_SCU_DSP         12u
#define SE_TL_TRACK_DMAC(cpu)       (13u + (unsigned)(cpu))
#define SE_TL_TRACK_SCU_INT_MASTER  15u
#define SE_TL_TRACK_SLAVE_IRL       23u
#define SE_TL_TRACK_LIMIT           24u   /* ids are below this */
/* The tracks this schema version defines a producer for. */
#define SE_TL_TRACKS_DEFINED        0x0080FFFEu
/* End ticks need not be ordered within these producers (they close on two clocks). */
#define SE_TL_PRODUCERS_UNORDERED   ((1u << 9) | (1u << 10) | (1u << 11) | (1u << 13) | (1u << 14))

/* ---- header and descriptor flags ---- */
#define SE_TL_HDR_F_PARTIAL_LAST    1u
#define SE_TL_HDR_F_FUNC_GAPS       2u
#define SE_TL_HDR_F_TRUNCATED       4u

#define SE_TL_FRAME_F_PARTIAL       1u
#define SE_TL_FRAME_F_DIV_CHANGED   2u
#define SE_TL_FRAME_F_PAL           4u
#define SE_TL_FRAME_F_INTERLACED    8u

#define SE_TL_NO_FRAME              0xFFFFFFFFu

/* ---- record ---- */
#define SE_TL_KIND_CPU_STATE        1u
#define SE_TL_KIND_EXC_ENTRY        2u
#define SE_TL_KIND_EXC_RETURN       3u
#define SE_TL_KIND_FUNCTION         4u
#define SE_TL_KIND_FUNCTION_GAP     5u
#define SE_TL_KIND_VDP1_DRAW        6u
#define SE_TL_KIND_FB_SWAP          7u
#define SE_TL_KIND_VBLANK           8u
#define SE_TL_KIND_SCU_DMA          9u
#define SE_TL_KIND_SCU_DSP          10u
#define SE_TL_KIND_SH2_DMAC         11u
#define SE_TL_KIND_INT_LINE         12u

#define SE_TL_PREC_EXACT            0u
#define SE_TL_PREC_EMULATED         1u   /* exact as emulated: VDP1 and DSP completion */
#define SE_TL_PREC_OBSERVED         2u   /* scheduler-observed */
#define SE_TL_PREC_INFERRED         3u
#define SE_TL_PREC_UNKNOWN          4u
#define SE_TL_PRECISION(start, end) ((unsigned)(start) | ((unsigned)(end) << 4))

#define SE_TL_F_OPEN_AT_START       1u
#define SE_TL_F_CLOSED_BY_END       2u
#define SE_TL_F_CLOSED_BY_RESET     4u
#define SE_TL_F_CLOSED_NO_SPACE     8u
#define SE_TL_F_MARKER              16u
#define SE_TL_F_EXC_HANDLER         32u
#define SE_TL_F_CLOSED_BY_LOSS      64u

#define SE_TL_CPU_SLEEP             1u
#define SE_TL_CPU_STANDBY           2u
#define SE_TL_CPU_STALL             3u
#define SE_TL_CPU_OFF               4u

#define SE_TL_GAP_FOREIGN           1u
#define SE_TL_GAP_DEPTH             2u
#define SE_TL_GAP_LOST              3u

#define SE_TL_EXT_EXCEPTION         1u   /* 12 bytes: saved PC, SP after the push, SR */
#define SE_TL_EXT_VDP1_WORK         2u   /* 12 bytes: commands, u64 work cycles */
#define SE_TL_EXT_DMA               3u   /* 16 bytes */
#define SE_TL_EXT_DSP_WORK          4u   /* 8 bytes: u64 work cycles */

#define SE_TL_DMA_END_COMPLETE      1u
#define SE_TL_DMA_END_FORCED_STOP   2u
#define SE_TL_DMA_END_FORCED_EARLY  3u
#define SE_TL_DMA_END_RESET         4u
#define SE_TL_DMA_END_REJECTED      5u
#define SE_TL_DMA_END_DISABLED      6u
#define SE_TL_DMA_END_NMI           7u
#define SE_TL_DMA_END_ADDR_ERROR    8u

/* ---- in-memory forms ---- */
typedef struct SeTlHeader
{
    unsigned int schemaVersion, headerLen;
    unsigned int captureId, requestId;
    unsigned int modeRequested, modeActual, cacheMode, terminalReason;
    unsigned int flags, trackMask;
    unsigned int frameDescLen, frameDescCount, recordBaseLen;
    unsigned long long recordCount, recordBytes, totalLen, runId;
    unsigned int timelineId, patchId;
    unsigned int triggerKind, triggerFrameIndex;
    long long triggerTick;
    unsigned int crc32;
    int cpuCarryIn[2], cpuCarryOut[2];
} SeTlHeader;

typedef struct SeTlFrameDesc
{
    unsigned long long frameNo;
    unsigned int timelineId, flags;
    long long startTick;
    unsigned int lengthCycles, clockDivisor, masterClockHz;
} SeTlFrameDesc;

typedef struct SeTlRecord
{
    unsigned int kind, track, precision, extUnits, flags, producer;
    unsigned int ordinal, frameIndex;
    long long startTick, endTick;
    unsigned int spanId, parentId, addr, arg;
} SeTlRecord;

typedef struct SeTlStatus
{
    unsigned int state, captureId, lastRequestId, lastResult, flags, terminalReason, modeActual;
    unsigned int supportedTracks, supportedTriggers, framesRequested, framesCompleted;
    unsigned long long recordBytes, totalLen;
    unsigned int recordLimit, maxChunk;
} SeTlStatus;

typedef struct SeTlChunkHeader
{
    unsigned int captureId, result;
    unsigned long long offset, totalLen;
    unsigned int length;
} SeTlChunkHeader;

typedef struct SeTlRequest
{
    unsigned int op, payloadVersion, requestId, captureId;
    /* Begin */
    unsigned int mode, triggerKind, flags, trackMask, frameCount, byteLimit, preTriggerFrames, triggerArg[4];
    /* Read */
    unsigned long long offset;
    unsigned int maxLen;
} SeTlRequest;

/* Every function here is defined in the header so that one definition of each offset exists. A unit rarely
 * uses them all, so they must not warn when unused. */
#if defined(__GNUC__)
#define SE_TL_FN static __inline__ __attribute__((unused))
#elif defined(_MSC_VER)
#define SE_TL_FN static __inline
#else
#define SE_TL_FN static
#endif

/* ---- little-endian field access ---- */
SE_TL_FN void SeTlPut16(unsigned char* p, unsigned int v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
SE_TL_FN void SeTlPut32(unsigned char* p, unsigned int v)
{
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}
SE_TL_FN void SeTlPut64(unsigned char* p, unsigned long long v)
{
    SeTlPut32(p, (unsigned int)(v & 0xFFFFFFFFu)); SeTlPut32(p + 4, (unsigned int)(v >> 32));
}
SE_TL_FN unsigned int SeTlGet16(const unsigned char* p) { return (unsigned int)p[0] | ((unsigned int)p[1] << 8); }
SE_TL_FN unsigned int SeTlGet32(const unsigned char* p)
{
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}
SE_TL_FN unsigned long long SeTlGet64(const unsigned char* p)
{
    return (unsigned long long)SeTlGet32(p) | ((unsigned long long)SeTlGet32(p + 4) << 32);
}
SE_TL_FN void SeTlZero(unsigned char* p, unsigned int n) { while (n--) *p++ = 0; }

/* ---- header ---- */
SE_TL_FN void SeTlWriteHeader(unsigned char* p, const SeTlHeader* h)
{
    SeTlZero(p, SE_TL_HEADER_LEN);
    p[0] = 'S'; p[1] = 'E'; p[2] = 'T'; p[3] = 'L';
    SeTlPut16(p + 4, h->schemaVersion);
    SeTlPut16(p + 6, h->headerLen);
    SeTlPut32(p + 8, h->captureId);
    SeTlPut32(p + 12, h->requestId);
    p[16] = (unsigned char)h->modeRequested;
    p[17] = (unsigned char)h->modeActual;
    p[18] = (unsigned char)h->cacheMode;
    p[19] = (unsigned char)h->terminalReason;
    SeTlPut32(p + 20, h->flags);
    SeTlPut32(p + 24, h->trackMask);
    SeTlPut32(p + 28, h->frameDescLen);
    SeTlPut32(p + 32, h->frameDescCount);
    SeTlPut32(p + 36, h->recordBaseLen);
    SeTlPut64(p + 40, h->recordCount);
    SeTlPut64(p + 48, h->recordBytes);
    SeTlPut64(p + 56, h->totalLen);
    SeTlPut64(p + 64, h->runId);
    SeTlPut32(p + 72, h->timelineId);
    SeTlPut32(p + 76, h->patchId);
    p[80] = (unsigned char)h->triggerKind;
    SeTlPut32(p + 84, h->triggerFrameIndex);
    SeTlPut64(p + 88, (unsigned long long)h->triggerTick);
    SeTlPut32(p + 96, h->crc32);
    SeTlPut32(p + 100, (unsigned int)h->cpuCarryIn[0]);
    SeTlPut32(p + 104, (unsigned int)h->cpuCarryIn[1]);
    SeTlPut32(p + 108, (unsigned int)h->cpuCarryOut[0]);
    SeTlPut32(p + 112, (unsigned int)h->cpuCarryOut[1]);
}
/* Returns 0 when the magic is wrong. Lengths are the caller's to check against what it has. */
SE_TL_FN int SeTlReadHeader(const unsigned char* p, SeTlHeader* h)
{
    if (p[0] != 'S' || p[1] != 'E' || p[2] != 'T' || p[3] != 'L') return 0;
    h->schemaVersion = SeTlGet16(p + 4);
    h->headerLen = SeTlGet16(p + 6);
    h->captureId = SeTlGet32(p + 8);
    h->requestId = SeTlGet32(p + 12);
    h->modeRequested = p[16];
    h->modeActual = p[17];
    h->cacheMode = p[18];
    h->terminalReason = p[19];
    h->flags = SeTlGet32(p + 20);
    h->trackMask = SeTlGet32(p + 24);
    h->frameDescLen = SeTlGet32(p + 28);
    h->frameDescCount = SeTlGet32(p + 32);
    h->recordBaseLen = SeTlGet32(p + 36);
    h->recordCount = SeTlGet64(p + 40);
    h->recordBytes = SeTlGet64(p + 48);
    h->totalLen = SeTlGet64(p + 56);
    h->runId = SeTlGet64(p + 64);
    h->timelineId = SeTlGet32(p + 72);
    h->patchId = SeTlGet32(p + 76);
    h->triggerKind = p[80];
    h->triggerFrameIndex = SeTlGet32(p + 84);
    h->triggerTick = (long long)SeTlGet64(p + 88);
    h->crc32 = SeTlGet32(p + 96);
    h->cpuCarryIn[0] = (int)SeTlGet32(p + 100);
    h->cpuCarryIn[1] = (int)SeTlGet32(p + 104);
    h->cpuCarryOut[0] = (int)SeTlGet32(p + 108);
    h->cpuCarryOut[1] = (int)SeTlGet32(p + 112);
    return 1;
}

/* ---- frame descriptor ---- */
SE_TL_FN void SeTlWriteFrameDesc(unsigned char* p, const SeTlFrameDesc* d)
{
    SeTlZero(p, SE_TL_FRAME_DESC_LEN);
    SeTlPut64(p + 0, d->frameNo);
    SeTlPut32(p + 8, d->timelineId);
    SeTlPut32(p + 12, d->flags);
    SeTlPut64(p + 16, (unsigned long long)d->startTick);
    SeTlPut32(p + 24, d->lengthCycles);
    SeTlPut32(p + 28, d->clockDivisor);
    SeTlPut32(p + 32, d->masterClockHz);
}
SE_TL_FN void SeTlReadFrameDesc(const unsigned char* p, SeTlFrameDesc* d)
{
    d->frameNo = SeTlGet64(p + 0);
    d->timelineId = SeTlGet32(p + 8);
    d->flags = SeTlGet32(p + 12);
    d->startTick = (long long)SeTlGet64(p + 16);
    d->lengthCycles = SeTlGet32(p + 24);
    d->clockDivisor = SeTlGet32(p + 28);
    d->masterClockHz = SeTlGet32(p + 32);
}

/* ---- record base ---- */
SE_TL_FN void SeTlWriteRecord(unsigned char* p, const SeTlRecord* r)
{
    p[0] = (unsigned char)r->kind;
    p[1] = (unsigned char)r->track;
    p[2] = (unsigned char)r->precision;
    p[3] = (unsigned char)r->extUnits;
    SeTlPut16(p + 4, r->flags);
    SeTlPut16(p + 6, r->producer);
    SeTlPut32(p + 8, r->ordinal);
    SeTlPut32(p + 12, r->frameIndex);
    SeTlPut64(p + 16, (unsigned long long)r->startTick);
    SeTlPut64(p + 24, (unsigned long long)r->endTick);
    SeTlPut32(p + 32, r->spanId);
    SeTlPut32(p + 36, r->parentId);
    SeTlPut32(p + 40, r->addr);
    SeTlPut32(p + 44, r->arg);
}
SE_TL_FN void SeTlReadRecord(const unsigned char* p, SeTlRecord* r)
{
    r->kind = p[0];
    r->track = p[1];
    r->precision = p[2];
    r->extUnits = p[3];
    r->flags = SeTlGet16(p + 4);
    r->producer = SeTlGet16(p + 6);
    r->ordinal = SeTlGet32(p + 8);
    r->frameIndex = SeTlGet32(p + 12);
    r->startTick = (long long)SeTlGet64(p + 16);
    r->endTick = (long long)SeTlGet64(p + 24);
    r->spanId = SeTlGet32(p + 32);
    r->parentId = SeTlGet32(p + 36);
    r->addr = SeTlGet32(p + 40);
    r->arg = SeTlGet32(p + 44);
}

/* ---- extensions: u16 type, u16 length, payload, zero padding to a multiple of 8 ---- */
#define SE_TL_EXT_BYTES(payloadLen) ((4u + (unsigned)(payloadLen) + 7u) & ~7u)

/* Writes the envelope and padding and returns the payload's address; the caller fills `len` bytes there. */
SE_TL_FN unsigned char* SeTlExtBegin(unsigned char* p, unsigned int type, unsigned int len)
{
    SeTlZero(p, SE_TL_EXT_BYTES(len));
    SeTlPut16(p, type);
    SeTlPut16(p + 2, len);
    return p + 4;
}
SE_TL_FN unsigned int SeTlExtException(unsigned char* p, unsigned int savedPc, unsigned int sp, unsigned int sr)
{
    unsigned char* q = SeTlExtBegin(p, SE_TL_EXT_EXCEPTION, 12);
    SeTlPut32(q, savedPc); SeTlPut32(q + 4, sp); SeTlPut32(q + 8, sr);
    return SE_TL_EXT_BYTES(12);
}
SE_TL_FN unsigned int SeTlExtVdp1Work(unsigned char* p, unsigned int commands, unsigned long long workCycles)
{
    unsigned char* q = SeTlExtBegin(p, SE_TL_EXT_VDP1_WORK, 12);
    SeTlPut32(q, commands); SeTlPut64(q + 4, workCycles);
    return SE_TL_EXT_BYTES(12);
}
SE_TL_FN unsigned int SeTlExtDma(unsigned char* p, unsigned int dest, unsigned int route, unsigned int startCause,
                               unsigned int endReason, unsigned int channel, unsigned int generation, unsigned int flags)
{
    unsigned char* q = SeTlExtBegin(p, SE_TL_EXT_DMA, 16);
    SeTlPut32(q, dest);
    q[4] = (unsigned char)route; q[5] = (unsigned char)startCause; q[6] = (unsigned char)endReason; q[7] = (unsigned char)channel;
    SeTlPut32(q + 8, generation); SeTlPut32(q + 12, flags);
    return SE_TL_EXT_BYTES(16);
}
SE_TL_FN unsigned int SeTlExtDspWork(unsigned char* p, unsigned long long workCycles)
{
    unsigned char* q = SeTlExtBegin(p, SE_TL_EXT_DSP_WORK, 8);
    SeTlPut64(q, workCycles);
    return SE_TL_EXT_BYTES(8);
}
/* Finds an extension of `type` in a record's extension area (`bytes` long). Returns its payload and sets
 * *len, or 0. Stops at a malformed envelope instead of reading past the area. */
SE_TL_FN const unsigned char* SeTlExtFind(const unsigned char* ext, unsigned int bytes, unsigned int type, unsigned int* len)
{
    unsigned int at = 0;
    while (at + 4u <= bytes)
    {
        const unsigned int t = SeTlGet16(ext + at), l = SeTlGet16(ext + at + 2);
        const unsigned int total = SE_TL_EXT_BYTES(l);
        if (total > bytes - at) return 0;
        if (t == type) { *len = l; return ext + at + 4; }
        at += total;
    }
    return 0;
}

/* ---- an on-chip DMAC record's arg: bytes to move at the rising edge ----
 * TCR counts units, 0 meaning 0x1000000. CHCR TS (bits 10-11) picks the unit: a byte, a word, a longword,
 * and for the 16-byte mode a longword too, since that mode decrements the count once per longword. */
SE_TL_FN unsigned int SeTlDmacBytes(unsigned int tcr, unsigned int chcr)
{
    static const unsigned int unit[4] = { 1u, 2u, 4u, 4u };
    const unsigned int n = (tcr & 0xFFFFFFu) ? (tcr & 0xFFFFFFu) : 0x1000000u;
    return n * unit[(chcr >> 10) & 3u];
}

/* ---- status section ---- */
SE_TL_FN void SeTlWriteStatus(unsigned char* p, const SeTlStatus* s)
{
    SeTlPut32(p + 0, SE_TL_STATUS_LEN);
    SeTlPut32(p + 4, s->state);
    SeTlPut32(p + 8, s->captureId);
    SeTlPut32(p + 12, s->lastRequestId);
    SeTlPut32(p + 16, s->lastResult);
    SeTlPut32(p + 20, s->flags);
    SeTlPut32(p + 24, s->terminalReason);
    SeTlPut32(p + 28, s->modeActual);
    SeTlPut32(p + 32, s->supportedTracks);
    SeTlPut32(p + 36, s->supportedTriggers);
    SeTlPut32(p + 40, s->framesRequested);
    SeTlPut32(p + 44, s->framesCompleted);
    SeTlPut64(p + 48, s->recordBytes);
    SeTlPut64(p + 56, s->totalLen);
    SeTlPut32(p + 64, s->recordLimit);
    SeTlPut32(p + 68, s->maxChunk);
}
/* Returns the section length the sender stated (skip that many bytes), or 0 when it is too short to hold
 * the fields known here. */
SE_TL_FN unsigned int SeTlReadStatus(const unsigned char* p, SeTlStatus* s)
{
    const unsigned int len = SeTlGet32(p);
    if (len < SE_TL_STATUS_LEN) return 0;
    s->state = SeTlGet32(p + 4);
    s->captureId = SeTlGet32(p + 8);
    s->lastRequestId = SeTlGet32(p + 12);
    s->lastResult = SeTlGet32(p + 16);
    s->flags = SeTlGet32(p + 20);
    s->terminalReason = SeTlGet32(p + 24);
    s->modeActual = SeTlGet32(p + 28);
    s->supportedTracks = SeTlGet32(p + 32);
    s->supportedTriggers = SeTlGet32(p + 36);
    s->framesRequested = SeTlGet32(p + 40);
    s->framesCompleted = SeTlGet32(p + 44);
    s->recordBytes = SeTlGet64(p + 48);
    s->totalLen = SeTlGet64(p + 56);
    s->recordLimit = SeTlGet32(p + 64);
    s->maxChunk = SeTlGet32(p + 68);
    return len;
}

/* ---- chunk reply header ---- */
SE_TL_FN void SeTlWriteChunkHeader(unsigned char* p, const SeTlChunkHeader* c)
{
    p[0] = 'S'; p[1] = 'E'; p[2] = 'T'; p[3] = 'C';
    SeTlPut32(p + 4, SE_TL_CHUNK_HEADER_LEN);
    SeTlPut32(p + 8, c->captureId);
    SeTlPut32(p + 12, c->result);
    SeTlPut64(p + 16, c->offset);
    SeTlPut64(p + 24, c->totalLen);
    SeTlPut32(p + 32, c->length);
}
/* Returns the header length the sender stated, or 0 for a wrong magic or a header too short. */
SE_TL_FN unsigned int SeTlReadChunkHeader(const unsigned char* p, SeTlChunkHeader* c)
{
    const unsigned int len = SeTlGet32(p + 4);
    if (p[0] != 'S' || p[1] != 'E' || p[2] != 'T' || p[3] != 'C' || len < SE_TL_CHUNK_HEADER_LEN) return 0;
    c->captureId = SeTlGet32(p + 8);
    c->result = SeTlGet32(p + 12);
    c->offset = SeTlGet64(p + 16);
    c->totalLen = SeTlGet64(p + 24);
    c->length = SeTlGet32(p + 32);
    return len;
}

/* ---- request payload ---- */
/* Returns the payload length. A Begin or Read writes its body; the other ops are the header alone. */
SE_TL_FN unsigned int SeTlWriteRequest(unsigned char* p, const SeTlRequest* r)
{
    unsigned int i;
    SeTlPut16(p + 0, r->op);
    SeTlPut16(p + 2, r->payloadVersion);
    SeTlPut32(p + 4, r->requestId);
    SeTlPut32(p + 8, r->captureId);
    if (r->op == SE_TL_OP_BEGIN)
    {
        p[12] = (unsigned char)r->mode;
        p[13] = (unsigned char)r->triggerKind;
        SeTlPut16(p + 14, r->flags);
        SeTlPut32(p + 16, r->trackMask);
        SeTlPut32(p + 20, r->frameCount);
        SeTlPut32(p + 24, r->byteLimit);
        SeTlPut32(p + 28, r->preTriggerFrames);
        for (i = 0; i < 4; i++) SeTlPut32(p + 32 + 4 * i, r->triggerArg[i]);
        return SE_TL_REQ_BEGIN_LEN;
    }
    if (r->op == SE_TL_OP_READ)
    {
        SeTlPut64(p + 12, r->offset);
        SeTlPut32(p + 20, r->maxLen);
        return SE_TL_REQ_READ_LEN;
    }
    return SE_TL_REQ_HEADER_LEN;
}
/* Returns SE_TL_RES_OK, or SE_TL_RES_BAD_REQUEST for a payload too short for its op or of another version.
 * `len` has already been bounded to SE_TL_REQ_MIN_LEN..SE_TL_REQ_MAX_LEN by the transport. */
SE_TL_FN unsigned int SeTlReadRequest(const unsigned char* p, unsigned int len, SeTlRequest* r)
{
    unsigned int i;
    if (len < SE_TL_REQ_HEADER_LEN) return SE_TL_RES_BAD_REQUEST;
    r->op = SeTlGet16(p + 0);
    r->payloadVersion = SeTlGet16(p + 2);
    r->requestId = SeTlGet32(p + 4);
    r->captureId = SeTlGet32(p + 8);
    r->mode = r->triggerKind = r->flags = r->trackMask = r->frameCount = r->byteLimit = r->preTriggerFrames = 0;
    for (i = 0; i < 4; i++) r->triggerArg[i] = 0;
    r->offset = 0; r->maxLen = 0;
    if (r->payloadVersion != SE_TL_PAYLOAD_VERSION) return SE_TL_RES_BAD_REQUEST;
    if (r->op == SE_TL_OP_BEGIN)
    {
        if (len < SE_TL_REQ_BEGIN_LEN) return SE_TL_RES_BAD_REQUEST;
        r->mode = p[12];
        r->triggerKind = p[13];
        r->flags = SeTlGet16(p + 14);
        r->trackMask = SeTlGet32(p + 16);
        r->frameCount = SeTlGet32(p + 20);
        r->byteLimit = SeTlGet32(p + 24);
        r->preTriggerFrames = SeTlGet32(p + 28);
        for (i = 0; i < 4; i++) r->triggerArg[i] = SeTlGet32(p + 32 + 4 * i);
    }
    else if (r->op == SE_TL_OP_READ)
    {
        if (len < SE_TL_REQ_READ_LEN) return SE_TL_RES_BAD_REQUEST;
        r->offset = SeTlGet64(p + 12);
        r->maxLen = SeTlGet32(p + 20);
    }
    return SE_TL_RES_OK;
}

/* ---- CRC-32 (IEEE 802.3, reflected, as zlib). Start with crc 0; pass the result back in to continue. ---- */
SE_TL_FN unsigned int SeTlCrc32(unsigned int crc, const unsigned char* p, unsigned long long n)
{
    static unsigned int table[256];
    static int ready;
    unsigned int i, k;
    if (!ready)
    {
        for (i = 0; i < 256u; i++)
        {
            unsigned int c = i;
            for (k = 0; k < 8u; k++) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = 1;
    }
    crc = ~crc;
    while (n--) crc = table[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

#ifdef __cplusplus
}
#endif

#endif /* SE_TIMELINE_H */
