/* Saturn Explorer -- timeline profiler recorder. See se_timeline_capture.h for the threading rules and
 * Docs/ProfilerTimelineSchema.md for every layout and rule referred to here by section. */
#include "se_timeline_capture.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------------------------------------
 * Shared between the control half and the emulate thread, under the lock.
 * ---------------------------------------------------------------------------------------------------- */
static void (*sLock)(void);
static void (*sUnlock)(void);
#define TL_LOCK()   do { if (sLock) sLock(); } while (0)
#define TL_UNLOCK() do { if (sUnlock) sUnlock(); } while (0)

static unsigned int sSupportedTracks = SE_TL_TRACKS_DEFINED;
static int sFunctionsSupported;
static unsigned long long sRunId;
static unsigned int sPatchId;
static void (*sSeedCb)(void);
static void (*sBeforeSealCb)(void);

static unsigned int sState;            /* SE_TL_STATE_* */
static unsigned int sCaptureId;        /* 0 when Idle */
static unsigned int sNextCaptureId = 1;
static unsigned int sOwner;
static int sStopRequested;
/* The accepted Begin. Written while Idle, read by the emulate thread once it sees Armed. */
static unsigned int sReqId, sReqMode, sReqTrackMask, sReqFrames, sReqByteLimit;
/* Published by the emulate thread. */
static unsigned int sPubFrames, sPubReason;
static unsigned long long sPubRecordBytes, sPubTotalLen;
static unsigned char* sBlob;           /* the sealed blob while Ready */

typedef struct TlConn { int known; unsigned int lastRequestId, lastResult, lastCaptureId; } TlConn;
static TlConn sConn[SE_TL_MAX_CONN];

/* ------------------------------------------------------------------------------------------------------
 * Emulate thread only.
 * ---------------------------------------------------------------------------------------------------- */
int SeTlActive;
unsigned int SeTlTrackMask;
unsigned int SeTlModeActual;

static unsigned char* eBuf;            /* header, descriptor slots, records, control reserve */
static unsigned char eEmpty[SE_TL_HEADER_LEN];   /* the blob when no storage could be had */
static unsigned int eDescCap;          /* descriptor slots allocated (frames requested + a partial one) */
static unsigned long long eRecLimit;   /* the record byte budget */
static unsigned char* eRec;            /* start of the record area during recording */
static unsigned long long eRecBytes, eRecCount;
static unsigned long long eFrameRecOff, ePrevFrameRecOff;   /* where each of the last two frames' records start */
static unsigned int eFrames;           /* descriptors written and complete */
static unsigned int eDescCount;        /* descriptors written, a partial one included */
static int eInFrame;                   /* descriptor eFrames is open */
static long long eFrameStart;          /* its startTick */
static int eFrameMaxTs;                /* largest frame-relative time recorded in it */
static long long eMaxTick;             /* largest tick recorded in the capture */
static SeTlFrameInfo eFrameInfo;
static unsigned int ePrevDivisor;
static unsigned int eCaptureId, eReqId, eReqMode, eReqFrames, eCacheMode, eTimelineId;
static unsigned int eHdrFlags;
static int eCarryIn[2], eCarryOut[2];
static unsigned int eOrdinal[SE_TL_TRACK_LIMIT];
static unsigned int eNextSpanId;
static int eSealing;

typedef struct TlSlot
{
    int open;
    unsigned int kind, track, producer, startPrecision, flags, spanId, parentId, addr, arg;
    long long startTick;
    unsigned char ext[SE_TL_SLOT_RECORD_MAX - SE_TL_RECORD_BASE_LEN];
    unsigned int extBytes;
} TlSlot;
static TlSlot eSlot[SE_TL_SLOT_COUNT];

typedef struct TlFunc { unsigned int spanId, entry, callSite, flags; long long startTick; } TlFunc;
static TlFunc eFunc[2][SE_TL_FUNC_DEPTH];
static unsigned int eFuncDepth[2];

/* ------------------------------------------------------------------------------------------------------
 * Set-up
 * ---------------------------------------------------------------------------------------------------- */
void SeTlSetLock(void (*lock)(void), void (*unlock)(void)) { sLock = lock; sUnlock = unlock; }
void SeTlSetSupport(unsigned int supportedTracks, int functions)
{
    sSupportedTracks = supportedTracks & SE_TL_TRACKS_DEFINED;
    sFunctionsSupported = functions ? 1 : 0;
}
void SeTlSetIdentity(unsigned long long runId, unsigned int patchId) { sRunId = runId; sPatchId = patchId; }
void SeTlSetCallbacks(void (*seed)(void), void (*beforeSeal)(void)) { sSeedCb = seed; sBeforeSealCb = beforeSeal; }

static void EmuDropStorage(void)
{
    SeTlActive = 0;
    SeTlTrackMask = 0;
    if (eBuf) free(eBuf);
    eBuf = 0;
    eRec = 0;
    eInFrame = 0;
}

