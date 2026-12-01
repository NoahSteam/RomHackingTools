#include "Theme.h"
#include "MemoryComparePanel.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "imgui.h"
#include "PanelWidgets.h"

namespace sfe
{

namespace
{
ImU32 kColAddr() { return ui::Color(IM_COL32(150, 150, 160, 255), IM_COL32(89,101,121,255)); }
ImU32 kColByte() { return ui::Color(IM_COL32(210, 210, 215, 255), IM_COL32(36,43,54,255)); }
ImU32 kColDim() { return ui::Color(IM_COL32(110, 110, 120, 255), IM_COL32(89,101,121,255)); }   // bytes in rows shown only as context
ImU32 kColHot() { return ui::Color(IM_COL32(255, 255, 255, 255), IM_COL32(105,45,0,255)); }   // a changed byte
ImU32 kColSel() { return ui::Color(IM_COL32(70, 110, 90, 170), IM_COL32(177,220,224,210)); }
ImU32 kColHover() { return ui::Color(IM_COL32(80, 90, 110, 110), IM_COL32(150,170,195,65)); }
// Side colours: A is the baseline (blue), B the comparison (orange). The same two tint the
// changed bytes in their own columns and the card titles, so a glance says which side is which.
const ImU32  kTint[2]  = { CompareSideColor(0, 160), CompareSideColor(1, 160) };   // a changed byte, per side

constexpr float kByteGap = 4.0f;
constexpr float kPadX = 4.0f;

const ImU32 kSwatch[kRegionCount] = {
    IM_COL32(120, 140, 170, 255), IM_COL32(120, 140, 170, 255),   // work RAM
    IM_COL32(210, 190, 70, 255),                                   // sound RAM
    IM_COL32(225, 140, 50, 255), IM_COL32(225, 140, 50, 255),     // VDP1 RAM / FB
    IM_COL32(225, 140, 50, 255),                                   // VDP1 regs
    IM_COL32(110, 190, 110, 255),                                  // VDP2 RAM
    IM_COL32(170, 110, 200, 255),                                  // colour RAM
    IM_COL32(110, 190, 110, 255),                                  // VDP2 regs
};

std::string Group(uint64_t n)
{
    std::string s = std::to_string(n);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), ",");
    return s;
}

std::string FormatSize(uint32_t bytes)
{
    char b[32];
    if (bytes >= 0x100000u && bytes % 0x100000u == 0) std::snprintf(b, sizeof(b), "%u MiB", bytes / 0x100000u);
    else if (bytes >= 0x400u && bytes % 0x400u == 0)  std::snprintf(b, sizeof(b), "%u KiB", bytes / 0x400u);
    else                                              std::snprintf(b, sizeof(b), "%u B", bytes);
    return b;
}

// Frames are 60 Hz here; PAL titles read slightly off, so the frame number stays authoritative.
std::string FormatTime(uint64_t frame)
{
    const uint64_t ms = frame * 1000u / 60u;
    char b[32];
    std::snprintf(b, sizeof(b), "%02u:%02u.%03u", static_cast<unsigned>(ms / 60000u),
                  static_cast<unsigned>((ms / 1000u) % 60u), static_cast<unsigned>(ms % 1000u));
    return b;
}

ImU32 ByteColor(const DiffRow& r, int k)
{
    return (r.changedMask & (1u << k)) ? kColHot() : (r.isContext ? kColDim() : kColByte());
}

// Address label for a row. Bus-addressed regions show the address the rest of the app uses; an
// image or register file has no bus address worth showing, so it is region-qualified instead.
std::string RowLabel(const RegionRef& ref)
{
    const RegionTraits& t = Traits(ref.id);
    char b[40];
    if (t.space == AddressSpace::Sh2Bus) std::snprintf(b, sizeof(b), "%08X", t.busBase + ref.offset);
    else                                  std::snprintf(b, sizeof(b), "%s+%X", t.name, ref.offset);
    return b;
}

