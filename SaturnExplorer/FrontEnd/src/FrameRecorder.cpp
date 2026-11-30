#include "FrameRecorder.h"

#include <algorithm>
#include <set>

#include <cstring>
#include <utility>

#include "SaturnRegions.h"
#include "SeLiveProtocol.h"   // SE_LIVE_STATE_KIND_* for savestate reconstruction
#include "SeStateCodec.h"     // XOR + RLE codec (shared with the emulator exporter)

namespace sfe
{

namespace
{
// Read a whole VRAM region via the ABI into 'out' (sized to what the source
// returned; 0 = region absent for this source). Runs on the UI thread.
void ReadRegion(se_context* ctx, se_vram_kind kind, uint32_t maxSize,
                std::vector<uint8_t>& out)
{
    out.resize(maxSize);
    const size_t got = se_read_vram(ctx, kind, 0, out.data(), maxSize);
    out.resize(got);
}

// Compress a raw region into 'r' (worker thread), reusing the match-finder scratch.
void CompressRegion(const std::vector<uint8_t>& raw, FrameRecorder::Region& r,
                    FrameLzScratch& lz)
{
    r.rawSize = raw.size();
    if (raw.empty())
    {
        r.lz.clear();
        return;
    }
    FrameLzCompress(raw.data(), raw.size(), r.lz, lz);
}

// Inverse of CompressRegion. False means the blob did not decode; 'out' is zeroed on that path
// so the reused scratch cannot show the previously selected frame's bytes. A rawSize of 0 is a
// region this source never had, and succeeds.
bool DecompressRegion(const FrameRecorder::Region& r, std::vector<uint8_t>& out)
{
    out.resize(r.rawSize);
    if (r.rawSize == 0)
    {
        return true;
    }
    if (!FrameLzDecompress(r.lz.data(), r.lz.size(), out.data(), r.rawSize))
    {
        std::memset(out.data(), 0, out.size());
        return false;
    }
    return true;
}

size_t CopyOut(const std::vector<uint8_t>& buf, uint32_t off, void* dst, size_t size)
{
    if (off >= buf.size())
    {
        return 0;
    }
    const size_t avail = buf.size() - off;
    const size_t n = size < avail ? size : avail;
    std::memcpy(dst, buf.data() + off, n);
    return n;
}
}  // namespace

bool FrameRecorder::DecompressFrame(const Frame& f, Scratch& out)
{
    // &= rather than &&: every region must be decompressed even after one has failed, or a
    // refused frame leaves part of the scratch holding the frame before it (see Select).
    bool ok = true;
    ok &= DecompressRegion(f.vdp1Vram, out.vdp1);
    ok &= DecompressRegion(f.vdp2Vram, out.vdp2);
    ok &= DecompressRegion(f.cram,     out.cram);
    ok &= DecompressRegion(f.wramLow,  out.wramLow);
    ok &= DecompressRegion(f.wramHigh, out.wramHigh);
    ok &= DecompressRegion(f.vdp1Fb,   out.vdp1Fb);
    ok &= DecompressRegion(f.soundRam, out.soundRam);
    return ok;
}

FrameRecorder::FrameRecorder()
{
    mWorker = std::thread(&FrameRecorder::Worker, this);
}

FrameRecorder::~FrameRecorder()
{
    mStop.store(true);
    mQCv.notify_all();
    if (mWorker.joinable())
    {
        mWorker.join();
    }
}

void FrameRecorder::Configure(size_t maxFrames, uint64_t maxBytes)
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    mMaxFrames = maxFrames;
    mMaxBytes = maxBytes;
    Evict();
}

