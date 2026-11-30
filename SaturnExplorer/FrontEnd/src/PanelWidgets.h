// PanelWidgets — small shared helpers for the ImGui panels, kept in a header of their own
// so the interaction tests can exercise the same code the panels run (see
// FrontEnd/tests/PanelInteractionTests.cpp). Depends only on Dear ImGui — including
// imgui_internal.h, for the splitter behaviour ImGui keeps there.
#pragma once

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <functional>
#include <string>

#include "imgui.h"
#include "Theme.h"
// Deliberately without IMGUI_DEFINE_MATH_OPERATORS: imgui_internal.h rejects that define
// arriving after imgui.h, which is the order every panel .cpp already includes them in.
#include "imgui_internal.h"

namespace sfe
{

// An app-wide keyboard shortcut: fires whichever panel has focus.
//
// ImGui::Shortcut defaults to focused-window routing, which only matches when the window the
// call is made from is in the focus chain. App-level shortcuts are polled outside every panel
// window, so under the default they stop working the moment any panel (the Memory grid, say)
// takes focus. Global routing lifts that; a focused panel that registers the same chord
// itself still wins. Suppressed while a text field is capturing input or a modal dialog is
// open, so typing and dialogs are never hijacked.
inline bool AppShortcut(ImGuiKeyChord chord)
{
    if (ImGui::GetIO().WantTextInput) return false;
    if (ImGui::GetTopMostAndVisiblePopupModal()) return false;
    return ImGui::Shortcut(chord, ImGuiInputFlags_RouteGlobal);
}

// Flags for the Selectable that makes a whole table row clickable.
//
// A row Selectable uses SpanAllColumns, so its hit box covers the entire row, and it is
// submitted before the cells to its right. ImGui's hit test rejects an item once an
// earlier one owns HoveredId and did not opt into overlap (ImGui::ItemHoverable), so
// without AllowOverlap the row swallows every click in it -- any InputText/InputInt/button
// in a later column can be hovered but never activated. The click reads as a row click,
// and a second one as a double-click, so a row that navigates on double-click will run
// off and steal keyboard focus while the user is trying to type in a cell.
//
// Pass hasInteractiveCells = true whenever any column in the row submits a widget that
// takes clicks. AllowOverlap costs one frame of hover before the row itself is clickable,
// which is why it is not simply always on.
inline ImGuiSelectableFlags RowSelectableFlags(bool hasInteractiveCells)
{
    ImGuiSelectableFlags flags = ImGuiSelectableFlags_SpanAllColumns;
    if (hasInteractiveCells) flags |= ImGuiSelectableFlags_AllowOverlap;
    return flags;
}

// The whole-row Selectable itself: submit this as the row's first cell and it both selects
// the row and lets the cells beside it be clicked. Returns true on click or on
// keyboard selection when extraFlags includes SelectOnNav.
//
// 'framed' means the row carries widgets that draw a frame (edit boxes), which makes it a
// full frame tall. Two things then have to happen together, which is why they live here
// rather than at the call site:
//
//   * the Selectable is given that frame height, or its highlight covers one line of text
//     instead of the row;
//   * its label is centred inside that box. NOT AlignTextToFramePadding -- Selectable
//     derives its box from CursorPos + CurrLineTextBaseOffset (imgui_widgets.cpp), so the
//     frame-padding offset pushes the whole box down and the row grows to fit it: the row
//     ends up taller than its own contents and everything in it rides above centre.
//     Centring the label in the box puts it on exactly the baseline the framed widgets and
//     the AlignTextToFramePadding'd text cells use.
//
// Text cells elsewhere in a framed row still want AlignTextToFramePadding; it is only the
// row Selectable that must not have it.
inline bool RowSelectable(const char* label, bool selected, bool framed,
                          ImGuiSelectableFlags extraFlags = 0)
{
    const float height = framed ? ImGui::GetFrameHeight() : 0.0f;
    if (framed)
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
    const bool pressed = ImGui::Selectable(label, selected, RowSelectableFlags(framed) | extraFlags,
                                           ImVec2(0.0f, height));
    if (framed) ImGui::PopStyleVar();
    return pressed;
}

// Outline a table row as selected, for a row whose selection must stay visible while the mouse is
// elsewhere. 'rowMin'/'rowMax' are the row Selectable's rect (GetItemRectMin/Max right after
// RowSelectable); call it once the row's cells are in. That rect starts where the first cell's text
// does, so the outline goes out into the cell padding, or it would cover the first character. Drawn
// on the table's background channel, which spans every column and is clipped under a frozen header.
inline void RowOutline(ImVec2 rowMin, ImVec2 rowMax)
{
    const float padX = ImGui::GetStyle().CellPadding.x;
    ImGui::TablePushBackgroundChannel();
    ImGui::GetWindowDrawList()->AddRect(ImVec2(rowMin.x - padX + 1.0f, rowMin.y + 1.0f),
                                        ImVec2(rowMax.x + padX - 1.0f, rowMax.y - 1.0f),
                                        ui::SelectionOutline(), 0.0f, 0, 2.0f);
    ImGui::TablePopBackgroundChannel();
}

// Paint a thumbnail inside an existing row without submitting another layout or
// input item. The row selectable owns clicks, and large sprites cannot grow it.
inline void RowSpritePreview(ImTextureID texture, int imageWidth, int imageHeight,
                             ImVec2 origin, float width, float height)
{
    if (!texture || imageWidth <= 0 || imageHeight <= 0 || width <= 0 || height <= 0) return;
    const float scale = std::min(width / imageWidth, height / imageHeight);
    const ImVec2 size(imageWidth * scale, imageHeight * scale);
    const ImVec2 pos(origin.x + (width - size.x) * 0.5f, origin.y + (height - size.y) * 0.5f);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (int y = 0; y < static_cast<int>(size.y); y += 4)
        for (int x = 0; x < static_cast<int>(size.x); x += 4)
            draw->AddRectFilled(ImVec2(pos.x + x, pos.y + y),
                ImVec2(pos.x + std::min(float(x + 4), size.x), pos.y + std::min(float(y + 4), size.y)),
                ((x / 4 + y / 4) & 1) ? ui::Color(IM_COL32(65, 65, 70, 255), IM_COL32(255,255,255,255)) : ui::Color(IM_COL32(40, 40, 45, 255), IM_COL32(217,222,229,255)));
    draw->AddImage(texture, pos, ImVec2(pos.x + size.x, pos.y + size.y));
}

// Thickness of the draggable band between two stacked sections: wide enough to grab.
constexpr float kSplitterThickness = 6.0f;

// What the separator costs the two sections: its own band plus the item spacing above and
// below it. Leaving the spacing out oversizes the sections by that much, and the bottom
// one — which fills whatever is left — is the one that loses it.
inline float SplitterHeight()
{
    return kSplitterThickness + ImGui::GetStyle().ItemSpacing.y * 2.0f;
}

// Height for the top section of a vertical split, clamped so neither section can be
// dragged away entirely. 'avail' is the space the two sections and the separator share.
//
// When the panel is too short to honour both minimums the space is divided in their
// proportion instead of clamping one away: both sections scroll their own contents, so a
// squeezed section is still usable, whereas a zero-height one would vanish. Returns 0 when
// there is no room at all for a split, which the caller reads as "skip the split".
inline float SplitTopHeight(float stored, float avail, float minTop, float minBottom)
{
    const float room = avail - SplitterHeight();
    // room > 0 and room < minTop + minBottom together mean the sum is positive, so the
    // proportional branch cannot divide by zero.
    if (room <= 0.0f) return 0.0f;
    if (room < minTop + minBottom) return room * (minTop / (minTop + minBottom));
    if (stored < minTop) return minTop;
    if (stored > room - minBottom) return room - minBottom;
    return stored;
}

// The body of a one-field naming dialog (Rename Function), drawn inside BeginPopupModal. It
// closes the popup itself on OK / Enter / Cancel / Escape and says which.
// - The field has focus when the dialog opens, so a rename is type + Enter: a modal takes focus
//   itself, but not for an item in it. Focus set from code selects the whole text, so typing
//   replaces the old name.
// - Escape cancels. An active InputText takes Escape to revert its text and stop editing, so
//   without the check below Escape did nothing visible and the dialog stayed open.
enum class NameDialogResult { None, Ok, Cancel };
// - 'refuse', when given, judges the text as it stands after this frame's typing: a non-empty answer
//   is shown under the field, and OK / Enter then neither return Ok nor close the dialog.
inline NameDialogResult NameDialogBody(char* buf, size_t size,
                                       const std::function<std::string(const char*)>& refuse = nullptr,
                                       float width = 280.0f)
{
    ImGui::SetNextItemWidth(width);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = ImGui::InputText("##name", buf, size,
                                        ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string why = refuse ? refuse(buf) : std::string();
    const bool refused = !why.empty();
    if (refused && enter) ImGui::SetKeyboardFocusHere(-1);   // Enter ended the edit: hand the field back to fix it
    if (refused)
    {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", why.c_str());
        ImGui::PopTextWrapPos();
    }
    NameDialogResult r = NameDialogResult::None;
    if ((ImGui::Button("OK", ImVec2(90, 0)) || enter) && !refused) r = NameDialogResult::Ok;
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(90, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        r = NameDialogResult::Cancel;
    if (r != NameDialogResult::None) ImGui::CloseCurrentPopup();
    return r;
}

// The default layout's bottom debugger strip (SH-2 Assembly, SH-2 Pseudocode, Watch, Breakpoints),
// as a fraction of the dock's height: 24%, but enough for 'contentLines' lines of output, and
// never more than half, so the image views above stay usable. 24% alone left a 1470x956 laptop
// screen about four lines of assembly and pseudocode after Reset Layout. 'chromeLines' is what a
// panel spends before its first output line -- tab bar, toolbar, status line -- which the first
// version of this counted as output (it asked for 18 lines and the Mac showed 12). The cap wins on
// a short screen: a 1470x956 Mac gets half the window and 14 lines of pseudocode, not 16, and that
// is deliberate -- the image views above need the other half more than the strip needs two lines.
inline float BottomDockFraction(float dockHeight, float lineHeight, float contentLines = 16.0f,
                                float chromeLines = 7.0f)
{
    const float kBase = 0.24f, kMax = 0.50f;
    if (dockHeight <= 0.0f) return kBase;
    const float wanted = (contentLines + chromeLines) * lineHeight / dockHeight;
    return wanted < kBase ? kBase : (wanted > kMax ? kMax : wanted);
}

// The draggable separator itself, submitted between the two sections. 'height' is the top
// section's height and follows the pointer every frame of a drag; the return is the
// *commit* — true once, when a drag that moved something is released. Persisting on that
// rather than on every moved frame is what keeps a one-second drag from rewriting the
// settings file sixty times.
//
// ImGui's own SplitterBehavior does the dragging: it tracks the grab against the offset
// the press was made at (not the frame's mouse delta, which would jump the split by the
// whole travel when a click lands straight on the band), clamps both sections to their
// minimums, and renders the band in the Separator colours with the resize cursor. It only
// registers the item, so a Dummy advances the layout past the band.
inline bool HorizontalSplitter(const char* id, float& height, float avail,
                               float minTop, float minBottom)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImVec2 pos = window->DC.CursorPos;
    const ImRect bb(pos, ImVec2(pos.x + ImGui::GetContentRegionAvail().x,
                                pos.y + kSplitterThickness));
    float top = height;
    float bottom = avail - SplitterHeight() - height;
    ImGui::SplitterBehavior(bb, window->GetID(id), ImGuiAxis_Y, &top, &bottom,
                            minTop, minBottom, 0.0f);
    height = top;
    // Read before the Dummy: that submits an item of its own, and IsItemDeactivated...
    // reports on whichever item was submitted last.
    const bool committed = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::Dummy(ImVec2(0.0f, kSplitterThickness));
    return committed;
}

// Width for a combo box holding 'items': its widest entry, the frame padding on both
// sides, and the arrow button ImGui draws inside the frame (a square of the frame height).
// A hand-picked number instead clips the last character of the longest entry -- and the
// widest entry is measured rather than named, so adding one cannot quietly reintroduce
// that. Pass the same array the Combo gets.
inline float ComboWidth(const char* const items[], int count)
{
    float widest = 0.0f;
    for (int i = 0; i < count; ++i)
    {
        const float w = ImGui::CalcTextSize(items[i]).x;
        if (w > widest) widest = w;
    }
    return widest + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetFrameHeight();
}

// A status line whose height is ALWAYS reserved: exactly one text line, whether or not there is text.
//
// A notice that appears, wraps onto a second line and then expires used to push every row below it
// down and pull them back up, so a click, F2 or a right-click aimed at a row landed one row off. The
// space here never changes: the text is cut to the width with an ellipsis (never wrapped) and the
// full text is in a tooltip while the pointer is over the line. 'color' 0 = the normal text colour.
// 'tooltip', when not empty, is shown instead of the full text (a line that says WHAT, with the WHY on
// hover). 'reserveRight' keeps that much width at the right end free of text and of the hover area, for
// a control the caller puts there with SameLine (the Memory panel's Revert); the height is unchanged.
inline void FixedStatusLine(const std::string& text, ImU32 color = 0, const std::string& tooltip = std::string(),
                            float reserveRight = 0.0f)
{
    const float h = ImGui::GetTextLineHeight();
    const float w = (std::max)(1.0f, ImGui::GetContentRegionAvail().x - reserveRight);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(w, h));
    if (text.empty()) return;

    std::string shown = text;
    for (char& c : shown) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    if (ImGui::CalcTextSize(shown.c_str()).x > w)
    {
        // Longest prefix that fits with "..." after it, found by bisection on UTF-8 boundaries.
        size_t lo = 0, hi = shown.size();
        while (lo < hi)
        {
            size_t mid = lo + (hi - lo + 1) / 2;
            while (mid > lo && (static_cast<unsigned char>(shown[mid]) & 0xC0) == 0x80) --mid;   // not inside a character
            if (mid <= lo) { hi = lo; break; }
            const std::string cand = shown.substr(0, mid) + "...";
            if (ImGui::CalcTextSize(cand.c_str()).x <= w) lo = mid; else hi = mid - 1;
        }
        shown = shown.substr(0, lo) + "...";
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    // Clip the width only as far as it matters: the vertical bound runs into the item spacing below,
    // because some fonts draw descenders past the nominal line height and a tight clip shaves them.
    dl->PushClipRect(pos, ImVec2(pos.x + w, pos.y + ImGui::GetTextLineHeightWithSpacing()), true);
    dl->AddText(pos, color ? color : ImGui::GetColorU32(ImGuiCol_Text), shown.c_str());
    dl->PopClipRect();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40.0f);
        ImGui::TextUnformatted((tooltip.empty() ? text : tooltip).c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// Horizontally centre 'width' worth of content in the current table cell, for a column
// holding a small fixed-width group (two edit boxes, or "W x H") that the user can widen.
// Only ever shifts right, so it is a no-op when the column is too narrow to centre in.
inline void CenterInCell(float width)
{
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > width)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - width) * 0.5f);
}

