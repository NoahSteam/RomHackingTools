// FrameRecorder — a rolling, in-memory recording of live Saturn memory so the
// user can pause and scrub back through recent frames. Capture() runs on the UI
// thread and only does the fast raw region reads, then hands the frame to a
// background worker that LZ-compresses it (FrameLz) and pushes it into a ring
// buffer bounded by a memory budget + frame count. Keeping compression off the UI
// thread is essential: compressing ~3 MB/frame inline stalls the live view.
// Select() rebuilds a se_data_source over a chosen frame so the core can re-render
// it exactly like a live snapshot. Native only (paired with live mode).
#pragma once

#include <atomic>
#include <map>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "saturnexplorer/SaturnExplorer.h"

#include "FrameEdits.h"
#include "FrameLz.h"

namespace sfe
{

class FrameRecorder
{
public:
    FrameRecorder();
    ~FrameRecorder();

    FrameRecorder(const FrameRecorder&) = delete;
    FrameRecorder& operator=(const FrameRecorder&) = delete;

    // One captured region: its LZ blob plus the original (decompressed) length.
    struct Region
    {
        std::vector<uint8_t> lz;
        size_t               rawSize = 0;
    };

    struct Frame
    {
        uint64_t frameNumber = 0;
        // The machine-state timeline the capture was taken on (0 = not stated). A frame number alone
        // repeats across timelines (a rewind replays them), so anything that pairs a recorded frame
        // with another source's data -- the Profiler's per-frame records -- needs both.
        uint32_t timelineId = 0;
        Region   vdp1Vram, vdp2Vram, cram, wramLow, wramHigh, vdp1Fb, soundRam;
        std::vector<uint16_t> vdp1Regs;   // by hw offset >> 1; empty = the frame had none
        std::vector<uint16_t> vdp2Regs;
        se_sh2_regs sh2[2] = {};          // [0] master, [1] slave (Assembly panel)
        bool        hasSh2[2] = { false, false };
        se_scsp_slot slots[SE_SCSP_SLOT_COUNT] = {};   // decoded voices (Sound panel)
        int          slotCount = 0;
        // Savestate rewind (v16): the delta/keyframe block for this frame, attached later (the
        // emulator's diff worker lags). A delta needs its keyframe frame (baseKeyframe) still
        // resident to reconstruct. Empty until attached.
        std::vector<uint8_t> state;
        uint8_t   stateKind = 0;          // SE_LIVE_STATE_KIND_*
        uint64_t  baseKeyframe = 0;
        uint32_t  stateFullLen = 0;       // decoded full-state size
        bool      hasState = false;
        size_t   bytes = 0;               // compressed footprint of this frame (incl. state blob)
    };

    // The decompressed regions of one frame: what the data-source callbacks read from.
    struct Scratch
    {
        std::vector<uint8_t> vdp1, vdp2, cram, wramLow, wramHigh, vdp1Fb, soundRam;
    };

    // Decompress every region of 'f' into 'out'; false if any of them did not decode. Every
    // region is attempted even after a failure, so none is left holding the frame decompressed
    // into it last. Pure and static: the recorder has no seam through which a stored blob can
    // be corrupted, so this is where a test can pose a frame that does not decode.
    static bool DecompressFrame(const Frame& f, Scratch& out);

    // The default ring byte ceiling, a backstop behind the frame cap that is the effective
    // limit.
    //
    // uint64_t rather than size_t because 4 GiB truncates to 0 in a 32-bit size_t, and a
    // ceiling of 0 evicts everything but the newest frame. That alone is not enough to make the
    // backstop work at both widths, though: mBytes is a size_t, so on a 32-bit target it can
    // never exceed 4 GiB and a 4 GiB ceiling would simply never fire. Half the address space is
    // a limit a 32-bit mBytes can actually reach.
    static const uint64_t kDefaultMaxBytes =
        sizeof(size_t) >= 8 ? 4ull * 1024u * 1024u * 1024u : 2ull * 1024u * 1024u * 1024u;

    // Cap the ring to at most 'maxFrames' frames and 'maxBytes' of compressed footprint.
    void Configure(size_t maxFrames, uint64_t maxBytes = kDefaultMaxBytes);

    // Read the context's current frame (raw) and queue it for background
    // compression. Fast: only the region reads happen on the calling (UI) thread.
    // If the compressor is behind, the frame is dropped rather than blocking.
    void Capture(se_context* ctx, uint64_t frameNumber, uint32_t timelineId = 0);

