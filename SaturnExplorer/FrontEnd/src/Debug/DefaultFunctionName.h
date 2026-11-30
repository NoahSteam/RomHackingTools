// The one spelling of an unnamed function's name, shared by every panel: func_0x0600e882, or
// bios_0x00000600 in the BIOS ROM. It is the decompiler's spelling, so a function reads the same in the
// Call Stack, the Profiler, an export and decompiled C. This is the only front-end code that formats
// one (FunctionNamingTests greps for others); the engine's own formatters (BiosFunctionName in
// Sh2Decompiler.cpp, Ghidra's nameFunction) are separate and unchanged.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

#include "Sh2Address.h"

namespace sfe
{

// The BIOS ROM's range on the bus. Naming uses the address alone, not the engine's InBios (which also
// needs a captured BIOS region): a panel has no snapshot to ask, and the address says where the code is.
const uint32_t kBiosRomEnd = 0x00080000u;

// The name of a function with no user name. The address is folded to the identity the engine registers
// functions under (CanonicalAddress), so every mirror of one function gives one name. An address that is
// not a bus access (CanonicalAddress refuses it) is formatted as given.
inline std::string DefaultFunctionName(uint32_t address)
{
    uint32_t canonical = 0;
    const bool bus = CanonicalAddress(address, canonical);
    char b[24];
    if (bus && canonical < kBiosRomEnd) std::snprintf(b, sizeof b, "bios_0x%08x", canonical);
    else                                std::snprintf(b, sizeof b, "func_0x%08x", bus ? canonical : address);
    return b;
}

// The address of a function's alias family: every spelling of one function (cached, cache-through, the
// high work RAM repeats) has the same one. An address CanonicalAddress refuses is its own family.
inline uint32_t FunctionFamily(uint32_t address)
{
    uint32_t canonical = 0;
    return CanonicalAddress(address, canonical) ? canonical : address;
}

// True, with 'address', when 'text' is a reserved default spelling: "func_0x" or "bios_0x" and exactly
// eight hex digits, in any case. Such text always means that address, whatever names are stored.
inline bool ParseReservedFunctionName(const std::string& text, uint32_t& address)
{
    if (text.size() != 15) return false;
    auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
    std::string prefix;
    for (size_t i = 0; i < 7; ++i) prefix += lower(text[i]);
    if (prefix != "func_0x" && prefix != "bios_0x") return false;
    uint32_t v = 0;
    for (size_t i = 7; i < text.size(); ++i)
    {
        const char c = lower(text[i]);
        const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
        if (d < 0) return false;
        v = (v << 4) | static_cast<uint32_t>(d);
    }
    address = v;
    return true;
}

}  // namespace sfe
