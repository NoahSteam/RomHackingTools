#include "Debug/RawPcFolder.h"

#include "Debug/CodeFlow.h"
#include "Decompiler/Sh2FunctionFinder.h"   // decomp::kMaxFunctionSpan
#include "Sh2Address.h"                     // FunctionFamily

namespace sfe
{

const double RawPcFolder::kLiveExpirySec = 1.0;

void RawPcFolder::BeginFrame(Inputs in)
{
    const bool moved = !mHaveInputs || in.namesGeneration != mIn.namesGeneration ||
                       in.boundsGeneration != mIn.boundsGeneration || in.sourceId != mIn.sourceId ||
                       in.connected != mIn.connected || in.scrubFrame != mIn.scrubFrame || in.live != mIn.live;
    if (moved) mCache.clear();
    mIn = std::move(in);
    mHaveInputs = true;
    mBudget = kWalksPerFrame;
}

bool RawPcFolder::Covers(const std::vector<uint8_t>& code, uint32_t rangeOffset)
{
    if (rangeOffset & 1u) return false;
    const uint32_t end = rangeOffset + kRange;
    if (code.size() < end) return false;
    // One walk to the end of the range, then every word of it must be in the reached set.
    const std::vector<uint8_t> reached = codeflow::ReachedWords(code, end);
    for (uint32_t w = rangeOffset / 2; w < end / 2; ++w)
        if (!reached[w]) return false;
    return true;
}

bool RawPcFolder::Resolve(int cpu, uint32_t range, uint32_t* entry)
{
    if (!mHaveInputs || !mIn.connected || !mIn.nearestEntry || !mIn.read) return false;
    const uint64_t key = (static_cast<uint64_t>(cpu ? 1u : 0u) << 32) | range;
    auto it = mCache.find(key);
    if (it != mCache.end())
    {
        const bool stale = mIn.live && mIn.nowSec >= 0.0 && mIn.nowSec - it->second.at >= kLiveExpirySec;
        if (!stale)
        {
            if (it->second.found && entry) *entry = it->second.entry;
            return it->second.found;
        }
    }
    if (mBudget <= 0)
    {
        // Out of proofs for this frame. An answer that only AGED out is still served until a later
        // frame re-judges it: dropping it here would unfold the row for a frame and fold it back.
        if (it == mCache.end()) return false;   // never proven: on a later frame
        if (it->second.found && entry) *entry = it->second.entry;
        return it->second.found;
    }
    --mBudget;
    ++mWalks;

    Answer a{ false, 0u, mIn.nowSec };
    uint32_t e = 0;
    if (mIn.nearestEntry(range, &e))
    {
        // Distances between families: the entry is canonical (a named function's family, or a start the
        // user set), and the range may be any spelling of the same code.
        const uint32_t distance = FunctionFamily(range) - FunctionFamily(e);
        if (distance <= decomp::kMaxFunctionSpan)
        {
            std::vector<uint8_t> code;
            if (mIn.read(range - distance, distance + kRange, &code) && Covers(code, distance))
                a = Answer{ true, e, mIn.nowSec };
        }
    }
    mCache[key] = a;
    if (a.found && entry) *entry = a.entry;
    return a.found;
}

}  // namespace sfe