void FrameRecorder::Capture(se_context* ctx, uint64_t frameNumber, uint32_t timelineId)
{
    if (!ctx)
    {
        return;
    }
    // Skip frame 0 and any non-advancing frame number. This filters the transient frame-0
    // window right after a rewind (the server briefly has no fresh frame) and any stale
    // frame the emulator re-serves, keeping the ring strictly monotonic. UI-thread only.
    if (frameNumber == 0 || frameNumber <= mLastCaptured)
    {
        return;
    }
    mLastCaptured = frameNumber;
    // UI thread: only the raw reads happen here (fast memcpys); the worker does
    // the expensive compression. Registers are small, so read them here too.
    RawFrame raw;
    raw.generation = mGeneration.load(std::memory_order_acquire);
    raw.frameNumber = frameNumber;
    raw.timelineId = timelineId;
    ReadRegion(ctx, SE_VRAM_KIND_VDP1_VRAM, kVdp1VramSize, raw.vdp1Vram);
    ReadRegion(ctx, SE_VRAM_KIND_VDP2_VRAM, kVdp2VramSize, raw.vdp2Vram);
    ReadRegion(ctx, SE_VRAM_KIND_CRAM,      kCramSize,     raw.cram);
    ReadRegion(ctx, SE_VRAM_KIND_WRAM_LOW,  kWramSize,     raw.wramLow);
    ReadRegion(ctx, SE_VRAM_KIND_WRAM_HIGH, kWramSize,     raw.wramHigh);
    ReadRegion(ctx, SE_VRAM_KIND_VDP1_FB,   kVdp1FbSize,   raw.vdp1Fb);
    ReadRegion(ctx, SE_VRAM_KIND_SOUND_RAM, kSoundRamSize, raw.soundRam);   // 68000 code + samples

    // Decoded SCSP voices, so the Sound panel + per-voice Play/Export keep working while
    // scrubbing (0 when the source has no v14 sound tap).
    raw.slotCount = se_get_scsp_slots(ctx, raw.slots);

    // A register file the capture did not have stays empty: recorded as zeros it would replay
    // as a real (blank) display configuration. CbHasRegs reports the absence.
    if (se_has_vdp1_registers(ctx))
    {
        raw.vdp1Regs.resize(kVdp1RegBytes / 2);
        for (uint32_t o = 0; o < kVdp1RegBytes; o += 2)
        {
            raw.vdp1Regs[o / 2] = se_get_vdp1_register(ctx, o);
        }
    }
    if (se_has_vdp2_registers(ctx))
    {
        raw.vdp2Regs.resize(kVdp2RegBytes / 2);
        for (uint32_t o = 0; o < kVdp2RegBytes; o += 2)
        {
            raw.vdp2Regs[o / 2] = se_get_vdp2_register(ctx, o);
        }
    }

    // SH-2 registers, so the Assembly panel (and status-bar PC) keep working while
    // paused/scrubbing — reading a recorded frame is otherwise just like live.
    for (int cpu = 0; cpu < 2; ++cpu)
    {
        raw.hasSh2[cpu] = se_get_sh2_regs(ctx, cpu, &raw.sh2[cpu]) == SE_OK;
    }

    {
        std::lock_guard<std::mutex> lk(mQMtx);
        if (mQueue.size() >= kMaxQueued)
        {
            return;   // compressor is behind: drop this frame rather than stall
        }
        mQueue.push_back(std::move(raw));
    }
    mQCv.notify_one();
}

void FrameRecorder::Worker()
{
    for (;;)
    {
        RawFrame raw;
        {
            std::unique_lock<std::mutex> lk(mQMtx);
            mQCv.wait(lk, [this] { return mStop.load() || !mQueue.empty(); });
            if (mStop.load() && mQueue.empty())
            {
                return;
            }
            if (mQueue.empty())
            {
                continue;
            }
            raw = std::move(mQueue.front());
            mQueue.pop_front();
        }

        Frame f;
        f.frameNumber = raw.frameNumber;
        f.timelineId = raw.timelineId;
        CompressRegion(raw.vdp1Vram, f.vdp1Vram, mLzScratch);
        CompressRegion(raw.vdp2Vram, f.vdp2Vram, mLzScratch);
        CompressRegion(raw.cram,     f.cram,     mLzScratch);
        CompressRegion(raw.wramLow,  f.wramLow,  mLzScratch);
        CompressRegion(raw.wramHigh, f.wramHigh, mLzScratch);
        CompressRegion(raw.vdp1Fb,   f.vdp1Fb,   mLzScratch);
        CompressRegion(raw.soundRam, f.soundRam, mLzScratch);
        f.vdp1Regs = std::move(raw.vdp1Regs);
        f.vdp2Regs = std::move(raw.vdp2Regs);
        f.sh2[0] = raw.sh2[0]; f.sh2[1] = raw.sh2[1];
        f.hasSh2[0] = raw.hasSh2[0]; f.hasSh2[1] = raw.hasSh2[1];
        f.slotCount = raw.slotCount;
        std::memcpy(f.slots, raw.slots, sizeof(f.slots));
        f.bytes = f.vdp1Vram.lz.size() + f.vdp2Vram.lz.size() + f.cram.lz.size() +
                  f.wramLow.lz.size() + f.wramHigh.lz.size() + f.vdp1Fb.lz.size() +
                  f.soundRam.lz.size() +
                  f.vdp1Regs.size() * 2 + f.vdp2Regs.size() * 2 + sizeof(f.sh2) + sizeof(f.slots);

        std::lock_guard<std::mutex> lk(mRingMtx);
        // Clear() starts a new recording generation. A frame that was already
        // being compressed when that happened belongs to the old session and
        // must not be appended after the new ring has been cleared.
        if (raw.generation != mGeneration.load(std::memory_order_acquire))
        {
            continue;
        }
        AdoptWaitingState(f);
        mBytes += f.bytes;
        mFrames.push_back(std::move(f));
        Evict();
        PruneKeyframes();
    }
}