const char* NoBreakReason(RegionId id)
{
    if (Traits(id).space == AddressSpace::DeviceImage)
        return "This is an image drawn by the VDP, not memory written over the bus.";
    return "A write watchpoint cannot observe this region.";
}

// The hint on an enabled Break on Write.
const char* BreakNote()
{
    return "Breaks in the running game, not the snapshot.";
}

bool EqualsNoCase(const char* a, size_t alen, const char* b)
{
    size_t bi = 0;
    for (size_t i = 0; i < alen; ++i)
    {
        if (a[i] == ' ') continue;
        while (b[bi] == ' ') ++bi;
        if (!b[bi] || std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[bi]))) return false;
        ++bi;
    }
    while (b[bi] == ' ') ++bi;
    return b[bi] == '\0';
}

// Hex digits only, optionally after 0x and surrounded by spaces. No sign, and nothing wider than 32
// bits: strtoul would wrap "106034F20" into a valid address on a 64-bit unsigned long, and accepts a
// leading '-'.
bool ParseHex(const char* s, uint32_t* out)
{
    while (*s == ' ') ++s;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    uint64_t v = 0;
    size_t digits = 0;
    for (; std::isxdigit(static_cast<unsigned char>(*s)); ++s, ++digits)
    {
        const char c = *s;
        v = v * 16 + static_cast<uint64_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
        if (v > 0xFFFFFFFFull) return false;
    }
    while (*s == ' ') ++s;
    if (digits == 0 || *s != '\0') return false;
    *out = static_cast<uint32_t>(v);
    return true;
}

}  // namespace

bool MemoryComparePanel::ParseLocation(const char* text, RegionRef* out)
{
    const char* plus = std::strchr(text, '+');
    uint32_t v = 0;
    if (!plus)
        return ParseHex(text, &v) && Resolve(v, out) && InCompare(out->id);
    for (size_t i = 0; i < kRegionCount; ++i)
    {
        const RegionTraits& t = Traits(static_cast<RegionId>(i));
        if (!InCompare(t.id)) continue;
        if (!EqualsNoCase(text, static_cast<size_t>(plus - text), t.name)) continue;
        if (!ParseHex(plus + 1, &v) || v >= t.size) return false;
        *out = { t.id, v };
        return true;
    }
    return false;
}

bool MemoryComparePanel::ActionEnabled(Action action, RegionId region)
{
    const uint8_t caps = Traits(region).caps;
    switch (action)
    {
    case Action::GoToMemory:     return (caps & kCapNavigate) != 0;
    case Action::AddWatch:       return (caps & kCapWatch) != 0;
    case Action::BreakOnWrite:   return (caps & kCapBreakWrite) != 0;
    case Action::ViewInAssembly: return (caps & kCapSh2Code) != 0;
    case Action::ExportDiff:
    case Action::GoToFrame:      return true;
    }
    return false;
}

// Advance of each printable ASCII character at the current font and size: measured once per font,
// not per cell per frame (the ASCII columns are about 1500 cells on screen).
const float* MemoryComparePanel::AsciiAdvance()
{
    if (mAdvanceFont != ImGui::GetFont() || mAdvanceSize != ImGui::GetFontSize())
    {
        for (int i = 0; i < 95; ++i)
        {
            const char ch = static_cast<char>(0x20 + i);
            mAsciiAdvance[i] = ImGui::CalcTextSize(&ch, &ch + 1).x;
        }
        mAdvanceFont = ImGui::GetFont();
        mAdvanceSize = ImGui::GetFontSize();
    }
    return mAsciiAdvance;
}