    size_t   Count() const;
    uint64_t FrameNumber(size_t i) const;
    // The timeline Capture() was told frame i belongs to (0 = unknown or no such frame).
    uint32_t FrameTimeline(size_t i) const;
    size_t   BytesUsed() const;

    // Build a data source over frame i. The decompressed regions live in this
    // recorder's scratch and stay valid until the next Select() call. Returns
    // false if i is out of range, or if any of the frame's compressed regions failed to decode.
    //
    // Refusing such a frame rather than showing it with the undecodable parts zeroed is the
    // whole contract here: zeros are indistinguishable from memory the emulator really
    // recorded, so the memory view, RAM search and renderer would all present invented data as
    // fact. Every other comment about zeroing in this component is in service of this one.
    // The caller creates a context from *out.
    // When an edit sink is set (SetEditSink), the source is writable: edits made
    // against the scrubbed frame are forwarded to the sink as pending pokes.
    bool Select(size_t i, se_data_source* out);

    // Select the frame whose number is exactly 'frameNo'. The lookup and the decompress happen under
    // one lock, so a frame the worker evicts a moment earlier is refused rather than replaced by
    // whatever now sits at its old index. 'outIndex' (optional) gets the index it was found at.
    bool SelectFrame(uint64_t frameNo, size_t* outIndex, se_data_source* out);

    // A recorded frame decoded for reading: its regions and register images. The recorder's own
    // selection (Select) is one; a caller can decode another (DecodeFrame) and read it through a context
    // of its own (ReadOnlySource), leaving the selection -- the frame on screen -- untouched.
    struct DecodedFrame
    {
        Scratch               scratch;
        uint64_t              frameNumber = 0;
        uint32_t              timeline = 0;
        std::vector<uint16_t> vdp1Regs, vdp2Regs;   // by hw offset >> 1; empty = the frame had none
        se_sh2_regs           sh2[2] = {};
        bool                  hasSh2[2] = { false, false };
        se_scsp_slot          slots[SE_SCSP_SLOT_COUNT] = {};
        int                   slotCount = 0;
        FrameRecorder*        owner = nullptr;      // the recorder whose selection this is (its edit sink)
    };

    // Decode the frame numbered 'frameNo' into 'out', as recorded (no edits laid over it). False when it
    // is not in the ring or does not decode.
    bool DecodeFrame(uint64_t frameNo, DecodedFrame& out) const;
    // A read-only data source over 'f', which must outlive the context made from it.
    static void ReadOnlySource(const DecodedFrame& f, se_data_source* out);

    // The frame recorded just before the one numbered 'frameNo', or 0 when that is the oldest in the
    // ring or not in it. It is frameNo - 1 unless the recorder dropped frames in between. Within one
    // Generation() the ring only ever holds a continuous history: a jump the app did not record clears
    // it, and Play From Here keeps the frame it resumes from and drops the ones after, so the frame
    // before is the real predecessor even across that resume's change of timeline.
    uint64_t PreviousFrameOf(uint64_t frameNo) const;
    // Decompress that frame's regions into 'out' (a caller's buffer); 'prevFrame' gets its number.
    bool DecompressPrevious(uint64_t frameNo, Scratch& out, uint64_t* prevFrame) const;
    // Moves on every Clear() and TruncateAfter(): a frame number and timeline name the same recorded
    // bytes only within one generation (a reconnect or a new run reuses both). For caches of decoded frames.
    uint64_t Generation() const { return mGeneration.load(std::memory_order_acquire); }

    // Index of the frame numbered exactly 'frameNo', or -1 when it is not (or no longer) in the ring.
    // An answer is only as fresh as the call: to act on a frame, name it with SelectFrame.
    int IndexOfFrame(uint64_t frameNo) const;

    // The frame number of what the last successful Select() decompressed; 0 if that Select was
    // refused or nothing is selected. Use this, not FrameNumber(index), to name the frame in the
    // scratch: the ring evicts from the front, so an index goes stale. UI thread only.
    uint64_t SelectedFrameNumber() const { return mSel.frameNumber; }
    // The timeline stamped on that same frame (0 = unknown). With the number it is the frame's key.
    uint32_t SelectedFrameTimeline() const { return mSel.timeline; }

    // True when the ring holds the frame numbered 'frameNo' that was captured on 'timeline'. One
    // lookup under the lock: how App reconciles per-frame edits with what the ring still holds.
    bool HasFrame(uint64_t frameNo, uint32_t timeline) const;

    // Lay one frame's edits over the frame the last Select()/SelectFrame() decompressed, so the data
    // source built next reads the recorded bytes WITH that frame's edits. Done on the scratch rather
    // than by writing through the scrub context: no write sink fires (nothing is staged twice) and
    // the core derives its image once. Bytes outside what the frame holds are skipped.
    void OverlaySelected(const FrameEdits& edits);