void SeTlResetAll(void)
{
    EmuDropStorage();
    sState = SE_TL_STATE_IDLE;
    sCaptureId = 0;
    sNextCaptureId = 1;
    sOwner = 0;
    sStopRequested = 0;
    sPubFrames = sPubReason = 0;
    sPubRecordBytes = sPubTotalLen = 0;
    sBlob = 0;
    memset(sConn, 0, sizeof(sConn));
    sSupportedTracks = SE_TL_TRACKS_DEFINED;
    sFunctionsSupported = 0;
    sRunId = 0;
    sPatchId = 0;
    sSeedCb = sBeforeSealCb = 0;
    SeTlModeActual = 0;
}

/* ------------------------------------------------------------------------------------------------------
 * Control half
 * ---------------------------------------------------------------------------------------------------- */
/* Lock held. Returns 1 and the remembered result when this request id was already answered. */
static int Repeated(unsigned int conn, unsigned int requestId, unsigned int* result)
{
    if (sConn[conn].known && sConn[conn].lastRequestId == requestId) { *result = sConn[conn].lastResult; return 1; }
    return 0;
}
static unsigned int Remember(unsigned int conn, unsigned int requestId, unsigned int result, unsigned int captureId)
{
    sConn[conn].known = 1;
    sConn[conn].lastRequestId = requestId;
    sConn[conn].lastResult = result;
    sConn[conn].lastCaptureId = captureId;
    return result;
}

static unsigned int ValidateBegin(const SeTlRequest* r, unsigned int* trackMask, unsigned int* byteLimit)
{
    unsigned int i, mask;
    if (r->triggerKind != SE_TL_TRIGGER_FRAME) return (r->triggerKind <= 5u) ? SE_TL_RES_UNSUPPORTED : SE_TL_RES_BAD_REQUEST;
    if (r->flags || r->preTriggerFrames) return SE_TL_RES_BAD_REQUEST;
    for (i = 0; i < 4; i++) if (r->triggerArg[i]) return SE_TL_RES_BAD_REQUEST;
    if (r->mode != SE_TL_MODE_HARDWARE && r->mode != SE_TL_MODE_FUNCTIONS) return SE_TL_RES_BAD_REQUEST;
    if (r->mode == SE_TL_MODE_FUNCTIONS && !sFunctionsSupported) return SE_TL_RES_UNSUPPORTED;
    if (r->frameCount < 1u || r->frameCount > SE_TL_FRAMES_MAX) return SE_TL_RES_BAD_REQUEST;
    if (r->byteLimit > SE_TL_RECORD_BYTES_MAX) return SE_TL_RES_BAD_REQUEST;
    mask = r->trackMask ? (r->trackMask & sSupportedTracks) : sSupportedTracks;
    if (!mask) return SE_TL_RES_UNSUPPORTED;
    *trackMask = mask;
    *byteLimit = r->byteLimit ? r->byteLimit : SE_TL_RECORD_BYTES_MAX;
    return SE_TL_RES_OK;
}

unsigned int SeTlBegin(unsigned int conn, const SeTlRequest* req, unsigned int* captureId)
{
    unsigned int result, mask = 0, limit = 0;
    if (captureId) *captureId = 0;
    if (conn >= SE_TL_MAX_CONN) return SE_TL_RES_NO_SLOT;
    TL_LOCK();
    if (Repeated(conn, req->requestId, &result))
    {
        if (captureId) *captureId = sConn[conn].lastCaptureId;
        TL_UNLOCK();
        return result;
    }
    result = ValidateBegin(req, &mask, &limit);
    if (result == SE_TL_RES_OK && sState != SE_TL_STATE_IDLE) result = SE_TL_RES_BUSY;
    if (result == SE_TL_RES_OK)
    {
        sCaptureId = sNextCaptureId++;
        if (!sNextCaptureId) sNextCaptureId = 1;
        sOwner = conn;
        sStopRequested = 0;
        sReqId = req->requestId;
        sReqMode = req->mode;
        sReqTrackMask = mask;
        sReqFrames = req->frameCount;
        sReqByteLimit = limit;
        sPubFrames = sPubReason = 0;
        sPubRecordBytes = sPubTotalLen = 0;
        sState = SE_TL_STATE_ARMED;
        if (captureId) *captureId = sCaptureId;
    }
    Remember(conn, req->requestId, result, result == SE_TL_RES_OK ? sCaptureId : 0);
    TL_UNLOCK();
    return result;
}

/* Lock held. The checks every op naming a capture shares. */
static unsigned int CheckOwner(unsigned int conn, unsigned int captureId)
{
    if (sState == SE_TL_STATE_IDLE || sState == SE_TL_STATE_CANCELLING || captureId != sCaptureId) return SE_TL_RES_WRONG_CAPTURE;
    if (conn != sOwner) return SE_TL_RES_NOT_OWNER;
    return SE_TL_RES_OK;
}

unsigned int SeTlStop(unsigned int conn, unsigned int requestId, unsigned int captureId)
{
    unsigned int result;
    if (conn >= SE_TL_MAX_CONN) return SE_TL_RES_NO_SLOT;
    TL_LOCK();
    if (!Repeated(conn, requestId, &result))
    {
        result = CheckOwner(conn, captureId);
        if (result == SE_TL_RES_OK)
        {
            if (sState == SE_TL_STATE_ARMED || sState == SE_TL_STATE_RECORDING) sStopRequested = 1;
            else result = SE_TL_RES_NOT_READY;   /* already finalizing or sealed: nothing left to stop */
        }
        Remember(conn, requestId, result, captureId);
    }
    TL_UNLOCK();
    return result;
}

