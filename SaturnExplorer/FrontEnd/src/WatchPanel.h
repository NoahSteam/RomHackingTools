// WatchPanel — the Watch Window UI. Owns the WatchList, renders the toolbar +
// table, drives the ~10 Hz batched refresh through an IMemoryBackend, and does
// inline editing, change highlighting, context menu, and JSON import/export.
// Emulator-agnostic: it talks to IMemoryBackend / IExpressionResolver only.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

#include "imgui.h"

#include "Debug/WatchList.h"
#include "Debug/MemoryBackend.h"
#include "Debug/BreakpointManager.h"
#include "Platform/IPlatform.h"

namespace sfe
{

class WatchPanel
{
public:
    WatchPanel();

    // Draw the "Watch" window. 'dt' is the frame delta (seconds) for the refresh
    // timer + highlight fade. Reads values via 'backend', resolves expressions via
    // 'resolver', uses 'platform' for import/export file dialogs, and adds
    // memory breakpoints to 'bps' from the "Break on..." menu. When the user picks
    // "View in Hex Editor" and 'outHexJump' is non-null, the watch's address is
    // written there for the App to reveal in the Hex Editor.
    // "View as Struct..." fills 'outViewAsStruct' (check .pending afterwards) with the
    // watch's address and name; the App forwards it to the Structs panel, which Watch
    // does not know about.
    struct ViewAsStructRequest
    {
        bool        pending = false;
        uint32_t    address = 0;
        std::string label;
    };
    void Draw(IMemoryBackend& backend, IExpressionResolver& resolver,
              IPlatform& platform, BreakpointManager& bps, float dt,
              uint32_t* outHexJump = nullptr,
              ViewAsStructRequest* outViewAsStruct = nullptr);

    // Session persistence: load/save the watch list to a file in the working dir.
    void LoadSession();
    bool SaveSession(std::string* error = nullptr) const;   // false, with the reason, when the file was not written (A9-57)

    // Add a watch programmatically (e.g. Assembly "Add Operand to Watch").
    void AddWatch(const std::string& name, const std::string& expr, WatchType type)
    {
        mList.Add(name, expr, type, true);
    }
    // The watches, read-only (tests, and whatever needs to look without owning the list).
    const WatchList& List() const { return mList; }

private:
    struct Row
    {
        bool        seeded = false;
        char        nameBuf[128] = {};
        char        exprBuf[64] = {};
        // Resolution + last read. 'resolvedExpr' memoizes the last expression we
        // resolved so the refresh loop only re-resolves when the text changes.
        std::string resolvedExpr;
        bool        resolved = false;
        uint32_t    address = 0;
        std::string error;
        WatchValue  value;
        bool        hasValue = false;
        // Change highlight.
        bool        hasLast = false;
        long long   lastNumeric = 0;
        float       highlight = 0.0f;     // seconds remaining (fades 1 -> 0)
        ImU32       highlightCol = 0;
    };

    void Refresh(IMemoryBackend& backend, IExpressionResolver& resolver);
    Row& RowFor(const WatchEntry& e);
    void DoImport(IPlatform& platform);
    void DoExport(IPlatform& platform);

    WatchList mList;
    std::unordered_map<uint64_t, Row> mRows;   // by entry id
    float     mRefreshAccum = 0.0f;
    float     mRefreshHz = 10.0f;
    int       mFocusNameRow = -1;              // "Edit" jumped focus here
    std::string mNotice;                        // one-line status (import/export)
    float     mNoticeTime = 0.0f;
};

}  // namespace sfe