    // --- Savestate rewind (v16) ---
    // Take a received savestate block, matched to its frame by number. A block is refused if its
    // payload does not decode to exactly 'fullLen' bytes (a corrupt one is never stored).
    //
    // A block can arrive before or after its frame is in the ring. Frames are published by a
    // worker thread, and the front end sees only some of the emulator's frames, so a block is
    // often ahead of the frame it belongs to: those wait (a bounded few) and attach when the
    // frame lands. A block for a frame older than the ring's newest that is not in it is for a
    // frame that was never recorded, and is dropped.
    //
    // Keyframes are kept apart from the frames. A delta is the difference against its keyframe,
    // and the keyframe's own frame is no more likely to have been recorded than any other, so
    // tying the two together left most deltas with nothing to be reconstructed from.
    void AttachStateBlock(uint64_t frameNumber, uint8_t kind, uint64_t baseKeyframe,
                          uint32_t fullLen, const uint8_t* payload, size_t len);
    // Reconstruct the full emulator savestate for frame i into 'out' (keyframe, or keyframe +
    // delta). Returns false if frame i has no block yet, or its keyframe was evicted.
    bool ReconstructState(size_t i, std::vector<uint8_t>& out) const;
    // True if frame i can currently be resumed-from (its block + keyframe are resident).
    bool CanReconstruct(size_t i) const;
    // Where the savestate stream stands, so the UI can say why a frame is not resumable instead
    // of only that it is not. The three counters run since the last Clear().
    struct StateStats
    {
        size_t   frames = 0;        // frames in the ring
        size_t   withState = 0;     // ... that have a block attached
        size_t   resumable = 0;     // ... whose block and keyframe are both resident
        size_t   keyframes = 0;     // keyframe blocks held
        size_t   waiting = 0;       // blocks waiting for their frame to be published
        uint64_t received = 0;      // blocks handed to AttachStateBlock
        uint64_t invalid = 0;       // ... refused as corrupt
        uint64_t noFrame = 0;       // ... dropped: their frame was never recorded
        uint64_t newestBlock = 0;   // frame number of the newest block received
    };
    StateStats GetStateStats() const;
    // Drop every frame after index i (used on rewind: the future is re-simulated). Also
    // re-arms Capture() to accept the next frame after this one.
    void TruncateAfter(size_t i);
    // Route edits made against a scrubbed frame to a sink (App) as pending pokes: the sink cb
    // gets (user, isSound, addr/offset, bytes, len). Call once at setup; makes Select writable.
    // Whether an edit to CRAM or the VDP1 frame buffer may be staged. Play From Here replays staged
    // edits through the emulator's bus writer, which drops those two windows unless the server has
    // a VDP writer (SE_LIVE_CAP_VDP_POKE); staging one the replay would lose is worse than refusing
    // it, because it stays on screen. The App restates it every frame from the connected server.
    // Defaults to true: a recorder with no live server behind it has nothing to disagree with.
    void SetVdpBusEditsAccepted(bool accepted) { mVdpBusEdits = accepted; }

    // The sink returns how many bytes it took (all of them, or 0 to refuse): a refused edit is not
    // shown on the frame, which is what keeps the view equal to what Play From Here would replay.
    void SetEditSink(void* user, size_t (*cb)(void* user, int isSound, uint32_t addr,
                                              const uint8_t* bytes, size_t len));

    void Clear();

private:
    // A raw (uncompressed) frame staged from the UI thread for the worker.
    struct RawFrame
    {
        uint64_t generation = 0;
        uint64_t frameNumber = 0;
        uint32_t timelineId = 0;
        std::vector<uint8_t>  vdp1Vram, vdp2Vram, cram, wramLow, wramHigh, vdp1Fb, soundRam;
        std::vector<uint16_t> vdp1Regs, vdp2Regs;
        se_sh2_regs sh2[2] = {};
        bool        hasSh2[2] = { false, false };
        se_scsp_slot slots[SE_SCSP_SLOT_COUNT] = {};
        int          slotCount = 0;
    };