void FrameRecorder::Evict()
{
    // Always keep at least the newest frame, even if a single frame exceeds the
    // byte budget — otherwise scrubbing would have nothing to show.
    while (mFrames.size() > 1 && (mBytes > mMaxBytes || mFrames.size() > mMaxFrames))
    {
        mBytes -= mFrames.front().bytes;
        mFrames.pop_front();
    }
}

void FrameRecorder::Clear()
{
    mGeneration.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lk(mQMtx);
        mQueue.clear();
    }
    std::lock_guard<std::mutex> lk(mRingMtx);
    mFrames.clear();
    mKeyframes.clear();
    mWaiting.clear();
    mWaitingBytes = 0;
    mBytes = 0;
    mLastCaptured = 0;
    mSel.frameNumber = 0;
    mSel.timeline = 0;
    mBlocksReceived = mBlocksInvalid = mBlocksNoFrame = mNewestBlock = 0;
}

size_t FrameRecorder::Count() const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    return mFrames.size();
}

uint64_t FrameRecorder::FrameNumber(size_t i) const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    return i < mFrames.size() ? mFrames[i].frameNumber : 0;
}

uint32_t FrameRecorder::FrameTimeline(size_t i) const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    return i < mFrames.size() ? mFrames[i].timelineId : 0;
}

size_t FrameRecorder::BytesUsed() const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    return mBytes;
}

bool FrameRecorder::Select(size_t i, se_data_source* out)
{
    return SelectImpl(nullptr, i, nullptr, out);
}

bool FrameRecorder::SelectFrame(uint64_t frameNo, size_t* outIndex, se_data_source* out)
{
    return SelectImpl(&frameNo, 0, outIndex, out);
}

const FrameRecorder::Frame* FrameRecorder::FrameBefore(uint64_t frameNo) const
{
    const size_t i = FindFrame(frameNo);
    return i < mFrames.size() && i > 0 ? &mFrames[i - 1] : nullptr;
}

uint64_t FrameRecorder::PreviousFrameOf(uint64_t frameNo) const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    const Frame* before = FrameBefore(frameNo);
    return before ? before->frameNumber : 0;
}

bool FrameRecorder::DecompressPrevious(uint64_t frameNo, Scratch& out, uint64_t* prevFrame) const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    const Frame* before = FrameBefore(frameNo);
    if (!before || !DecompressFrame(*before, out)) return false;
    if (prevFrame) *prevFrame = before->frameNumber;
    return true;
}

// The ring is strictly ascending in frame number (Capture rejects anything else), so a binary search.
size_t FrameRecorder::FindFrame(uint64_t frameNo) const
{
    size_t lo = 0, hi = mFrames.size();
    while (lo < hi)
    {
        const size_t mid = lo + (hi - lo) / 2;
        if (mFrames[mid].frameNumber < frameNo) lo = mid + 1; else hi = mid;
    }
    return lo < mFrames.size() && mFrames[lo].frameNumber == frameNo ? lo : mFrames.size();
}

bool FrameRecorder::HasFrame(uint64_t frameNo, uint32_t timeline) const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    const size_t i = FindFrame(frameNo);
    return i < mFrames.size() && mFrames[i].timelineId == timeline;
}