/* Lock held. The slot is given up; the storage is the emulate thread's to release. */
static void ToCancelling(void)
{
    sState = SE_TL_STATE_CANCELLING;
    sBlob = 0;
    sPubTotalLen = 0;
}

unsigned int SeTlCancel(unsigned int conn, unsigned int requestId, unsigned int captureId)
{
    unsigned int result;
    if (conn >= SE_TL_MAX_CONN) return SE_TL_RES_NO_SLOT;
    TL_LOCK();
    if (!Repeated(conn, requestId, &result))
    {
        result = CheckOwner(conn, captureId);
        if (result == SE_TL_RES_OK) ToCancelling();
        Remember(conn, requestId, result, captureId);
    }
    TL_UNLOCK();
    return result;
}

unsigned int SeTlRelease(unsigned int conn, unsigned int requestId, unsigned int captureId)
{
    unsigned int result;
    if (conn >= SE_TL_MAX_CONN) return SE_TL_RES_NO_SLOT;
    TL_LOCK();
    if (!Repeated(conn, requestId, &result))
    {
        result = CheckOwner(conn, captureId);
        if (result == SE_TL_RES_OK)
        {
            if (sState == SE_TL_STATE_READY) ToCancelling();
            else result = SE_TL_RES_NOT_READY;   /* Release frees a sealed result; Cancel discards a live one */
        }
        Remember(conn, requestId, result, captureId);
    }
    TL_UNLOCK();
    return result;
}

void SeTlDisconnect(unsigned int conn)
{
    if (conn >= SE_TL_MAX_CONN) return;
    TL_LOCK();
    if (sState != SE_TL_STATE_IDLE && sState != SE_TL_STATE_CANCELLING && sOwner == conn) ToCancelling();
    memset(&sConn[conn], 0, sizeof(sConn[conn]));
    TL_UNLOCK();
}

void SeTlGetStatus(unsigned int conn, SeTlStatus* out)
{
    memset(out, 0, sizeof(*out));
    TL_LOCK();
    out->state = sState;
    out->supportedTracks = sSupportedTracks;
    out->supportedTriggers = 1u << SE_TL_TRIGGER_FRAME;
    out->maxChunk = SE_TL_CHUNK_MAX;
    out->recordLimit = SE_TL_RECORD_BYTES_MAX;
    if (conn < SE_TL_MAX_CONN && sConn[conn].known)
    {
        out->lastRequestId = sConn[conn].lastRequestId;
        out->lastResult = sConn[conn].lastResult;
    }
    if (sState == SE_TL_STATE_CANCELLING) out->flags |= SE_TL_STATUS_F_RETRY;
    else if (sState != SE_TL_STATE_IDLE)
    {
        out->captureId = sCaptureId;
        if (conn == sOwner) out->flags |= SE_TL_STATUS_F_OWNER;
        out->terminalReason = sPubReason;
        out->modeActual = sReqMode;
        out->framesRequested = sReqFrames;
        out->framesCompleted = sPubFrames;
        out->recordBytes = sPubRecordBytes;
        out->totalLen = sPubTotalLen;
        out->recordLimit = sReqByteLimit;
    }
    TL_UNLOCK();
}

void SeTlRead(unsigned int conn, unsigned int captureId, unsigned long long offset, unsigned int maxLen,
              unsigned char* dst, SeTlChunkHeader* hdr)
{
    hdr->captureId = captureId;
    hdr->offset = offset;
    hdr->totalLen = 0;
    hdr->length = 0;
    if (conn >= SE_TL_MAX_CONN) { hdr->result = SE_TL_RES_NO_SLOT; return; }
    if (maxLen > SE_TL_CHUNK_MAX) maxLen = SE_TL_CHUNK_MAX;
    TL_LOCK();
    hdr->result = CheckOwner(conn, captureId);
    if (hdr->result == SE_TL_RES_OK && sState != SE_TL_STATE_READY) hdr->result = SE_TL_RES_NOT_READY;
    if (hdr->result == SE_TL_RES_OK)
    {
        hdr->totalLen = sPubTotalLen;
        if (offset > sPubTotalLen) hdr->result = SE_TL_RES_BAD_REQUEST;
        else
        {
            const unsigned long long left = sPubTotalLen - offset;
            hdr->length = (left < maxLen) ? (unsigned int)left : maxLen;
            if (hdr->length) memcpy(dst, sBlob + offset, hdr->length);
        }
    }
    TL_UNLOCK();
}

/* ------------------------------------------------------------------------------------------------------
 * Emulate thread: the builder
 * ---------------------------------------------------------------------------------------------------- */
static unsigned char* DescAt(unsigned int i) { return eBuf + SE_TL_HEADER_LEN + (unsigned long long)i * SE_TL_FRAME_DESC_LEN; }

static void Finalize(unsigned int reason);

