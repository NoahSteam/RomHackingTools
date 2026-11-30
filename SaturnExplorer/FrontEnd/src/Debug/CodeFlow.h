#pragma once
// Which SH-2 instructions control can reach from a function's entry, read from the code bytes
// alone. Shared by the Call Stack (is the PC really inside the nearest named function?) and the
// Profiler (is a 16-byte range of raw PCs really inside it?). Names carry no sizes, so the nearest
// entry below an address may be an EARLIER function's; both ask this before crediting it.
//
// Inline, so a caller and its tests need only this header.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sfe
{
namespace codeflow
{

// Which halfwords of 'span' bytes are reached when control enters at offset 0 of 'code' (big-endian
// SH-2 words) and never leaves [0, span). Follows fall-through and the branches whose target is in the
// opcode; a return, or a jump through a register (jmp, braf: a tail call or a switch), ends that path
// after its delay slot. A delay slot counts as reached (it runs), but control does not continue from it
// on its own. So code after a function's last return or tail branch is NOT reached, while code after an
// early return that a conditional branch skips is. A word past the end of 'code' can be reached (it is
// marked) but is not decoded, so nothing is followed from it. Index i of the result is offset 2*i.
inline std::vector<uint8_t> ReachedWords(const std::vector<uint8_t>& code, uint32_t span)
{
    const uint32_t words = span / 2;
    std::vector<uint8_t> seen(words, 0);
    if (!words) return seen;
    std::vector<uint32_t> work(1, 0u);
    // 1 = reached only as a delay slot (it runs, but nothing is followed from it); 2 = followed. A branch
    // that lands on a word first seen as a delay slot still follows it from there.
    auto inSpan = [&](int64_t offset) { return offset >= 0 && offset < static_cast<int64_t>(words) * 2 && !(offset & 1); };
    auto mark = [&](int64_t offset) { if (inSpan(offset) && !seen[offset / 2]) seen[offset / 2] = 1; };
    auto push = [&](int64_t offset) {
        if (!inSpan(offset) || seen[offset / 2] == 2) return;   // leaves the span, or already followed
        seen[offset / 2] = 2;
        work.push_back(static_cast<uint32_t>(offset));
    };
    seen[0] = 2;
    while (!work.empty())
    {
        const uint32_t at = work.back();
        work.pop_back();
        if (static_cast<size_t>(at) + 2 > code.size()) continue;   // reached, but its bytes are not here
        const unsigned op = (static_cast<unsigned>(code[at]) << 8) | code[at + 1];
        const int64_t here = at;
        if (op == 0x000Bu || op == 0x002Bu || (op & 0xF0FFu) == 0x402Bu || (op & 0xF0FFu) == 0x0023u)
            mark(here + 2);   // rts, rte, jmp @Rn, braf Rn: only the delay slot still runs here
        else if ((op & 0xF000u) == 0xA000u)   // bra: delay slot, then the target
        {
            mark(here + 2);
            const int64_t disp = (op & 0x800u) ? static_cast<int64_t>(op & 0xFFFu) - 0x1000 : (op & 0xFFFu);
            push(here + 4 + disp * 2);
        }
        else if ((op & 0xF900u) == 0x8900u)   // bt (89), bf (8B), bt/s (8D), bf/s (8F)
        {
            const int64_t disp = (op & 0x80u) ? static_cast<int64_t>(op & 0xFFu) - 0x100 : (op & 0xFFu);
            push(here + 4 + disp * 2);
            push(here + 2);   // fall-through (for bt/s and bf/s this is the delay slot, which runs on)
        }
        else
            push(here + 2);   // everything else, calls included, comes back to the next instruction
    }
    return seen;
}

// Whether control entering at offset 0 of 'code' can arrive at offset 'target' without leaving
// [0, target]. 'code' need only hold the bytes before 'target'.
inline bool Reaches(const std::vector<uint8_t>& code, uint32_t target)
{
    if (target & 1u) return false;
    return ReachedWords(code, target + 2).back() != 0;
}

}  // namespace codeflow
}  // namespace sfe