MemoryComparePanel::GridMetrics MemoryComparePanel::Metrics()
{
    // The widest hex digit sets the byte width (proportional digits A-D are wider than F).
    float digitW = 0.0f;
    for (const char* d = "0123456789ABCDEF"; *d; ++d)
        digitW = std::max(digitW, ImGui::CalcTextSize(d, d + 1).x);
    GridMetrics m;
    m.byteW = digitW * 2.0f + kByteGap;
    m.asciiW = ImGui::CalcTextSize("W").x;
    m.rowH = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2.0f;
    return m;
}

bool MemoryComparePanel::TakeRequest(Request& out)
{
    if (!mRequested) return false;
    out = mRequest;
    mRequested = false;
    return true;
}

void MemoryComparePanel::Raise(Action action, Side side)
{
    mRequest = Request();
    mRequest.action = action;
    mRequest.side = side;
    if (mSelValid)
    {
        mRequest.ref = { mSelRegion, mSelLo };
        const uint32_t len = mSelHi - mSelLo + 1;
        mRequest.size = len >= 4 ? 4u : len >= 2 ? 2u : 1u;
    }
    mRequested = true;
}

void MemoryComparePanel::RaiseExport(bool allRegions, RegionId region)
{
    Raise(Action::ExportDiff, Side::A);
    mRequest.allRegions = allRegions;
    mRequest.exportRegion = region;
}

bool MemoryComparePanel::InSelection(RegionId region, uint32_t offset) const
{
    return mSelValid && mSelRegion == region && offset >= mSelLo && offset <= mSelHi;
}

int MemoryComparePanel::FindLine(const RegionRef& ref) const
{
    const uint32_t rowStart = ref.offset - ref.offset % kDiffRowBytes;
    for (size_t i = 0; i < mLines.size(); ++i)
        if (mLines[i].kind == Line::Row && mLines[i].region == ref.id && mLines[i].row.ref.offset == rowStart)
            return static_cast<int>(i);
    return -1;
}

void MemoryComparePanel::GoTo(const RegionRef& ref)
{
    mStatus.clear();
    if (mRegionSel >= 0) mRegionSel = static_cast<int>(ref.id);   // follow into the region, but leave All alone
    SelectByte(ref, false);
    // Resolved in Draw: the lines of the byte's region may not exist until then.
    mPendingJump = ref;
    mHavePendingJump = true;
}

void MemoryComparePanel::SelectByte(const RegionRef& ref, bool extend)
{
    if (extend && mSelValid && mSelRegion == ref.id)
    {
        mSelLo = std::min(mSelAnchor, ref.offset);
        mSelHi = std::max(mSelAnchor, ref.offset);
        return;
    }
    mSelValid = true;
    mSelRegion = ref.id;
    mSelLo = mSelHi = mSelAnchor = ref.offset;
}

void MemoryComparePanel::EnsureLines(const DiffResult& diff)
{
    const BuildKey key = Key();
    if (mLinesValid && key == mBuilt) return;

    mLines.clear();
    DiffOptions o;
    o.changesOnly = !diff.IsBlock() && mChangesOnly;
    if (!mShowContext) o.contextRows = 0;
    const int region = diff.IsBlock() ? static_cast<int>(diff.blockStart.id) : mRegionSel;
    const bool all = region < 0;
    for (size_t i = 0; i < kRegionCount; ++i)
    {
        if (!all && static_cast<int>(i) != region) continue;
        const RegionId id = static_cast<RegionId>(i);
        const std::vector<DiffRow> rows = BuildRows(diff, id, o);
        if (rows.empty()) continue;
        if (all)
        {
            Line h;
            h.kind = Line::Header;
            h.region = id;
            h.count = diff.regions[i].changedBytes;
            mLines.push_back(h);
        }
        uint32_t nextRow = 0;   // the row index just past the previous kept row
        for (const DiffRow& r : rows)
        {
            const uint32_t idx = r.ref.offset / kDiffRowBytes;
            if (r.gapBefore)
            {
                Line g;
                g.kind = Line::Gap;
                g.region = id;
                g.count = idx - nextRow;
                mLines.push_back(g);
            }
            Line l;
            l.kind = Line::Row;
            l.region = id;
            l.row = r;
            mLines.push_back(l);
            nextRow = idx + 1;
        }
    }
    mBuilt = key;
    mLinesValid = true;
}