// ImGui::TableHeadersRow() left-aligns every label. This is the same row with each name
// centred over its column, for tables whose cells are centred too -- a left-aligned header
// over centred values reads as misaligned. Hidden columns are skipped, so it stays correct
// when the user turns one off from the context menu.
inline void CenteredTableHeadersRow()
{
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    const int cols = ImGui::TableGetColumnCount();
    for (int col = 0; col < cols; ++col)
    {
        if (!ImGui::TableSetColumnIndex(col))
            continue;
        const char* name = ImGui::TableGetColumnName(col);
        CenterInCell(ImGui::CalcTextSize(name).x);
        ImGui::TableHeader(name);
    }
}

// Draw a checkerboard behind an image rect so transparent texels read clearly. Shared by
// every panel that shows an image with alpha (Texture Viewer, the per-layer viewers).
inline void Checkerboard(ImVec2 topLeft, ImVec2 size, float cell)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 br(topLeft.x + size.x, topLeft.y + size.y);
    // Flood the dark tone once and stamp only the light squares on top: a quad per cell
    // either way is about 2,800 for a 480x360 image at cell = 8, and this halves that for
    // one extra full-rect fill. Every visible panel pays it every frame.
    dl->AddRectFilled(topLeft, br, ui::Color(IM_COL32(48, 48, 54, 255), IM_COL32(217,222,229,255)));
    const int cols = static_cast<int>(size.x / cell) + 1;
    const int rows = static_cast<int>(size.y / cell) + 1;
    for (int r = 0; r < rows; ++r)
    {
        for (int c = (r & 1) ? 0 : 1; c < cols; c += 2)
        {
            const ImVec2 a(topLeft.x + c * cell, topLeft.y + r * cell);
            ImVec2 b(a.x + cell, a.y + cell);
            if (b.x > br.x) b.x = br.x;
            if (b.y > br.y) b.y = br.y;
            if (b.x <= a.x || b.y <= a.y) continue;
            dl->AddRectFilled(a, b, ui::Color(IM_COL32(70, 70, 78, 255), IM_COL32(255,255,255,255)));
        }
    }
}