/* A producer's frame-relative time as a capture tick. A clock that lags the frame start (a DMAC clock can
 * trail the bus by up to 128 cycles) may land before tick 0 in the first frame; the capture range starts at
 * 0, so it is held there. */
static long long TickOf(int ts)
{
    const long long t = eFrameStart + (long long)ts;
    if (eInFrame && ts > eFrameMaxTs) eFrameMaxTs = ts;
    return t < 0 ? 0 : t;
}

/* The frame that owns `tick`: the open one, unless the tick lies before its start. A tick at or past the
 * open frame's end is reassigned when that frame closes, when its length is known. */
static unsigned int FrameOf(long long tick)
{
    unsigned int i;
    if (eInFrame)
    {
        /* The open frame's descriptor is not written until it closes. */
        if (tick >= eFrameStart || !eFrames) return eFrames;
        i = eFrames - 1u;
    }
    else
    {
        if (!eDescCount) return SE_TL_NO_FRAME;
        i = eDescCount - 1u;
    }
    while (i > 0u && (long long)SeTlGet64(DescAt(i) + 16) > tick) i--;
    return i;
}

/* Appends one record. reserve: non-zero for the closes made at seal, which may use the control reserve.
 * Returns 0 when it was not written. Running out of the budget seals the capture from inside this call. */
static int Append(unsigned int kind, unsigned int track, unsigned int producer, unsigned int precision, unsigned int flags,
                  long long startTick, long long endTick, unsigned int spanId, unsigned int parentId,
                  unsigned int addr, unsigned int arg, const unsigned char* ext, unsigned int extBytes, int reserve)
{
    SeTlRecord r;
    unsigned long long need, cap;
    if (track >= SE_TL_TRACK_LIMIT || producer >= SE_TL_TRACK_LIMIT || !(SeTlTrackMask & (1u << track))) return 0;
    if (extBytes & 7u) return 0;
    if (extBytes > SE_TL_EXT_MAX_UNITS * 8u) return 0;
    need = SE_TL_RECORD_BASE_LEN + extBytes;
    cap = reserve ? eRecLimit + SE_TL_CONTROL_RESERVE : eRecLimit;
    if (eRecBytes + need > cap)
    {
        eHdrFlags |= SE_TL_HDR_F_TRUNCATED;
        if (!reserve && !eSealing) Finalize(SE_TL_END_BUFFER_FULL);
        return 0;
    }
    r.kind = kind; r.track = track; r.precision = precision; r.extUnits = extBytes / 8u;
    r.flags = flags; r.producer = producer;
    r.ordinal = eOrdinal[producer]++;
    r.frameIndex = FrameOf(endTick);
    r.startTick = startTick; r.endTick = endTick;
    r.spanId = spanId; r.parentId = parentId; r.addr = addr; r.arg = arg;
    SeTlWriteRecord(eRec + eRecBytes, &r);
    if (extBytes) memcpy(eRec + eRecBytes + SE_TL_RECORD_BASE_LEN, ext, extBytes);
    eRecBytes += need;
    eRecCount++;
    if (endTick > eMaxTick) eMaxTick = endTick;
    return 1;
}

int SeTlMarker(unsigned int kind, unsigned int track, unsigned int producer, unsigned int precision, int ts,
               unsigned int addr, unsigned int arg, unsigned int parentId, const unsigned char* ext, unsigned int extBytes)
{
    long long t;
    if (!SeTlActive) return 0;
    t = TickOf(ts);
    return Append(kind, track, producer, precision, SE_TL_F_MARKER, t, t, 0, parentId, addr, arg, ext, extBytes, 0);
}

/* ---- slots ---- */
static void SlotWrite(TlSlot* s, unsigned int endPrecision, long long endTick, unsigned int flags, int reserve)
{
    if (endTick < s->startTick) endTick = s->startTick;
    Append(s->kind, s->track, s->producer, SE_TL_PRECISION(s->startPrecision, endPrecision), s->flags | flags,
           s->startTick, endTick, s->spanId, s->parentId, s->addr, s->arg, s->ext, s->extBytes, reserve);
    s->open = 0;
}

static unsigned int SlotOpenAt(unsigned int slot, unsigned int kind, unsigned int track, unsigned int producer,
                               unsigned int startPrecision, long long tick, unsigned int flags,
                               unsigned int addr, unsigned int arg, unsigned int parentId)
{
    TlSlot* s;
    if (!SeTlActive || slot >= SE_TL_SLOT_COUNT || track >= SE_TL_TRACK_LIMIT || !(SeTlTrackMask & (1u << track))) return 0;
    s = &eSlot[slot];
    /* Two opens with no close between them means the close was not observed. */
    if (s->open) SlotWrite(s, SE_TL_PREC_UNKNOWN, tick, SE_TL_F_CLOSED_BY_LOSS, 0);
    if (!SeTlActive) return 0;
    s->open = 1;
    s->kind = kind; s->track = track; s->producer = producer; s->startPrecision = startPrecision;
    s->flags = flags; s->addr = addr; s->arg = arg; s->parentId = parentId;
    s->startTick = tick;
    s->extBytes = 0;
    s->spanId = eNextSpanId++;
    if (!eNextSpanId) eNextSpanId = 1;
    return s->spanId;
}