void MemoryComparePanel::Draw(const DiffResult* diff, bool aAttached, bool bAttached)
{
    if (mFocusRequested) { ImGui::SetNextWindowFocus(); mFocusRequested = false; }
    const bool open = ImGui::Begin("Memory Compare");
    mAttached[0] = aAttached;
    mAttached[1] = bAttached;
    if (open) DrawBody(diff);
    ImGui::End();
}

void MemoryComparePanel::DrawBody(const DiffResult* diff)
{
    if (!diff || !diff->a || !diff->b)
    {
        ImGui::TextDisabled("Right-click the rewind timeline to set Compare Frame A and Compare Frame B,\n"
                            "then click Compare Memory...");
        return;
    }

    // A new comparison starts from a clean view: neither the selection nor a jump still waiting
    // for its rows carries over onto different bytes. Identity is the shared_ptr control block
    // (weak_ptr::owner_before), not an address, which a freed snapshot's replacement can reuse.
    if (mPairA.owner_before(diff->a) || diff->a.owner_before(mPairA) ||
        mPairB.owner_before(diff->b) || diff->b.owner_before(mPairB))
    {
        mPairA = diff->a;
        mPairB = diff->b;
        mSelValid = false;
        mRegionSel = -1;
        mHavePendingJump = false;
        mScrollLine = diff->IsBlock() ? 0 : -1;
        mStatus.clear();
        mLinesValid = false;
    }

    if (diff->IsBlock())
    {
        EnsureLines(*diff);
        DrawGrid(*diff);
        return;
    }

    DrawCards(*diff);
    DrawToolbar();

    if (diff->TotalChangedBytes() == 0)
    {
        ImGui::Separator();
        ImGui::TextDisabled("No differences between frame %llu and frame %llu.",
                            static_cast<unsigned long long>(diff->a->origin.frameNo),
                            static_cast<unsigned long long>(diff->b->origin.frameNo));
        return;
    }

    const float lh = ImGui::GetTextLineHeightWithSpacing();
    const float avail = ImGui::GetContentRegionAvail().y;
    const float minTop = lh * 3.0f, minBottom = lh * 4.0f;
    const bool roomy = avail - SplitterHeight() >= minTop + minBottom;
    if (mSplitTop <= 0.0f && roomy) mSplitTop = lh * 7.0f;
    const float topH = SplitTopHeight(mSplitTop, avail, minTop, minBottom);
    if (roomy) mSplitTop = topH;
    if (topH > 0.0f)
    {
        DrawSummary(*diff, topH);
        HorizontalSplitter("##cmpsplit", mSplitTop, avail, minTop, minBottom);
    }

    // After the summary, so a click there shows its region's lines this frame, not the next.
    EnsureLines(*diff);
    if (mHavePendingJump)
    {
        mHavePendingJump = false;
        int line = FindLine(mPendingJump);
        if (line < 0 && mChangesOnly)
        {
            mChangesOnly = false;
            mStatus = "Changes Only turned off to show that row.";
            EnsureLines(*diff);
            line = FindLine(mPendingJump);
        }
        mScrollLine = line;
    }
    DrawGrid(*diff);
}