// Place a w*h core-rendered image inside 'avail' at the Saturn's 4:3 output aspect, letter-
// or pillarboxed. The framebuffer's pixel count (320/352/640 wide, 224-480 tall) is
// stretched to fill 4:3 exactly as the hardware does — drawing the pixels square (320x224
// = 1.43:1) makes everything look too wide — so the horizontal and vertical scales differ.
// Returns the on-screen size; 'outPos' gets the top-left corner.
inline ImVec2 FitToDisplayAspect(const ImVec2& avail, ImVec2& outPos)
{
    const float dar = 4.0f / 3.0f;
    float fitW = avail.x;
    float fitH = avail.y;
    if (avail.y > 0.0f && avail.x / avail.y > dar) fitW = avail.y * dar;   // pillarbox
    else if (avail.y > 0.0f)                       fitH = avail.x / dar;   // letterbox
    const ImVec2 cur = ImGui::GetCursorScreenPos();
    outPos = ImVec2(cur.x + (avail.x - fitW) * 0.5f, cur.y + (avail.y - fitH) * 0.5f);
    return ImVec2(fitW, fitH);
}

// A small caption in the top-left corner of an image, drawn with a one-pixel drop shadow so
// it stays legible over whatever the image happens to show there.
inline void ImageCornerLabel(ImVec2 imagePos, const char* text)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 at(imagePos.x + 4.0f, imagePos.y + 3.0f);
    dl->AddText(ImVec2(at.x + 1.0f, at.y + 1.0f), IM_COL32(0, 0, 0, 200), text);
    dl->AddText(at, IM_COL32(255, 240, 120, 230), text);
}

// printf-style text, centred in the current table cell.
inline void TextCenteredInCell(const char* fmt, ...)
{
    char buf[128];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, args);
    va_end(args);
    CenterInCell(ImGui::CalcTextSize(buf).x);
    ImGui::TextUnformatted(buf);
}

}  // namespace sfe