void FrameRecorder::OverlaySelected(const FrameEdits& edits)
{
    // Bus windows as the edit sink reports them (see CbEditVram / CbMain); sound RAM is by offset.
    struct Window { uint32_t base; std::vector<uint8_t>* bytes; };
    const Window windows[] = {
        { 0x00200000u, &mSel.scratch.wramLow  }, { 0x06000000u, &mSel.scratch.wramHigh },
        { 0x05C00000u, &mSel.scratch.vdp1     }, { 0x05C80000u, &mSel.scratch.vdp1Fb   },
        { 0x05E00000u, &mSel.scratch.vdp2     }, { 0x05F00000u, &mSel.scratch.cram     },
    };
    for (const StagedPoke& p : edits.Pokes())
    {
        if (p.isSound)
        {
            if (p.addr < mSel.scratch.soundRam.size())
                std::memcpy(mSel.scratch.soundRam.data() + p.addr, p.bytes.data(),
                            (std::min)(p.bytes.size(), mSel.scratch.soundRam.size() - p.addr));
            continue;
        }
        for (const Window& w : windows)
        {
            const size_t size = w.bytes->size();
            if (p.addr < w.base || p.addr - w.base >= size) continue;
            const size_t off = p.addr - w.base;
            std::memcpy(w.bytes->data() + off, p.bytes.data(), (std::min)(p.bytes.size(), size - off));
            break;
        }
    }
}

int FrameRecorder::IndexOfFrame(uint64_t frameNo) const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    const size_t i = FindFrame(frameNo);
    return i < mFrames.size() ? static_cast<int>(i) : -1;
}

bool FrameRecorder::SelectImpl(const uint64_t* wantFrame, size_t i, size_t* outIndex, se_data_source* out)
{
    // Cleared first, so any refusal below reports "nothing selected" (a failed decode leaves the
    // scratch half-decoded).
    mSel.frameNumber = 0;
    mSel.timeline = 0;
    if (!out)
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mRingMtx);
        if (wantFrame) i = FindFrame(*wantFrame);   // resolved under the lock the decode runs under
        if (i >= mFrames.size())
        {
            return false;
        }
        if (outIndex) *outIndex = i;
        if (!DecodeInto(mFrames[i], mSel)) return false;
    }
    mSel.owner = this;
    ReadOnlySource(mSel, out);
    // When an edit sink is set (rewind supported), make the scrub source writable: edits to
    // Work/Sound RAM and VDP memory update the visible snapshot (Context::WriteVram) and are
    // forwarded to the App as pending pokes, to be replayed on top of the restored state when
    // Play rewinds here.
    if (mEditCb)
    {
        out->capabilities |= SE_CAP_MEM_WRITE;
        out->write_main_ram  = CbEditMain;
        out->write_sound_ram = CbEditSound;
        out->write_vram      = CbEditVram;
    }
    // No close callback: the scratch is owned by this recorder, not the context.
    return true;
}

bool FrameRecorder::DecodeInto(const Frame& f, DecodedFrame& out)
{
    if (!DecompressFrame(f, out.scratch)) return false;
    out.frameNumber = f.frameNumber;
    out.timeline = f.timelineId;
    out.vdp1Regs = f.vdp1Regs;
    out.vdp2Regs = f.vdp2Regs;
    out.sh2[0] = f.sh2[0]; out.sh2[1] = f.sh2[1];
    out.hasSh2[0] = f.hasSh2[0]; out.hasSh2[1] = f.hasSh2[1];
    out.slotCount = f.slotCount;
    std::memcpy(out.slots, f.slots, sizeof(out.slots));
    return true;
}

bool FrameRecorder::DecodeFrame(uint64_t frameNo, DecodedFrame& out) const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    const size_t i = FindFrame(frameNo);
    out.owner = nullptr;   // a caller's copy: read-only, nothing is staged through it
    return i < mFrames.size() && DecodeInto(mFrames[i], out);
}