unsigned int SeTlSlotOpen(unsigned int slot, unsigned int kind, unsigned int track, unsigned int producer,
                          unsigned int startPrecision, int ts, unsigned int addr, unsigned int arg, unsigned int parentId)
{
    if (!SeTlActive) return 0;
    return SlotOpenAt(slot, kind, track, producer, startPrecision, TickOf(ts), 0, addr, arg, parentId);
}

unsigned int SeTlSlotOpenAtStart(unsigned int slot, unsigned int kind, unsigned int track, unsigned int producer,
                                 unsigned int addr, unsigned int arg)
{
    return SlotOpenAt(slot, kind, track, producer, SE_TL_PREC_UNKNOWN, 0, SE_TL_F_OPEN_AT_START, addr, arg, 0);
}

void SeTlSlotSetExt(unsigned int slot, const unsigned char* ext, unsigned int extBytes)
{
    if (slot >= SE_TL_SLOT_COUNT || !eSlot[slot].open || (extBytes & 7u) || extBytes > sizeof(eSlot[slot].ext)) return;
    if (extBytes) memcpy(eSlot[slot].ext, ext, extBytes);
    eSlot[slot].extBytes = extBytes;
}

void SeTlSlotSetArg(unsigned int slot, unsigned int arg)
{
    if (slot < SE_TL_SLOT_COUNT && eSlot[slot].open) eSlot[slot].arg = arg;
}

void SeTlSlotClose(unsigned int slot, unsigned int endPrecision, int ts, unsigned int flags)
{
    if (!SeTlActive || slot >= SE_TL_SLOT_COUNT || !eSlot[slot].open) return;
    SlotWrite(&eSlot[slot], endPrecision, TickOf(ts), flags, 0);
}

unsigned int SeTlSlotSpanId(unsigned int slot)
{
    return (slot < SE_TL_SLOT_COUNT && eSlot[slot].open) ? eSlot[slot].spanId : 0;
}

/* ---- function stacks ---- */
static void FuncWriteTop(unsigned int cpu, long long endTick, unsigned int flags, int reserve)
{
    const unsigned int d = eFuncDepth[cpu] - 1u;
    const TlFunc* f = &eFunc[cpu][d];
    const unsigned int track = SE_TL_TRACK_CPU_FUNC(cpu);
    const long long start = f->startTick;
    Append(SE_TL_KIND_FUNCTION, track, track, SE_TL_PRECISION(SE_TL_PREC_EXACT, flags ? SE_TL_PREC_UNKNOWN : SE_TL_PREC_EXACT),
           f->flags | flags, start, endTick < start ? start : endTick, f->spanId, d ? eFunc[cpu][d - 1u].spanId : 0,
           f->entry, f->callSite, 0, 0, reserve);
    /* Running out of space seals the capture from inside Append, which empties the stack. */
    if (eFuncDepth[cpu]) eFuncDepth[cpu]--;
}

static void FuncCloseAll(unsigned int cpu, long long tick, unsigned int flags, int reserve)
{
    while (eFuncDepth[cpu]) FuncWriteTop(cpu, tick, flags, reserve);
}

unsigned int SeTlFuncDepth(unsigned int cpu) { return cpu < 2u ? eFuncDepth[cpu] : 0; }

void SeTlFuncLost(unsigned int cpu, int ts, unsigned int reason)
{
    const unsigned int track = SE_TL_TRACK_CPU_FUNC(cpu);
    long long tick;
    if (!SeTlActive || cpu >= 2u || !(SeTlTrackMask & (1u << track))) return;
    tick = TickOf(ts);
    eHdrFlags |= SE_TL_HDR_F_FUNC_GAPS;
    FuncCloseAll(cpu, tick, SE_TL_F_CLOSED_BY_LOSS, 0);
    if (!SeTlActive) return;
    /* One gap at a time: a second loss inside a gap leaves the first reason standing. */
    if (!eSlot[SE_TL_SLOT_FUNC_GAP(cpu)].open)
        SlotOpenAt(SE_TL_SLOT_FUNC_GAP(cpu), SE_TL_KIND_FUNCTION_GAP, track, track, SE_TL_PREC_EXACT, tick, 0, 0, reason, 0);
}

void SeTlFuncCall(unsigned int cpu, int ts, unsigned int entry, unsigned int callSite, unsigned int flags)
{
    const unsigned int track = SE_TL_TRACK_CPU_FUNC(cpu);
    TlFunc* f;
    long long tick;
    if (!SeTlActive || cpu >= 2u || !(SeTlTrackMask & (1u << track))) return;
    tick = TickOf(ts);
    if (eSlot[SE_TL_SLOT_FUNC_GAP(cpu)].open)
    {
        /* The first call seen after a gap ends it and starts a stack from an unknown root. */
        SlotWrite(&eSlot[SE_TL_SLOT_FUNC_GAP(cpu)], SE_TL_PREC_EXACT, tick, 0, 0);
        if (!SeTlActive) return;
    }
    else if (eFuncDepth[cpu] >= SE_TL_FUNC_DEPTH)
    {
        /* Schema section 8, function depth overflow: this call is not pushed. */
        SeTlFuncLost(cpu, ts, SE_TL_GAP_DEPTH);
        return;
    }
    f = &eFunc[cpu][eFuncDepth[cpu]++];
    f->spanId = eNextSpanId++;
    if (!eNextSpanId) eNextSpanId = 1;
    f->entry = entry;
    f->callSite = callSite;
    f->flags = flags;
    f->startTick = tick;
}