    void Worker();
    void Evict();   // caller holds mRingMtx
    // A savestate block outside the ring: a keyframe (kept for the deltas against it, whether or
    // not its own frame was recorded) or a delta whose frame has not been published yet.
    struct StateBlock
    {
        uint8_t  kind = 0;
        uint64_t frameNumber = 0;
        uint64_t base = 0;
        uint32_t fullLen = 0;
        std::vector<uint8_t> payload;
    };
    // The held keyframe block that frame f is rebuilt from (f's own, for a keyframe), or null.
    // Caller holds mRingMtx; shared by CanReconstruct and ReconstructState so they agree on what
    // is resumable.
    const StateBlock* FindKeyframe(const Frame& f) const;
    // Give a frame the worker has just finished any block already waiting for it. Caller holds
    // mRingMtx; runs before the frame is counted, so its size is accounted for once.
    void AdoptWaitingState(Frame& f);
    // Forget keyframes nothing can use any more. Caller holds mRingMtx.
    void PruneKeyframes();

    // Highest frame number Capture() has accepted; skips stale/duplicate frames (esp. the
    // transient frame-0 window right after a rewind). UI-thread only.
    uint64_t mLastCaptured = 0;

    // Savestate stream counters (GetStateStats). Atomic: AttachStateBlock runs on the UI thread
    // but is cheap to read from anywhere, and they sit outside the ring's lock.
    std::atomic<uint64_t> mBlocksReceived{0}, mBlocksInvalid{0}, mBlocksNoFrame{0}, mNewestBlock{0};

    // Edit sink (App) for writes made against a scrubbed frame (SetEditSink). UI-thread only.
    bool  mVdpBusEdits = true;   // see SetVdpBusEditsAccepted
    void* mEditUser = nullptr;
    size_t (*mEditCb)(void*, int, uint32_t, const uint8_t*, size_t) = nullptr;
    static size_t CbEditMain(void* u, uint32_t address, const void* src, size_t size);
    static size_t CbEditSound(void* u, uint32_t offset, const void* src, size_t size);
    static size_t CbEditVram(void* u, se_vram_kind kind, uint32_t offset, const void* src, size_t size);

    static constexpr size_t kMaxQueued = 4;   // staged raw frames before we drop

    // Compressed ring (shared: UI reads via Count/Select, worker appends/evicts).
    mutable std::mutex mRingMtx;
    std::deque<Frame>  mFrames;
    std::map<uint64_t, StateBlock> mKeyframes;   // by frame number
    std::deque<StateBlock>         mWaiting;     // deltas ahead of their frame, oldest first
    static constexpr size_t        kMaxWaiting = 48;
    size_t                         mWaitingBytes = 0;   // payload bytes in mWaiting (also in mBytes)
    size_t             mBytes = 0;
    size_t             mMaxFrames = 5 * 60;   // ring length in frames (App sets this)
    uint64_t           mMaxBytes = kDefaultMaxBytes;

    // Raw staging queue (UI pushes, worker pops) + the worker thread.
    std::mutex               mQMtx;
    std::condition_variable  mQCv;
    std::deque<RawFrame>     mQueue;
    std::atomic<uint64_t>    mGeneration{0};
    std::atomic<bool>        mStop{false};
    std::thread              mWorker;
    FrameLzScratch           mLzScratch;   // worker-owned match-finder scratch

    // The currently-selected decompressed frame (UI thread only; read by the data-source callbacks
    // below). Outlives the created context.
    DecodedFrame          mSel;
    bool SelectImpl(const uint64_t* wantFrame, size_t i, size_t* outIndex, se_data_source* out);
    size_t FindFrame(uint64_t frameNo) const;   // mRingMtx held; mFrames.size() when absent
    const Frame* FrameBefore(uint64_t frameNo) const;   // mRingMtx held; see PreviousFrameOf
    static bool DecodeInto(const Frame& f, DecodedFrame& out);   // false when a region does not decode

    // Data-source callbacks (static). 'user' is the DecodedFrame read; the edit ones reach the
    // recorder through its owner.
    static size_t CbVdp1(void* u, uint32_t off, void* dst, size_t size);
    static size_t CbVdp2(void* u, uint32_t off, void* dst, size_t size);
    static size_t CbCram(void* u, uint32_t off, void* dst, size_t size);
    static size_t CbMain(void* u, uint32_t addr, void* dst, size_t size);
    static size_t CbVdp1Fb(void* u, uint32_t off, void* dst, size_t size);
    static size_t CbSoundRam(void* u, uint32_t off, void* dst, size_t size);
    static uint16_t CbVdp1Reg(void* u, uint32_t reg);
    static uint16_t CbVdp2Reg(void* u, uint32_t reg);
    static int      CbHasRegs(void* u, int vdp);
    static int      CbSh2Regs(void* u, int cpu, se_sh2_regs* out);
    static int      CbScspSlots(void* u, se_scsp_slot out[SE_SCSP_SLOT_COUNT]);
};

}  // namespace sfe