void FrameRecorder::ReadOnlySource(const DecodedFrame& f, se_data_source* out)
{
    std::memset(out, 0, sizeof(*out));
    out->abi_version = SE_ABI_VERSION;
    // Sound caps are advertised unconditionally, like SE_CAP_SH2_REGS above and the live
    // driver: when the recorded frame carried no sound data the CbSoundRam/CbScspSlots
    // callbacks return 0/empty, which HardwareSnapshot treats the same as an absent cap. (The
    // scrub context latches its capabilities at se_create, so an unconditional set also avoids
    // a first-frame-empty frame turning the sound panels off for the whole session.)
    out->capabilities = SE_CAP_VDP1_VRAM | SE_CAP_VDP2_VRAM | SE_CAP_CRAM |
                        SE_CAP_MAIN_RAM | SE_CAP_VDP1_REGS | SE_CAP_VDP2_REGS |
                        SE_CAP_VDP1_FB | SE_CAP_SH2_REGS | SE_CAP_SOUND_RAM | SE_CAP_SCSP_SLOTS;
    out->user = const_cast<DecodedFrame*>(&f);   // the read callbacks only read through it
    out->read_vdp1_vram = CbVdp1;
    out->read_vdp2_vram = CbVdp2;
    out->read_cram      = CbCram;
    out->read_main_ram  = CbMain;
    out->read_vdp1_fb   = CbVdp1Fb;
    out->read_sound_ram = CbSoundRam;
    out->read_vdp1_reg  = CbVdp1Reg;
    out->read_vdp2_reg  = CbVdp2Reg;
    out->has_regs       = CbHasRegs;   // the caps stay set for the session; this is per frame
    out->read_sh2_regs  = CbSh2Regs;
    out->read_scsp_slots = CbScspSlots;
}

size_t FrameRecorder::CbEditMain(void* u, uint32_t address, const void* src, size_t size)
{
    FrameRecorder* r = static_cast<DecodedFrame*>(u)->owner;
    if (!r->mEditCb || !src || !size) return 0;
    return r->mEditCb(r->mEditUser, 0, address, static_cast<const uint8_t*>(src), size);
}
size_t FrameRecorder::CbEditSound(void* u, uint32_t offset, const void* src, size_t size)
{
    FrameRecorder* r = static_cast<DecodedFrame*>(u)->owner;
    if (!r->mEditCb || !src || !size) return 0;
    return r->mEditCb(r->mEditUser, 1, offset, static_cast<const uint8_t*>(src), size);
}

// VDP memory rides the work-RAM edit type: the emulator applies a replayed edit with its bus
// write. That reaches VDP1/VDP2 VRAM; CRAM and the framebuffer only when the server has a VDP
// writer (see SetVdpBusEditsAccepted). Without this the edit changed the displayed frame and
// nothing else, so it vanished when Play rewound.
size_t FrameRecorder::CbEditVram(void* u, se_vram_kind kind, uint32_t offset, const void* src,
                                 size_t size)
{
    FrameRecorder* r = static_cast<DecodedFrame*>(u)->owner;
    uint32_t base, len;
    switch (kind)
    {
        case SE_VRAM_KIND_VDP1_VRAM: base = 0x05C00000u; len = SE_LIVE_VDP1_VRAM_LEN; break;
        case SE_VRAM_KIND_VDP1_FB:   base = 0x05C80000u; len = SE_LIVE_VDP1_FB_LEN;   break;
        case SE_VRAM_KIND_VDP2_VRAM: base = 0x05E00000u; len = SE_LIVE_VDP2_VRAM_LEN; break;
        case SE_VRAM_KIND_CRAM:      base = 0x05F00000u; len = SE_LIVE_CRAM_LEN;      break;
        default: return 0;
    }
    // The bus windows are adjacent: past its region, a replayed edit would land in the next one
    // (as in the live driver's CbWriteVram).
    if (offset >= len || size > len - offset) return 0;
    // CRAM and the frame buffer are not in the emulator's fast memory map: a replayed edit there is
    // dropped unless the server has a VDP writer. Refuse it now, like a live edit, instead of
    // showing a colour that Play From Here will not reproduce.
    if (!r->mVdpBusEdits && (kind == SE_VRAM_KIND_CRAM || kind == SE_VRAM_KIND_VDP1_FB)) return 0;
    if (!r->mEditCb || !src || !size) return 0;
    return r->mEditCb(r->mEditUser, 0, base + offset, static_cast<const uint8_t*>(src), size);
}

void FrameRecorder::SetEditSink(void* user, size_t (*cb)(void*, int, uint32_t, const uint8_t*, size_t))
{
    mEditUser = user;
    mEditCb = cb;
}