void SeTlFuncReturn(unsigned int cpu, int ts)
{
    if (!SeTlActive || cpu >= 2u || !eFuncDepth[cpu]) return;   /* a return from an unknown root closes nothing */
    FuncWriteTop(cpu, TickOf(ts), 0, 0);
}

/* ------------------------------------------------------------------------------------------------------
 * Emulate thread: frames and sealing
 * ---------------------------------------------------------------------------------------------------- */
/* Records from `off` on were written in a frame whose end was not yet known. Now it is: each record whose
 * end reaches `frameEnd` belongs to the next frame (section 7, frame assignment). */
static void ReassignFrom(unsigned long long off, long long frameEnd, unsigned int nextIndex)
{
    while (off < eRecBytes)
    {
        unsigned char* p = eRec + off;
        if ((long long)SeTlGet64(p + 24) >= frameEnd && SeTlGet32(p + 12) + 1u == nextIndex) SeTlPut32(p + 12, nextIndex);
        off += SE_TL_RECORD_BASE_LEN + 8u * (unsigned long long)p[3];
    }
}

/* The capture ends at `captureEnd`, in descriptor `lastIndex`. A record reaching past it is clipped and
 * flagged, and none may name a later descriptor. */
static void ClipFrom(unsigned long long off, long long captureEnd, unsigned int lastIndex)
{
    while (off < eRecBytes)
    {
        unsigned char* p = eRec + off;
        if ((long long)SeTlGet64(p + 24) > captureEnd)
        {
            if ((long long)SeTlGet64(p + 16) > captureEnd) SeTlPut64(p + 16, (unsigned long long)captureEnd);
            SeTlPut64(p + 24, (unsigned long long)captureEnd);
            SeTlPut16(p + 4, SeTlGet16(p + 4) | SE_TL_F_CLOSED_BY_END);
        }
        if (SeTlGet32(p + 12) != SE_TL_NO_FRAME && SeTlGet32(p + 12) > lastIndex) SeTlPut32(p + 12, lastIndex);
        off += SE_TL_RECORD_BASE_LEN + 8u * (unsigned long long)p[3];
    }
}

static void WriteDesc(unsigned int index, unsigned int lengthCycles, unsigned int extraFlags)
{
    SeTlFrameDesc d;
    d.frameNo = eFrameInfo.frameNo;
    d.timelineId = eFrameInfo.timelineId;
    d.flags = (eFrameInfo.flags & (SE_TL_FRAME_F_PAL | SE_TL_FRAME_F_INTERLACED)) | extraFlags;
    if (index && eFrameInfo.clockDivisor != ePrevDivisor) d.flags |= SE_TL_FRAME_F_DIV_CHANGED;
    d.startTick = eFrameStart;
    d.lengthCycles = lengthCycles;
    d.clockDivisor = eFrameInfo.clockDivisor;
    d.masterClockHz = eFrameInfo.masterClockHz;
    SeTlWriteFrameDesc(DescAt(index), &d);
}