void MemoryComparePanel::DrawCards(const DiffResult& diff)
{
    if (!ImGui::BeginTable("cmpcards", 2, ImGuiTableFlags_SizingStretchSame)) return;
    for (int s = 0; s < 2; ++s)
    {
        const MemSnapshot& snap = s == 0 ? *diff.a : *diff.b;
        const bool isA = s == 0;
        const bool attached = mAttached[s];
        ImGui::TableNextColumn();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(CompareSideColor(s)),
                           isA ? "Frame A (baseline)" : "Frame B (compare)");
        ImGui::Text("%llu", static_cast<unsigned long long>(snap.origin.frameNo));
        ImGui::SameLine();
        ImGui::TextDisabled("%s  -  %s", FormatTime(snap.origin.frameNo).c_str(),
                            snap.origin.liveHead ? "live head" : "rewind frame");
        if (!attached)
        {
            ImGui::SameLine();
            ImGui::TextColored(ui::Color(ImVec4(0.85f, 0.65f, 0.3f, 1.0f), ImVec4(0.50f,0.36f,0.0f,1)), "[detached]");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("This frame is no longer in the rewind history. The snapshot is kept\n"
                                  "and still compares, but the timeline cannot go to it.");
        }
    }
    ImGui::EndTable();
}

void MemoryComparePanel::DrawToolbar()
{
    // The controls wrap: each stays on the line only if it fits in the window, so a narrow dock
    // never pushes one out of reach (the grid's own scrollbar does not scroll the toolbar).
    const ImGuiStyle& style = ImGui::GetStyle();
    const float right = ImGui::GetCurrentWindow()->WorkRect.Max.x;
    auto buttonW = [&](const char* label) { return ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.0f; };
    auto checkW = [&](const char* label) { return ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize(label).x; };
    auto place = [&](float width)
    {
        if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + width <= right) ImGui::SameLine();
    };

    ImGui::Checkbox("Changes Only", &mChangesOnly);
    char ctx[40];
    std::snprintf(ctx, sizeof(ctx), "Show Context (%u lines)", DiffOptions().contextRows);
    place(checkW(ctx));
    ImGui::Checkbox(ctx, &mShowContext);
    // The region the summary has selected, or every region when it is on All Memory.
    place(buttonW("Export..."));
    if (ImGui::Button("Export..."))
        RaiseExport(mRegionSel < 0, mRegionSel < 0 ? RegionId::Lwram : static_cast<RegionId>(mRegionSel));
    for (int s = 0; s < 2; ++s)
    {
        const bool attached = mAttached[s];
        const char* label = s == 0 ? "Go to A" : "Go to B";
        place(buttonW(label));
        ImGui::BeginDisabled(!attached);
        if (ImGui::Button(label)) Raise(Action::GoToFrame, s == 0 ? Side::A : Side::B);
        ImGui::EndDisabled();
        if (!attached && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("That frame is no longer in the rewind history.");
    }

    // The jump controls move together: label, box and Go start a new line as a group, and the box
    // shrinks to what is left rather than running past the edge.
    const float labelW = ImGui::CalcTextSize("Jump to:").x, goW = buttonW("Go");
    const float gap = style.ItemSpacing.x;
    place(labelW + gap + 60.0f + gap + goW);
    ImGui::TextUnformatted("Jump to:");
    ImGui::SameLine();
    const float room = right - ImGui::GetCursorScreenPos().x - gap - goW;
    ImGui::SetNextItemWidth(std::max(60.0f, std::min(150.0f, room)));
    bool go = ImGui::InputText("##cmpjump", mJumpBuf, sizeof(mJumpBuf), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    go |= ImGui::Button("Go");
    if (go)
    {
        RegionRef ref;
        if (ParseLocation(mJumpBuf, &ref)) GoTo(ref);
        else mStatus = "Not a captured address. Use a bus address (06034F20) or Region+offset (HWRAM+34F20).";
    }
    if (!mStatus.empty()) ImGui::TextDisabled("%s", mStatus.c_str());
}

void MemoryComparePanel::DrawSummary(const DiffResult& diff, float height)
{
    const ImGuiTableFlags tf = ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersOuter |
                               ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
    if (!ImGui::BeginTable("cmpsummary", 4, tf, ImVec2(0.0f, height))) return;
    ImGui::TableSetupColumn("Region", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("Changed Bytes", ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableSetupColumn("Changed Ranges", ImGuiTableColumnFlags_WidthStretch, 1.5f);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();

    auto row = [&](int sel, const char* name, const std::string& size, uint64_t bytes, uint64_t ranges)
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushID(sel);
        const bool none = bytes == 0;
        if (none) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float indent = ImGui::GetTextLineHeight();
        if (sel >= 0)
        {
            const float sz = indent * 0.6f;
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + (indent - sz) * 0.5f),
                                                      ImVec2(p.x + sz, p.y + (indent + sz) * 0.5f), kSwatch[sel]);
        }
        // The Selectable spans the whole row; its label starts at the cursor, so indenting
        // leaves room for the swatch.
        ImGui::Indent(indent);
        if (RowSelectable(name, mRegionSel == sel, false)) mRegionSel = sel;
        ImGui::Unindent(indent);
        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted(size.c_str());
        ImGui::TableSetColumnIndex(2);
        ImGui::TextUnformatted(Group(bytes).c_str());
        ImGui::TableSetColumnIndex(3);
        ImGui::TextUnformatted(ranges ? Group(ranges).c_str() : "-");
        if (none) ImGui::PopStyleColor();
        ImGui::PopID();
    };

    uint64_t total = 0, totalRanges = 0;
    uint32_t totalSize = 0;
    for (const RegionDiff& r : diff.regions) { total += r.changedBytes; totalRanges += r.rangeCount; }
    for (size_t i = 0; i < kRegionCount; ++i) totalSize += SnapshotSize(static_cast<RegionId>(i));
    row(-1, "All Memory", FormatSize(totalSize), total, totalRanges);
    for (size_t i = 0; i < kRegionCount; ++i)
    {
        const RegionTraits& t = Traits(static_cast<RegionId>(i));
        if (!InCompare(t.id)) continue;
        row(static_cast<int>(i), t.name, FormatSize(t.size), diff.regions[i].changedBytes,
            diff.regions[i].rangeCount);
    }
    ImGui::EndTable();
}