void FrameRecorder::AttachStateBlock(uint64_t frameNumber, uint8_t kind, uint64_t baseKeyframe,
                                     uint32_t fullLen, const uint8_t* payload, size_t len)
{
    // Check the payload before storing it: se_state_rle_decoded_size walks the tokens without
    // allocating, so a truncated or corrupt block is rejected here rather than becoming a frame
    // that offers itself as a rewind target and only fails when the user picks it. This is what
    // lets CanReconstruct answer from presence alone.
    ++mBlocksReceived;
    if (frameNumber > mNewestBlock.load()) mNewestBlock = frameNumber;
    if (!payload || len == 0 || se_state_rle_decoded_size(payload, len) != fullLen)
    {
        ++mBlocksInvalid;
        return;
    }
    std::lock_guard<std::mutex> lk(mRingMtx);

    if (kind == SE_LIVE_STATE_KIND_KEYFRAME)
    {
        StateBlock& kf = mKeyframes[frameNumber];   // keyed by frame number; only the size and bytes are read back
        const size_t before = kf.payload.size();
        kf.fullLen = fullLen;
        kf.payload.assign(payload, payload + len);
        mBytes = mBytes - before + len;
        // If its own frame is already in the ring, that frame is now a resume point too.
        for (auto it = mFrames.rbegin(); it != mFrames.rend(); ++it)
        {
            if (it->frameNumber != frameNumber) continue;
            // Authoritative: a keyframe is the exact state for this frame, so it replaces
            // whatever delta the frame was holding rather than being ignored behind it.
            mBytes -= it->state.size();
            it->bytes -= it->state.size();
            std::vector<uint8_t>().swap(it->state);
            it->hasState = true;
            it->stateKind = kind;
            it->baseKeyframe = frameNumber;
            it->stateFullLen = fullLen;
            break;
        }
        // A keyframe is large and counts against the ring's budget like any other block.
        Evict();
        PruneKeyframes();
        return;
    }

    // A delta. Ahead of the newest frame is the usual case (see the header), and cannot be in the
    // ring, so go straight to waiting; otherwise search from the back, where the recent frames are.
    const bool ahead = mFrames.empty() || frameNumber > mFrames.back().frameNumber;
    for (auto it = mFrames.rbegin(); !ahead && it != mFrames.rend(); ++it)
    {
        if (it->frameNumber != frameNumber) continue;
        if (it->hasState) return;              // already attached (ignore a duplicate)
        it->state.assign(payload, payload + len);
        it->stateKind = kind;
        it->baseKeyframe = baseKeyframe;
        it->stateFullLen = fullLen;
        it->hasState = true;
        it->bytes += len;
        mBytes += len;
        // A savestate block is large and arrives long after its frame was accounted for, so it
        // can put the ring over budget on its own. Evict here too, not just when the next
        // compressed frame lands. ('it' does not survive this call.)
        Evict();
        PruneKeyframes();
        return;
    }

    // Not in the ring. If the ring has not got that far yet the frame may still be published, so
    // hold the block for it; if the ring is already past it, that frame was never recorded.
    if (!mFrames.empty() && frameNumber < mFrames.back().frameNumber)
    {
        ++mBlocksNoFrame;
        return;
    }
    StateBlock w;
    w.kind = kind;
    w.frameNumber = frameNumber;
    w.base = baseKeyframe;
    w.fullLen = fullLen;
    w.payload.assign(payload, payload + len);
    mWaiting.push_back(std::move(w));
    mWaitingBytes += len;
    mBytes += len;
    // Bounded in memory as well as in number: a quarter of the ring's budget at most, so blocks
    // that never find a frame cannot grow past what the budget was set to allow.
    const uint64_t cap = mMaxBytes / 4;
    while (!mWaiting.empty() && (mWaiting.size() > kMaxWaiting || mWaitingBytes > cap))
    {
        const size_t n = mWaiting.front().payload.size();
        mWaitingBytes -= n;
        mBytes -= n;
        mWaiting.pop_front();
        ++mBlocksNoFrame;
    }
    Evict();
}

void FrameRecorder::AdoptWaitingState(Frame& f)
{
    auto kf = mKeyframes.find(f.frameNumber);
    if (kf != mKeyframes.end())
    {
        f.hasState = true;
        f.stateKind = SE_LIVE_STATE_KIND_KEYFRAME;
        f.baseKeyframe = f.frameNumber;
        f.stateFullLen = kf->second.fullLen;
    }
    // Waiting blocks are in arrival order, which is frame order. Those up to this frame are
    // either its own or for frames the ring skipped over.
    while (!mWaiting.empty() && mWaiting.front().frameNumber <= f.frameNumber)
    {
        StateBlock& w = mWaiting.front();
        // Leaving the queue either way. An adopted payload is counted again as part of the
        // frame's own size, which the caller adds to mBytes.
        mWaitingBytes -= w.payload.size();
        mBytes -= w.payload.size();
        if (w.frameNumber == f.frameNumber && !f.hasState)
        {
            f.state = std::move(w.payload);
            f.stateKind = w.kind;
            f.baseKeyframe = w.base;
            f.stateFullLen = w.fullLen;
            f.hasState = true;
            f.bytes += f.state.size();
        }
        else if (w.frameNumber != f.frameNumber)
        {
            ++mBlocksNoFrame;
        }
        mWaiting.pop_front();
    }
}

