#include "Debug/MemoryCompare.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "SaturnRegions.h"

namespace sfe
{

namespace
{
// Per-region facts SaturnRegions() does not carry, indexed by RegionId. Name, base and size come
// from SaturnRegions() itself so there is still one table of addresses.
struct Extra { AddressSpace space; uint8_t caps; };
constexpr Extra kExtra[] = {
    /* Lwram    */ { AddressSpace::Sh2Bus,        kCapNavigate | kCapWatch | kCapBreakWrite | kCapSh2Code },
    /* Hwram    */ { AddressSpace::Sh2Bus,        kCapNavigate | kCapWatch | kCapBreakWrite | kCapSh2Code },
    // The SH-2 writes it too (uploading sound programs and samples), and the emulator's watchpoint
    // matches every SH-2 effective address and SCU DMA write. It cannot see the 68K's own writes.
    /* SoundRam */ { AddressSpace::Sh2Bus,        kCapNavigate | kCapWatch | kCapBreakWrite },
    /* Vdp1Ram  */ { AddressSpace::Sh2Bus,        kCapNavigate | kCapWatch | kCapBreakWrite },
    // A derived image written by VDP1 drawing, not a bus write.
    /* Vdp1Fb   */ { AddressSpace::DeviceImage,   kCapNavigate | kCapWatch },
    /* Vdp1Regs */ { AddressSpace::RegisterImage, kCapNavigate | kCapWatch | kCapBreakWrite },
    /* Vdp2Ram  */ { AddressSpace::Sh2Bus,        kCapNavigate | kCapWatch | kCapBreakWrite },
    /* Vdp2Cram */ { AddressSpace::Sh2Bus,        kCapNavigate | kCapWatch | kCapBreakWrite },
    /* Vdp2Regs */ { AddressSpace::RegisterImage, kCapNavigate | kCapWatch | kCapBreakWrite },
};
static_assert(sizeof(kExtra) / sizeof(kExtra[0]) == kRegionCount,
              "every RegionId needs an address space and capabilities");

const RegionTraits* BuildTraits()
{
    static RegionTraits table[kRegionCount];
    size_t count = 0;
    const SaturnRegion* regions = SaturnRegions(count);
    for (size_t i = 0; i < kRegionCount && i < count; ++i)
    {
        table[i] = { static_cast<RegionId>(i), regions[i].name, kExtra[i].space,
                     regions[i].base, regions[i].size, kExtra[i].caps };
    }
    return table;
}

size_t Index(RegionId id) { return static_cast<size_t>(id); }


uint16_t MaskOfFirst(uint32_t n)   // n in 0..16
{
    return n >= kDiffRowBytes ? 0xFFFFu : static_cast<uint16_t>((1u << n) - 1u);
}

// Byte differences of one region, in ascending order, with a word compare to skip identical
// stretches. onByte(offset) returns false to stop the scan early; 'from' resumes a stopped scan.
template <class F>
void ScanDifferences(const uint8_t* a, const uint8_t* b, size_t n, size_t from, F onByte)
{
    for (size_t i = from & ~size_t(7); i < n; i += 8)
    {
        const size_t m = std::min<size_t>(8, n - i);
        if (m == 8 && std::memcmp(a + i, b + i, 8) == 0) continue;
        for (size_t k = 0; k < m; ++k)
            if (i + k >= from && a[i + k] != b[i + k] && !onByte(i + k)) return;
    }
}
}  // namespace

const RegionTraits& Traits(RegionId id)
{
    static const RegionTraits* table = BuildTraits();
    return table[Index(id)];
}

uint32_t BusAddress(const RegionRef& r) { return Traits(r.id).busBase + r.offset; }

bool Resolve(uint32_t busAddress, RegionRef* out)
{
    const int i = SaturnRegionIndex(busAddress);
    if (i < 0 || static_cast<size_t>(i) >= kRegionCount) return false;
    if (out)
    {
        out->id = static_cast<RegionId>(i);
        out->offset = (busAddress & 0x07FFFFFFu) - Traits(out->id).busBase;
    }
    return true;
}

// ---- Capture -----------------------------------------------------------------------------------

std::shared_ptr<const MemSnapshot> CaptureSnapshot(
    IMemoryBackend& backend, const SnapshotOrigin& origin,
    const std::function<CaptureGuard()>& guard, std::string* error)
{
    auto fail = [&](const char* why) -> std::shared_ptr<const MemSnapshot>
    {
        if (error) *error = why;
        return nullptr;
    };
    if (origin.frameNo == 0) return fail("the frame number is unknown");
    if (!backend.Connected()) return fail("no memory source is connected");

    CaptureGuard before;
    if (guard) before = guard();

    auto snap = std::make_shared<MemSnapshot>();
    snap->origin = origin;
    snap->regions.resize(kRegionCount);
    for (size_t i = 0; i < kRegionCount; ++i)
    {
        const RegionTraits& t = Traits(static_cast<RegionId>(i));
        MemRegionImage& img = snap->regions[i];
        img.id = t.id;
        if (!InCompare(t.id)) continue;   // not compared: nothing to read, nothing to keep
        // ReadRegionBytes clears its output on any failure, so a half-read region is never kept.
        if (!ReadRegionBytes(backend, t.busBase, t.size, img.bytes))
            return fail("a memory region could not be read");
    }

    if (guard)
    {
        const CaptureGuard after = guard();
        if (after.derivedSerial != before.derivedSerial || after.sourceId != before.sourceId)
            return fail("memory changed during capture");
    }
    return snap;
}

// ---- Diff --------------------------------------------------------------------------------------

uint64_t DiffResult::TotalChangedBytes() const
{
    uint64_t n = 0;
    for (const RegionDiff& r : regions) n += r.changedBytes;
    return n;
}

DiffStatus Diff(const std::shared_ptr<const MemSnapshot>& a,
                const std::shared_ptr<const MemSnapshot>& b,
                const DiffOptions& opts, DiffResult* out)
{
    if (!a || !b || !out) return DiffStatus::NullSnapshot;
    if (a->origin.sessionId != b->origin.sessionId) return DiffStatus::SessionMismatch;
    if (a->regions.size() != kRegionCount || b->regions.size() != kRegionCount)
        return DiffStatus::RegionMismatch;
    for (size_t i = 0; i < kRegionCount; ++i)
    {
        const MemRegionImage& ra = a->regions[i];
        const MemRegionImage& rb = b->regions[i];
        if (ra.id != static_cast<RegionId>(i) || rb.id != ra.id ||
            ra.bytes.size() != rb.bytes.size() || ra.bytes.size() != SnapshotSize(ra.id))
            return DiffStatus::RegionMismatch;
    }

    // Contiguous differing bytes always merge; mergeGap widens that to nearby runs.
    const uint32_t maxGap = opts.mergeGap ? opts.mergeGap - 1 : 0;

    out->a = a;
    out->b = b;
    out->regions.assign(kRegionCount, RegionDiff());
    out->blockStart = { RegionId::Count, 0 };
    for (size_t i = 0; i < kRegionCount; ++i)
    {
        RegionDiff& rd = out->regions[i];
        bool open = false;
        uint32_t end = 0;   // one past the last differing byte of the run in progress
        ScanDifferences(a->regions[i].bytes.data(), b->regions[i].bytes.data(),
                        a->regions[i].bytes.size(), 0, [&](size_t off)
        {
            const uint32_t o = static_cast<uint32_t>(off);
            ++rd.changedBytes;
            if (!open || o - end > maxGap) ++rd.rangeCount;   // too far from the last run: a new one
            open = true;
            end = o + 1;
            return true;
        });
    }
    return DiffStatus::Ok;
}

// ---- Rows --------------------------------------------------------------------------------------

std::vector<DiffRow> BuildRows(const DiffResult& diff, RegionId region, const DiffOptions& opts)
{
    std::vector<DiffRow> rows;
    if (!diff.a || !diff.b || (diff.IsBlock() && region != diff.blockStart.id)) return rows;
    const uint32_t start = diff.IsBlock() ? diff.blockStart.offset : 0;
    // Nothing to show, and nothing worth scanning two 1 MiB buffers for.
    if (opts.changesOnly && diff.regions.size() == kRegionCount && diff.regions[Index(region)].changedBytes == 0)
        return rows;
    const std::vector<uint8_t>& A = diff.a->regions[Index(region)].bytes;
    const std::vector<uint8_t>& B = diff.b->regions[Index(region)].bytes;
    const size_t n = A.size();
    const size_t rowCount = (n + kDiffRowBytes - 1) / kDiffRowBytes;

    std::vector<uint16_t> changed(rowCount, 0);
    ScanDifferences(A.data(), B.data(), n, 0, [&](size_t off)
    {
        changed[off / kDiffRowBytes] |= static_cast<uint16_t>(1u << (off % kDiffRowBytes));
        return true;
    });

    std::vector<uint8_t> keep(rowCount, opts.changesOnly ? 0 : 1);
    if (opts.changesOnly)
    {
        size_t marked = 0;   // rows below this are already kept, so each row is marked once
        for (size_t r = 0; r < rowCount; ++r)
        {
            if (!changed[r]) continue;
            const size_t lo = std::max(marked, r >= opts.contextRows ? r - opts.contextRows : 0);
            const size_t hi = std::min(rowCount - 1, r + static_cast<size_t>(opts.contextRows));
            for (size_t k = lo; k <= hi; ++k) keep[k] = 1;
            marked = hi + 1;
        }
    }

    if (!opts.changesOnly) rows.reserve(rowCount);
    for (size_t r = 0; r < rowCount; ++r)
    {
        if (!keep[r]) continue;
        DiffRow row;
        row.ref = { region, start + static_cast<uint32_t>(r * kDiffRowBytes) };
        row.validMask = MaskOfFirst(static_cast<uint32_t>(std::min<size_t>(kDiffRowBytes, n - r * kDiffRowBytes)));
        row.changedMask = changed[r];
        row.isContext = changed[r] == 0;
        // The previous kept row is rows.back(): a gap is any distance other than the next row.
        row.gapBefore = rows.empty() ? r != 0 : r != (rows.back().ref.offset - start) / kDiffRowBytes + 1;
        rows.push_back(row);
    }
    return rows;
}

// ---- CSV ---------------------------------------------------------------------------------------

namespace
{
// Bytes of one CSV line of region 't': "name,0x%08X,[0x%08X],0x%02X,0x%02X\n".
size_t CsvLineBytes(const RegionTraits& t)
{
    return std::strlen(t.name) + 23 + (HasBusAddress(t) ? 10 : 0);
}

void AppendCsvHeader(std::string& out, const DiffResult& diff)
{
    char line[160];
    auto origin = [&](const char* tag, const SnapshotOrigin& o)
    {
        const int n = std::snprintf(line, sizeof(line),
            "# %s: frame %llu, session %llu, timeline %llu, %s\n", tag,
            static_cast<unsigned long long>(o.frameNo), static_cast<unsigned long long>(o.sessionId),
            static_cast<unsigned long long>(o.timelineEpoch), o.liveHead ? "live head" : "rewind frame");
        out.append(line, static_cast<size_t>(n));
    };
    out += "# Saturn Explorer memory diff\n";
    origin("A", diff.a->origin);
    origin("B", diff.b->origin);
    out += "region,offset,bus_address,old,new\n";
}
}  // namespace

CsvExport::CsvExport(const DiffResult& diff, const RegionId* only) : mDiff(diff)
{
    mHasOnly = only != nullptr;
    if (only) mOnly = *only;
    // Without every region's count there is nothing to check the output against, and an export
    // that cannot be checked must not pass for a complete one.
    if (!diff.a || !diff.b || diff.IsBlock() || diff.regions.size() != kRegionCount)
    {
        mResult = CsvResult::IntegrityError;
        mFinished = true;
        return;
    }
    std::string header;
    AppendCsvHeader(header, diff);
    mTotalBytes = header.size();
    for (size_t i = 0; i < kRegionCount; ++i)
    {
        if (mHasOnly && mOnly != static_cast<RegionId>(i)) continue;
        mTotalLines += diff.regions[i].changedBytes;
        mTotalBytes += static_cast<uint64_t>(diff.regions[i].changedBytes) * CsvLineBytes(Traits(static_cast<RegionId>(i)));
    }
}

bool CsvExport::Step(CsvSink& sink, uint32_t maxLines)
{
    if (mFinished) return true;

    constexpr size_t kFlushBytes = 1u << 16;
    std::string buf;
    buf.reserve(kFlushBytes + 256);
    bool cancelled = false;
    auto flush = [&]()
    {
        if (!buf.empty() && !sink.Write(buf.data(), buf.size())) cancelled = true;
        buf.clear();
    };
    if (!mHeaderWritten)
    {
        AppendCsvHeader(buf, mDiff);
        mHeaderWritten = true;
    }

    uint32_t budget = maxLines;
    bool paused = false;
    char line[160];
    while (mRegion < kRegionCount && !cancelled && !paused)
    {
        const RegionId id = static_cast<RegionId>(mRegion);
        if (mHasOnly && mOnly != id) { ++mRegion; continue; }
        const RegionTraits& t = Traits(id);
        const std::vector<uint8_t>& A = mDiff.a->regions[mRegion].bytes;
        const std::vector<uint8_t>& B = mDiff.b->regions[mRegion].bytes;
        const bool hasBus = HasBusAddress(t);
        ScanDifferences(A.data(), B.data(), A.size(), mOffset, [&](size_t off)
        {
            char bus[16] = "";   // empty for a region with no bus address
            if (hasBus)
                std::snprintf(bus, sizeof(bus), "0x%08X", static_cast<unsigned>(t.busBase + off));
            const int n = std::snprintf(line, sizeof(line), "%s,0x%08X,%s,0x%02X,0x%02X\n", t.name,
                                        static_cast<unsigned>(off), bus, A[off], B[off]);
            buf.append(line, static_cast<size_t>(n));
            ++mRegionLines;
            ++mLines;
            mOffset = off + 1;   // where the next step resumes
            if (buf.size() >= kFlushBytes) flush();
            if (budget && --budget == 0) paused = true;
            return !cancelled && !paused;
        });
        if (cancelled || paused) break;
        // A short file must never pass for a complete export.
        if (mRegionLines != mDiff.regions[mRegion].changedBytes)
        {
            flush();
            mResult = CsvResult::IntegrityError;
            mFinished = true;
            return true;
        }
        ++mRegion;
        mOffset = 0;
        mRegionLines = 0;
    }
    flush();
    if (cancelled) { mResult = CsvResult::Cancelled; mFinished = true; }
    else if (!paused) mFinished = true;   // mResult stays Ok
    return mFinished;
}

CsvResult WriteCsv(const DiffResult& diff, const RegionId* only, CsvSink& sink)
{
    CsvExport out(diff, only);
    out.Step(sink, 0);
    return out.Result();
}

std::string CsvFileName(const DiffResult& diff, const RegionId* only)
{
    std::string name = "saturn_memory_diff_" + std::to_string(diff.a->origin.frameNo) + "_" +
                       std::to_string(diff.b->origin.frameNo);
    if (only)
    {
        name += '_';
        for (const char* c = Traits(*only).name; *c; ++c)
            name += *c == ' ' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(*c)));
    }
    return name + ".csv";
}

}  // namespace sfe
