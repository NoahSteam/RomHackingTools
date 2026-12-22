/* Saturn Explorer -- timeline profiler recorder: the capture state machine and the bounded builder of the
 * capture blob (Docs/ProfilerTimelineSchema.md, Docs/ProfilerTimelinePlan.md section 4). No sockets and no
 * emulator types: the export server calls the control half, the glue calls the emulate-thread half.
 *
 * Threads. The control functions may be called from any thread. The SeTlEmu* and recording functions are
 * called only from the emulate thread, which alone writes recorder storage and moves the state out of
 * Armed, Recording and Finalizing. Values the two sides share are read and written under the lock given to
 * SeTlSetLock; nothing on a recording path takes it.
 */
#ifndef SE_TIMELINE_CAPTURE_H
#define SE_TIMELINE_CAPTURE_H

#include "SeTimeline.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SE_TL_MAX_CONN 16u   /* connection ids are 0 .. SE_TL_MAX_CONN - 1 */

/* ---- set-up (before any other call, or while Idle) ---- */
void SeTlSetLock(void (*lock)(void), void (*unlock)(void));
/* supportedTracks: bit n = track n. functions: non-zero when Hardware + functions mode can be produced. */
void SeTlSetSupport(unsigned int supportedTracks, int functions);
void SeTlSetIdentity(unsigned long long runId, unsigned int patchId);
/* seed: called on the emulate thread when Recording starts, at tick 0, so producers can open the spans
 * that are already in progress (SeTlSlotOpenAtStart). beforeSeal: called before the recorder closes what
 * is still open, so producers can refresh the extension a slot will be closed with (SeTlSlotSetExt). */
void SeTlSetCallbacks(void (*seed)(void), void (*beforeSeal)(void));
/* Test hook: frees everything and returns to Idle with no memory of connections. Not for a running capture
 * on another thread. */
void SeTlResetAll(void);

/* ---- control half ---- */
/* Each returns an SE_TL_RES_* and records it as the connection's last result. A request repeated with the
 * same requestId on the same connection returns the first result and does nothing more. */
unsigned int SeTlBegin(unsigned int conn, const SeTlRequest* req, unsigned int* captureId);
unsigned int SeTlStop(unsigned int conn, unsigned int requestId, unsigned int captureId);
unsigned int SeTlCancel(unsigned int conn, unsigned int requestId, unsigned int captureId);
unsigned int SeTlRelease(unsigned int conn, unsigned int requestId, unsigned int captureId);
void SeTlGetStatus(unsigned int conn, SeTlStatus* out);
/* Copies up to maxLen bytes of the sealed blob at `offset` into `dst` and fills `hdr` (always, including on
 * failure, when length is 0). */
void SeTlRead(unsigned int conn, unsigned int captureId, unsigned long long offset, unsigned int maxLen,
              unsigned char* dst, SeTlChunkHeader* hdr);
/* The connection went away: its capture is cancelled and its request memory is forgotten. */
void SeTlDisconnect(unsigned int conn);

/* ---- emulate-thread half: frame lifecycle ---- */
typedef struct SeTlFrameInfo
{
    unsigned long long frameNo;
    unsigned int timelineId;
    unsigned int flags;           /* SE_TL_FRAME_F_PAL, SE_TL_FRAME_F_INTERLACED */
    unsigned int clockDivisor, masterClockHz;
    unsigned int cacheMode;
    int cpuTs[2];                 /* each CPU's frame-relative timestamp now; 0 for a powered-off slave */
} SeTlFrameInfo;

/* The begin hook: at a frame start, after a pending load or whole-machine reset and once the frame's clock
 * is known. Starts an Armed capture, and starts the next frame of a running one. */
void SeTlEmuFrameBegin(const SeTlFrameInfo* info);
/* The frame closed at endTs (the pre-rebase end_ts). cpuCarry: each CPU's timestamp minus endTs. */
void SeTlEmuFrameClose(int endTs, const int cpuCarry[2]);
/* A whole-machine reset is about to run at a frame start (before the begin hook). */
void SeTlEmuMachineReset(void);
/* A state load or rewind succeeded. nowTs: the frame-relative time it happened at. */
void SeTlEmuStateLoaded(int nowTs);
/* Called while halted and at frame boundaries: acknowledges a cancellation and seals a capture stopped
 * before it started, so neither waits for a frame that may never finish. */
void SeTlEmuHaltGate(void);

/* ---- emulate-thread half: recording ---- */
/* Non-zero while a capture is Recording. Hooks test this (and SeTlTrackMask) before calling anything. */
extern int SeTlActive;
extern unsigned int SeTlTrackMask;
extern unsigned int SeTlModeActual;

/* A marker. ext/extBytes: pre-encoded extensions (a multiple of 8 bytes) or 0. Returns 0 if not written. */
int SeTlMarker(unsigned int kind, unsigned int track, unsigned int producer, unsigned int precision, int ts,
               unsigned int addr, unsigned int arg, unsigned int parentId, const unsigned char* ext, unsigned int extBytes);

/* Open spans other than functions live in numbered slots, one per thing that can be open at once. */
#define SE_TL_SLOT_CPU_STATE(cpu)   (0u + (unsigned)(cpu))
#define SE_TL_SLOT_FUNC_GAP(cpu)    (2u + (unsigned)(cpu))
#define SE_TL_SLOT_VDP1             4u
#define SE_TL_SLOT_SCU_DMA(level)   (5u + (unsigned)(level))
#define SE_TL_SLOT_SCU_DSP          8u
#define SE_TL_SLOT_DMAC(cpu, ch)    (9u + 2u * (unsigned)(cpu) + (unsigned)(ch))   /* 9 .. 12 */

/* Returns the span id, or 0 when nothing was opened. A slot still open is closed first, flagged as lost. */
unsigned int SeTlSlotOpen(unsigned int slot, unsigned int kind, unsigned int track, unsigned int producer,
                          unsigned int startPrecision, int ts, unsigned int addr, unsigned int arg, unsigned int parentId);
/* A span already in progress when recording starts: start tick 0, flag open-at-start, start unknown. */
unsigned int SeTlSlotOpenAtStart(unsigned int slot, unsigned int kind, unsigned int track, unsigned int producer,
                                 unsigned int addr, unsigned int arg);
/* The extension the slot's record is written with, at close or at seal. */
void SeTlSlotSetExt(unsigned int slot, const unsigned char* ext, unsigned int extBytes);
void SeTlSlotSetArg(unsigned int slot, unsigned int arg);
/* The end is the later of ts and the span's start. flags are OR-ed into the record's. */
void SeTlSlotClose(unsigned int slot, unsigned int endPrecision, int ts, unsigned int flags);
unsigned int SeTlSlotSpanId(unsigned int slot);   /* 0 when closed */

/* Function spans, one stack per CPU. */
void SeTlFuncCall(unsigned int cpu, int ts, unsigned int entry, unsigned int callSite, unsigned int flags);
void SeTlFuncReturn(unsigned int cpu, int ts);
/* Observation of this CPU's calls is lost (a foreign callback owner, an exception, a reset): every open
 * function span closes here flagged as lost and a FunctionGap opens with `reason`, until the next call. */
void SeTlFuncLost(unsigned int cpu, int ts, unsigned int reason);
unsigned int SeTlFuncDepth(unsigned int cpu);

#ifdef __cplusplus
}
#endif

#endif /* SE_TIMELINE_CAPTURE_H */