/* Closes what is open, lays out the blob and publishes it. Emulate thread, from Armed or Recording. */
static void Finalize(unsigned int reason)
{
    SeTlHeader h;
    unsigned char* blob;
    unsigned int descCount = 0, i, cpu, closeFlags = SE_TL_F_CLOSED_BY_END;
    long long captureEnd = 0;
    unsigned long long total;

    eSealing = 1;
    TL_LOCK();
    if (sState == SE_TL_STATE_ARMED || sState == SE_TL_STATE_RECORDING) sState = SE_TL_STATE_FINALIZING;
    TL_UNLOCK();

    if (reason == SE_TL_END_STATE_LOAD || reason == SE_TL_END_MACHINE_RESET) closeFlags |= SE_TL_F_CLOSED_BY_RESET;
    if (reason == SE_TL_END_BUFFER_FULL) closeFlags |= SE_TL_F_CLOSED_NO_SPACE;

    if (eBuf)
    {
        if (eInFrame)
        {
            /* Sealed inside a frame: it is recorded as partial, as long as what was recorded in it. */
            long long len = eFrameMaxTs > 0 ? eFrameMaxTs : 0;
            if (eMaxTick - eFrameStart > len) len = eMaxTick - eFrameStart;
            WriteDesc(eFrames, (unsigned int)len, SE_TL_FRAME_F_PARTIAL);
            captureEnd = eFrameStart + len;
            descCount = eFrames + 1u;
            eDescCount = descCount;
            eHdrFlags |= SE_TL_HDR_F_PARTIAL_LAST;
            eCarryOut[0] = eCarryOut[1] = 0;
            eInFrame = 0;
            ClipFrom(eFrameRecOff, captureEnd, descCount - 1u);
        }
        else
        {
            descCount = eFrames;
            captureEnd = eFrameStart;   /* already advanced past the last complete frame */
            if (descCount) ClipFrom(ePrevFrameRecOff, captureEnd, descCount - 1u);
        }
        if (sBeforeSealCb && SeTlActive) sBeforeSealCb();
        /* Children first, so the order within a producer stays append order with ends not decreasing. */
        for (cpu = 0; cpu < 2u; cpu++) FuncCloseAll(cpu, captureEnd, closeFlags, 1);
        for (i = 0; i < SE_TL_SLOT_COUNT; i++)
        {
            TlSlot* s = &eSlot[i];
            if (!s->open) continue;
            if (s->startTick > captureEnd) s->startTick = captureEnd;
            SlotWrite(s, SE_TL_PREC_UNKNOWN, captureEnd, closeFlags, 1);
        }
        /* The descriptor area was sized for every requested frame; close the gap a shorter capture leaves. */
        if (descCount < eDescCap && eRecBytes)
            memmove(eBuf + SE_TL_HEADER_LEN + (unsigned long long)descCount * SE_TL_FRAME_DESC_LEN, eRec, (size_t)eRecBytes);
        blob = eBuf;
    }
    else
    {
        blob = eEmpty;
        eRecBytes = eRecCount = 0;
    }
    SeTlActive = 0;

    total = SE_TL_HEADER_LEN + (unsigned long long)descCount * SE_TL_FRAME_DESC_LEN + eRecBytes;
    memset(&h, 0, sizeof(h));
    h.schemaVersion = SE_TL_SCHEMA_VERSION;
    h.headerLen = SE_TL_HEADER_LEN;
    h.captureId = eCaptureId;
    h.requestId = eReqId;
    h.modeRequested = eReqMode;
    h.modeActual = SeTlModeActual;
    h.cacheMode = eCacheMode;
    h.terminalReason = reason;
    h.flags = eHdrFlags;
    h.trackMask = SeTlTrackMask;
    h.frameDescLen = SE_TL_FRAME_DESC_LEN;
    h.frameDescCount = descCount;
    h.recordBaseLen = SE_TL_RECORD_BASE_LEN;
    h.recordCount = eRecCount;
    h.recordBytes = eRecBytes;
    h.totalLen = total;
    h.runId = sRunId;
    h.timelineId = eTimelineId;
    h.patchId = sPatchId;
    h.triggerKind = SE_TL_TRIGGER_FRAME;
    h.triggerFrameIndex = SE_TL_NO_FRAME;
    h.cpuCarryIn[0] = eCarryIn[0]; h.cpuCarryIn[1] = eCarryIn[1];
    h.cpuCarryOut[0] = eCarryOut[0]; h.cpuCarryOut[1] = eCarryOut[1];
    SeTlWriteHeader(blob, &h);
    SeTlPut32(blob + 96, SeTlCrc32(0, blob, total));

    TL_LOCK();
    /* A cancellation that arrived meanwhile wins: the storage is released at the next gate. */
    if (sState == SE_TL_STATE_FINALIZING && sCaptureId == eCaptureId)
    {
        sBlob = blob;
        sPubTotalLen = total;
        sPubRecordBytes = eRecBytes;
        sPubFrames = (eHdrFlags & SE_TL_HDR_F_PARTIAL_LAST) ? descCount - 1u : descCount;
        sPubReason = reason;
        sState = SE_TL_STATE_READY;
    }
    TL_UNLOCK();
    eSealing = 0;
}

/* Takes the accepted Begin and starts recording. Emulate thread, lock not held. */
static void StartRecording(const SeTlFrameInfo* info)
{
    unsigned int frames, limit, mask, mode, id, reqId;
    unsigned long long size;

    TL_LOCK();
    if (sState != SE_TL_STATE_ARMED) { TL_UNLOCK(); return; }
    id = sCaptureId; reqId = sReqId; mode = sReqMode; mask = sReqTrackMask; frames = sReqFrames; limit = sReqByteLimit;
    TL_UNLOCK();

    EmuDropStorage();
    eCaptureId = id; eReqId = reqId; eReqMode = mode; eReqFrames = frames;
    eRecLimit = limit;
    eDescCap = frames + 1u;
    eRecBytes = eRecCount = 0;
    eFrameRecOff = ePrevFrameRecOff = 0;
    eFrames = 0;
    eDescCount = 0;
    eFrameStart = 0;
    eMaxTick = 0;
    eHdrFlags = 0;
    eNextSpanId = 1;
    eCacheMode = info->cacheMode;
    eTimelineId = info->timelineId;
    eCarryIn[0] = info->cpuTs[0]; eCarryIn[1] = info->cpuTs[1];
    eCarryOut[0] = eCarryOut[1] = 0;
    ePrevDivisor = info->clockDivisor;
    memset(eOrdinal, 0, sizeof(eOrdinal));
    memset(eSlot, 0, sizeof(eSlot));
    eFuncDepth[0] = eFuncDepth[1] = 0;
    SeTlTrackMask = mask;
    SeTlModeActual = mode;

    size = SE_TL_HEADER_LEN + (unsigned long long)eDescCap * SE_TL_FRAME_DESC_LEN + eRecLimit + SE_TL_CONTROL_RESERVE;
    eBuf = (unsigned char*)malloc((size_t)size);
    if (!eBuf) { Finalize(SE_TL_END_INTERNAL); return; }
    eRec = eBuf + SE_TL_HEADER_LEN + (unsigned long long)eDescCap * SE_TL_FRAME_DESC_LEN;

    TL_LOCK();
    if (sState == SE_TL_STATE_ARMED && sCaptureId == id) sState = SE_TL_STATE_RECORDING;
    TL_UNLOCK();
    SeTlActive = 1;
}

