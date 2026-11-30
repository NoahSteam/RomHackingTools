#pragma once
// Folds the Profiler's raw-PC ranges into the function they belong to.
//
// The emulator names a function only from a call it saw. Code that was already running when
// profiling began (a main loop, the slave's wait loop) has no recorded call, so its time arrives
// as 16-byte ranges of its PC (SE_PERF_FN_RAW_PC). A range is credited to a function only when
// it is PROVEN to be that function's: the nearest declared entry at or below it (a name, or a
// user's function start) must reach EVERY halfword of the range by control flow. Names carry no
// sizes, so anything weaker would hand an unnamed neighbour's cycles to the named function --
// e.g. the range holding one function's rts, its delay slot, and the next function's first
// instructions. A range with a function end, a literal pool or an unreached word stays "at ...".
//
// The Profiler draws every frame and the proof reads memory, so answers are cached per
// (CPU, range), and at most kWalksPerFrame uncached ranges are proven per frame: the rest stay
// unfolded until a later frame gets to them, so a cold cache cannot hitch the UI.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

namespace sfe
{

class RawPcFolder
{
public:
    static const int kWalksPerFrame = 8;
    static const uint32_t kRange = 16;   // SE_PERF_FN_PC_BUCKET

    struct Inputs
    {
        // Anything that changes which entries exist or what the code bytes are. The cache is
        // dropped when any of them moves.
        uint64_t namesGeneration = 0;
        uint64_t boundsGeneration = 0;
        uint64_t sourceId = 0;      // the memory the panels show (follows a scrubbed frame)
        bool     connected = false; // nothing is proven, or cached, without memory to read
        uint64_t scrubFrame = 0;    // the recorded frame on screen; 0 when not scrubbed
        // Following the live game (not scrubbed): it can load other code over the same address,
        // so an answer is re-judged once it is kLiveExpirySec old. nowSec < 0 is "no clock".
        bool     live = false;
        double   nowSec = -1.0;
        // The nearest declared entry at or below 'address' within decomp::kMaxFunctionSpan.
        std::function<bool(uint32_t address, uint32_t* entry)> nearestEntry;
        // 'size' bytes at 'address'; false when they are not all held.
        std::function<bool(uint32_t address, uint32_t size, std::vector<uint8_t>* out)> read;
    };

    // Called once per drawn frame, before Resolve: takes this frame's inputs, drops the cache if
    // they moved, and resets the walk budget.
    void BeginFrame(Inputs in);
    // The function 'range' (a raw-PC range start) belongs to on 'cpu', as its entry; false when
    // not proven (or not proven yet: out of budget this frame).
    bool Resolve(int cpu, uint32_t range, uint32_t* entry);
    // Forget every answer (the profiler's data was cleared).
    void Clear() { mCache.clear(); }

    // Whether control entering at offset 0 of 'code' reaches every halfword of the kRange bytes
    // at 'rangeOffset'. 'code' runs from the entry to the end of the range.
    static bool Covers(const std::vector<uint8_t>& code, uint32_t rangeOffset);

    size_t Walks() const { return mWalks; }           // proofs run so far (tests)
    size_t CachedRanges() const { return mCache.size(); }

    static const double kLiveExpirySec;

private:
    struct Answer { bool found; uint32_t entry; double at; };
    Inputs mIn;
    bool   mHaveInputs = false;
    int    mBudget = 0;
    size_t mWalks = 0;
    std::unordered_map<uint64_t, Answer> mCache;
};

}  // namespace sfe