void FrameRecorder::PruneKeyframes()
{
    // Keep the two newest (the next frames will be deltas against one of them) and any a
    // resident frame still depends on.
    std::set<uint64_t> needed;
    for (const Frame& f : mFrames)
    {
        if (f.hasState) needed.insert(f.baseKeyframe);
    }
    // A delta still waiting for its frame is about to need its base; deleting that keyframe now
    // would leave the frame it lands on unable to be rebuilt.
    for (const StateBlock& w : mWaiting) needed.insert(w.base);
    size_t newest = 0;
    for (auto it = mKeyframes.rbegin(); it != mKeyframes.rend() && newest < 2; ++it, ++newest)
        needed.insert(it->first);
    for (auto it = mKeyframes.begin(); it != mKeyframes.end();)
    {
        if (needed.count(it->first)) { ++it; continue; }
        mBytes -= it->second.payload.size();
        it = mKeyframes.erase(it);
    }
}

FrameRecorder::StateStats FrameRecorder::GetStateStats() const
{
    StateStats st;
    st.received = mBlocksReceived;
    st.invalid = mBlocksInvalid;
    st.noFrame = mBlocksNoFrame;
    st.newestBlock = mNewestBlock;
    std::lock_guard<std::mutex> lk(mRingMtx);
    st.frames = mFrames.size();
    st.keyframes = mKeyframes.size();
    st.waiting = mWaiting.size();
    for (const Frame& f : mFrames)
    {
        if (!f.hasState) continue;
        ++st.withState;
        if (FindKeyframe(f)) ++st.resumable;
    }
    return st;
}

// Decode one block's RLE payload into 'out' sized to its full length.
static bool DecodeRle(const std::vector<uint8_t>& payload, uint32_t fullLen, std::vector<uint8_t>& out)
{
    out.resize(fullLen);
    const size_t n = se_state_rle_decode(out.data(), out.size(), payload.data(), payload.size());
    return n == fullLen;
}

// The keyframe block that frame 'f' is expressed against (f itself, for a keyframe), or null if
// it is gone or of a different decoded size. Caller holds mRingMtx.
//
// Shared by CanReconstruct and ReconstructState so the two cannot disagree about which frames
// are resumable -- the question and the work have to consider the same candidates. Matching
// the size is part of being usable: a keyframe of a different decoded size cannot be the base
// of this delta, and XORing the two would produce a plausible-looking savestate that is not any
// state the emulator was ever in.
const FrameRecorder::StateBlock* FrameRecorder::FindKeyframe(const Frame& f) const
{
    if (!f.hasState) return nullptr;
    auto it = mKeyframes.find(f.baseKeyframe);
    if (it == mKeyframes.end() || it->second.fullLen != f.stateFullLen) return nullptr;
    return &it->second;
}

bool FrameRecorder::ReconstructState(size_t i, std::vector<uint8_t>& out) const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    if (i >= mFrames.size()) return false;
    const Frame& f = mFrames[i];
    const StateBlock* kf = FindKeyframe(f);
    if (!kf) return false;
    if (f.stateKind == SE_LIVE_STATE_KIND_KEYFRAME)
        return DecodeRle(kf->payload, kf->fullLen, out);
    // Delta: reconstruct full = keyframe_full XOR delta.
    std::vector<uint8_t> base, delta;
    if (!DecodeRle(kf->payload, kf->fullLen, base) || !DecodeRle(f.state, f.stateFullLen, delta))
        return false;
    if (base.size() != delta.size()) return false;
    out.resize(base.size());
    se_state_xor(out.data(), base.data(), delta.data(), out.size());
    return true;
}

bool FrameRecorder::CanReconstruct(size_t i) const
{
    std::lock_guard<std::mutex> lk(mRingMtx);
    if (i >= mFrames.size()) return false;
    return FindKeyframe(mFrames[i]) != nullptr;
}