void MemoryComparePanel::DrawGrid(const DiffResult& diff)
{
    const GridMetrics gm = Metrics();
    const float rowBytes = static_cast<float>(kDiffRowBytes);
    const float hexW = gm.byteW * rowBytes + kPadX;
    const float asciiW = gm.asciiW * rowBytes + kPadX;
    const float* advance = AsciiAdvance();
    float addrW = 0.0f;
    for (size_t i = 0; i < kRegionCount; ++i)
        addrW = std::max(addrW, ImGui::CalcTextSize(RowLabel({ static_cast<RegionId>(i), 0xFFFFF }).c_str()).x);
    addrW += kPadX * 2.0f;

    const ImGuiID popupId = ImGui::GetID("cmpctx");
    bool openPopup = false;

    const ImGuiTableFlags tf = ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                               ImGuiTableFlags_BordersOuter | ImGuiTableFlags_SizingFixedFit;
    if (ImGui::BeginTable("cmpgrid", 5, tf, ImVec2(0.0f, 0.0f)))
    {
        std::string blockLabel;
        const uint32_t start = diff.IsBlock() ? diff.blockStart.offset : 0;
        if (diff.IsBlock())
        {
            const RegionRef begin = diff.blockStart;
            const auto size = static_cast<uint32_t>(diff.a->regions[static_cast<size_t>(begin.id)].bytes.size());
            blockLabel = std::string(" - ") + Traits(begin.id).name + " " + RowLabel(begin) + "-" +
                         RowLabel({ begin.id, start + size - 1 });
        }
        const std::string hA = "Frame A (" + std::to_string(diff.a->origin.frameNo) + ")" + blockLabel;
        const std::string hB = "Frame B (" + std::to_string(diff.b->origin.frameNo) + ")" + blockLabel;
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, addrW);
        ImGui::TableSetupColumn(hA.c_str(), ImGuiTableColumnFlags_WidthFixed,
                                std::max(hexW, ImGui::CalcTextSize(hA.c_str()).x));
        ImGui::TableSetupColumn(hB.c_str(), ImGuiTableColumnFlags_WidthFixed,
                                std::max(hexW, ImGui::CalcTextSize(hB.c_str()).x));
        ImGui::TableSetupColumn("ASCII (A)", ImGuiTableColumnFlags_WidthFixed, asciiW);
        ImGui::TableSetupColumn("ASCII (B)", ImGuiTableColumnFlags_WidthFixed, asciiW);
        ImGui::TableHeadersRow();

        if (mScrollLine >= 0)
        {
            ImGui::SetScrollY(static_cast<float>(mScrollLine) * gm.rowH);
            mScrollLine = -1;
        }

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float lineH = ImGui::GetTextLineHeight();
        static const char kHex[] = "0123456789ABCDEF";

        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(mLines.size()), gm.rowH);
        while (clip.Step())
        {
            for (int li = clip.DisplayStart; li < clip.DisplayEnd; ++li)
            {
                const Line& line = mLines[static_cast<size_t>(li)];
                ImGui::TableNextRow(0, gm.rowH);

                if (line.kind == Line::Header)
                {
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextColored(ui::Color(ImVec4(0.8f, 0.85f, 0.95f, 1.0f), ImVec4(0.14f,0.17f,0.21f,1.0f)), "%s", Traits(line.region).name);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextDisabled("%s changed bytes", Group(line.count).c_str());
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ui::Color(IM_COL32(60, 70, 90, 90), IM_COL32(233,237,242,255)));
                    continue;
                }
                if (line.kind == Line::Gap)
                {
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextDisabled("... %s identical rows", Group(line.count).c_str());
                    continue;
                }

                const DiffRow& r = line.row;
                const size_t ri = static_cast<size_t>(r.ref.id);
                ImGui::PushID(li);

                ImGui::TableSetColumnIndex(0);
                ImGui::PushStyleColor(ImGuiCol_Text, kColAddr());
                ImGui::TextUnformatted(RowLabel(r.ref).c_str());
                ImGui::PopStyleColor();

                for (int side = 0; side < 2; ++side)
                {
                    const Side thisSide = side == 0 ? Side::A : Side::B;
                    const std::vector<uint8_t>& bytes = (side == 0 ? diff.a : diff.b)->regions[ri].bytes;

                    // Hex cell: one invisible button over the 16 bytes, so one click target per
                    // side, with the byte under the pointer worked out from its x.
                    ImGui::TableSetColumnIndex(1 + side);
                    const ImVec2 p = ImGui::GetCursorScreenPos();
                    ImGui::PushID(side);
                    ImGui::InvisibleButton("##hex", ImVec2(gm.byteW * rowBytes, lineH));
                    int hovByte = -1;
                    if (ImGui::IsItemHovered())
                    {
                        hovByte = std::min(static_cast<int>(kDiffRowBytes) - 1, std::max(0, static_cast<int>((ImGui::GetIO().MousePos.x - p.x) / gm.byteW)));
                        if (!(r.validMask & (1u << hovByte))) hovByte = -1;
                    }
                    if (hovByte >= 0)
                    {
                        const RegionRef clicked = { r.ref.id, r.ref.offset + static_cast<uint32_t>(hovByte) };
                        if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
                        {
                            SelectByte(clicked, ImGui::GetIO().KeyShift);
                            mSelSide = thisSide;
                        }
                        if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                        {
                            if (!InSelection(clicked.id, clicked.offset)) SelectByte(clicked, false);
                            mSelSide = thisSide;
                            openPopup = true;
                        }
                    }
                    for (int k = 0; k < static_cast<int>(kDiffRowBytes); ++k)
                    {
                        if (!(r.validMask & (1u << k))) continue;
                        const uint32_t off = r.ref.offset + static_cast<uint32_t>(k);
                        const ImVec2 bp(p.x + k * gm.byteW, p.y);
                        const ImVec2 be(bp.x + gm.byteW - 1.0f, bp.y + lineH);
                        if (r.changedMask & (1u << k)) dl->AddRectFilled(bp, be, kTint[side]);
                        if (InSelection(r.ref.id, off)) dl->AddRectFilled(bp, be, kColSel());
                        else if (k == hovByte)          dl->AddRectFilled(bp, be, kColHover());
                        const uint8_t value = bytes[off - start];
                        const char digits[2] = { kHex[value >> 4], kHex[value & 15] };
                        dl->AddText(ImVec2(bp.x + kByteGap * 0.5f, bp.y), ByteColor(r, k), digits, digits + 2);
                    }
                    ImGui::PopID();
                }

                for (int side = 0; side < 2; ++side)
                {
                    const std::vector<uint8_t>& bytes = (side == 0 ? diff.a : diff.b)->regions[ri].bytes;
                    ImGui::TableSetColumnIndex(3 + side);
                    const ImVec2 p = ImGui::GetCursorScreenPos();
                    ImGui::Dummy(ImVec2(gm.asciiW * rowBytes, lineH));
                    for (int k = 0; k < static_cast<int>(kDiffRowBytes); ++k)
                    {
                        if (!(r.validMask & (1u << k))) continue;
                        const ImVec2 cp(p.x + k * gm.asciiW, p.y);
                        if (r.changedMask & (1u << k))
                            dl->AddRectFilled(cp, ImVec2(cp.x + gm.asciiW, cp.y + lineH), kTint[side]);
                        const uint8_t c = bytes[r.ref.offset - start + static_cast<uint32_t>(k)];
                        const char ch = (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '.';
                        const float w = advance[ch - 0x20];
                        dl->AddText(ImVec2(cp.x + (gm.asciiW - w) * 0.5f, cp.y), ByteColor(r, k), &ch, &ch + 1);
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
    if (openPopup) ImGui::OpenPopup(popupId);
    DrawContextMenu(diff.IsBlock());
}

void MemoryComparePanel::DrawContextMenu(bool blockOnly)
{
    if (!ImGui::BeginPopup("cmpctx")) return;
    if (!mSelValid) { ImGui::EndPopup(); return; }
    const bool isA = mSelSide == Side::A;
    const bool attached = mAttached[isA ? 0 : 1];
    ImGui::TextDisabled("%s  %s  (frame %c)", Traits(mSelRegion).name,
                        RowLabel({ mSelRegion, mSelLo }).c_str(), isA ? 'A' : 'B');
    ImGui::Separator();

    // 'why' explains a disabled item; 'note' is a hint shown while it is enabled.
    auto item = [&](const char* label, Action a, const char* why, const char* note)
    {
        const bool enabled = ActionEnabled(a, mSelRegion);
        if (ImGui::MenuItem(label, nullptr, false, enabled)) Raise(a, mSelSide);
        const char* tip = enabled ? note : why;
        if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", tip);
    };
    item(attached ? "Go to Memory" : "Go to Memory (current view)", Action::GoToMemory, nullptr,
         attached ? nullptr : "That frame is no longer in the rewind history, so the Memory tab\n"
                              "shows the current frame, not the snapshot.");
    item("Add to Watch", Action::AddWatch, nullptr, "Watches the running game, not the snapshot.");
    item("Break on Write", Action::BreakOnWrite, NoBreakReason(mSelRegion), BreakNote());
    item("View in Assembly", Action::ViewInAssembly, "Only work RAM holds SH-2 code.", nullptr);
    if (!blockOnly)
    {
        ImGui::Separator();
        if (ImGui::MenuItem("Export Diff (this region)")) RaiseExport(false, mSelRegion);
    }
    ImGui::EndPopup();
}

}  // namespace sfe