/* Acknowledges a cancellation, and reports whether a capture is waiting to start or was asked to stop. */
static void Sync(int* armed, int* stop)
{
    int drop = 0;
    TL_LOCK();
    if (sState == SE_TL_STATE_CANCELLING)
    {
        /* The storage is only ever freed here, on the thread that writes it. */
        drop = 1;
        sState = SE_TL_STATE_IDLE;
        sCaptureId = 0;
        sStopRequested = 0;
    }
    *armed = (sState == SE_TL_STATE_ARMED);
    *stop = sStopRequested && (sState == SE_TL_STATE_ARMED || sState == SE_TL_STATE_RECORDING);
    TL_UNLOCK();
    if (drop) EmuDropStorage();
}

/* An Armed capture ends before it starts (a load or reset): sealed empty with that reason. */
static void SealArmed(unsigned int reason)
{
    EmuDropStorage();
    TL_LOCK();
    eCaptureId = sCaptureId; eReqId = sReqId; eReqMode = sReqMode;
    SeTlModeActual = sReqMode; SeTlTrackMask = sReqTrackMask;
    TL_UNLOCK();
    eHdrFlags = 0; eRecBytes = eRecCount = 0;
    eCarryIn[0] = eCarryIn[1] = eCarryOut[0] = eCarryOut[1] = 0;
    eCacheMode = 0; eTimelineId = 0;
    Finalize(reason);
}

void SeTlEmuHaltGate(void)
{
    int armed, stop;
    Sync(&armed, &stop);
    /* Stopped before it started: seal the empty capture now, not at a frame that may never come. */
    if (armed && stop) SealArmed(SE_TL_END_STOPPED);
}

void SeTlEmuFrameBegin(const SeTlFrameInfo* info)
{
    int armed, stop;
    Sync(&armed, &stop);
    if (armed)
    {
        if (stop) { SealArmed(SE_TL_END_STOPPED); return; }
        StartRecording(info);
        if (!SeTlActive) return;
        eFrameInfo = *info;
        eInFrame = 1;
        eFrameMaxTs = 0;
        if (sSeedCb) sSeedCb();
        return;
    }
    if (!SeTlActive) return;
    eFrameInfo = *info;
    eInFrame = 1;
    eFrameMaxTs = 0;
}

void SeTlEmuFrameClose(int endTs, const int cpuCarry[2])
{
    int armed, stop;
    long long frameEnd;
    if (SeTlActive && eInFrame)
    {
        const unsigned int len = endTs > 0 ? (unsigned int)endTs : 0u;
        WriteDesc(eFrames, len, 0);
        frameEnd = eFrameStart + (long long)len;
        ReassignFrom(eFrameRecOff, frameEnd, eFrames + 1u);
        ePrevDivisor = eFrameInfo.clockDivisor;
        ePrevFrameRecOff = eFrameRecOff;
        eFrameRecOff = eRecBytes;
        eFrames++;
        eDescCount = eFrames;
        eFrameStart = frameEnd;
        eInFrame = 0;
        eCarryOut[0] = cpuCarry ? cpuCarry[0] : 0;
        eCarryOut[1] = cpuCarry ? cpuCarry[1] : 0;
        TL_LOCK();
        if (sState == SE_TL_STATE_RECORDING && sCaptureId == eCaptureId) { sPubFrames = eFrames; sPubRecordBytes = eRecBytes; }
        TL_UNLOCK();
    }
    Sync(&armed, &stop);
    if (!SeTlActive)
    {
        if (armed && stop) SealArmed(SE_TL_END_STOPPED);
        return;
    }
    if (eFrames >= eReqFrames) Finalize(SE_TL_END_FRAME_LIMIT);
    else if (stop) Finalize(SE_TL_END_STOPPED);
}

static void Interrupted(unsigned int reason, int nowTs)
{
    int armed, stop;
    Sync(&armed, &stop);
    if (SeTlActive)
    {
        if (eInFrame && nowTs > eFrameMaxTs) eFrameMaxTs = nowTs;
        Finalize(reason);
    }
    else if (armed) SealArmed(reason);
}

void SeTlEmuMachineReset(void) { Interrupted(SE_TL_END_MACHINE_RESET, 0); }
void SeTlEmuStateLoaded(int nowTs) { Interrupted(SE_TL_END_STATE_LOAD, nowTs); }