void FrameRecorder::TruncateAfter(size_t i)
{
    // Discard any in-flight (staged / compressing) frames from the pre-rewind timeline so the
    // worker can't re-append a truncated frame, then drop the ring tail after i.
    mGeneration.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lk(mQMtx);
        mQueue.clear();
    }
    std::lock_guard<std::mutex> lk(mRingMtx);
    if (i >= mFrames.size()) return;
    while (mFrames.size() > i + 1)
    {
        mBytes -= mFrames.back().bytes;
        mFrames.pop_back();
    }
    mLastCaptured = mFrames[i].frameNumber;   // Capture() resumes accepting at N+1
    // Whatever the emulator sent for the frames just discarded describes a future that did not
    // happen: the waiting deltas, and any keyframe taken after the resume point.
    mBytes -= mWaitingBytes;
    mWaitingBytes = 0;
    mWaiting.clear();
    for (auto it = mKeyframes.begin(); it != mKeyframes.end();)
    {
        if (it->first > mLastCaptured) { mBytes -= it->second.payload.size(); it = mKeyframes.erase(it); }
        else ++it;
    }
    PruneKeyframes();
}

size_t FrameRecorder::CbVdp1(void* u, uint32_t off, void* dst, size_t size)
{
    return CopyOut(static_cast<const DecodedFrame*>(u)->scratch.vdp1, off, dst, size);
}
size_t FrameRecorder::CbVdp2(void* u, uint32_t off, void* dst, size_t size)
{
    return CopyOut(static_cast<const DecodedFrame*>(u)->scratch.vdp2, off, dst, size);
}
size_t FrameRecorder::CbCram(void* u, uint32_t off, void* dst, size_t size)
{
    return CopyOut(static_cast<const DecodedFrame*>(u)->scratch.cram, off, dst, size);
}
size_t FrameRecorder::CbMain(void* u, uint32_t addr, void* dst, size_t size)
{
    const Scratch& s = static_cast<const DecodedFrame*>(u)->scratch;
    if (addr >= 0x06000000u)
    {
        return CopyOut(s.wramHigh, addr - 0x06000000u, dst, size);
    }
    if (addr >= 0x00200000u)
    {
        return CopyOut(s.wramLow, addr - 0x00200000u, dst, size);
    }
    return 0;
}
size_t FrameRecorder::CbVdp1Fb(void* u, uint32_t off, void* dst, size_t size)
{
    return CopyOut(static_cast<const DecodedFrame*>(u)->scratch.vdp1Fb, off, dst, size);
}
size_t FrameRecorder::CbSoundRam(void* u, uint32_t off, void* dst, size_t size)
{
    return CopyOut(static_cast<const DecodedFrame*>(u)->scratch.soundRam, off, dst, size);
}
uint16_t FrameRecorder::CbVdp1Reg(void* u, uint32_t reg)
{
    const std::vector<uint16_t>& v = static_cast<const DecodedFrame*>(u)->vdp1Regs;
    const size_t i = reg >> 1;
    return i < v.size() ? v[i] : 0;
}
int FrameRecorder::CbHasRegs(void* u, int vdp)
{
    const DecodedFrame* f = static_cast<const DecodedFrame*>(u);
    return vdp == 1 ? !f->vdp1Regs.empty() : vdp == 2 ? !f->vdp2Regs.empty() : 0;
}
uint16_t FrameRecorder::CbVdp2Reg(void* u, uint32_t reg)
{
    const std::vector<uint16_t>& v = static_cast<const DecodedFrame*>(u)->vdp2Regs;
    const size_t i = reg >> 1;
    return i < v.size() ? v[i] : 0;
}
int FrameRecorder::CbSh2Regs(void* u, int cpu, se_sh2_regs* out)
{
    if (cpu < 0 || cpu > 1 || !out) { return 0; }
    const DecodedFrame* f = static_cast<const DecodedFrame*>(u);
    if (!f->hasSh2[cpu]) { return 0; }   // frame predates SH-2 capture / absent
    *out = f->sh2[cpu];
    return 1;
}
int FrameRecorder::CbScspSlots(void* u, se_scsp_slot out[SE_SCSP_SLOT_COUNT])
{
    const DecodedFrame* f = static_cast<const DecodedFrame*>(u);
    if (!out || f->slotCount <= 0) { return 0; }
    std::memcpy(out, f->slots, sizeof(se_scsp_slot) * f->slotCount);
    return f->slotCount;
}

}  // namespace sfe
