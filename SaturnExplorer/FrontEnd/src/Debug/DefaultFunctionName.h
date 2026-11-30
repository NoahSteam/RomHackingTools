// The one spelling of an unnamed function's name, shared by every panel: func_0x0600e882, or
// bios_0x00000600 in the BIOS ROM. It is the decompiler's spelling, so a function reads the same in the
// Call Stack, the Profiler, an export and decompiled C. This is the only front-end code that formats
// one (FunctionSymbolTests greps for others); the engine's own formatters (BiosFunctionName in
// Sh2Decompiler.cpp, Ghidra's nameFunction) are separate and unchanged.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

#include "AddressNameLine.h"   // CleanEntryText: the name as the store holds it
#include "Sh2Address.h"   // CanonicalAddress, FunctionFamily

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

// ASCII helpers for the names' spellings, which are case-insensitive where they are reserved.
inline char AsciiLower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }
inline bool EqualsIgnoringCase(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (AsciiLower(a[i]) != AsciiLower(b[i])) return false;
    return true;
}
// text[from..] as hex digits (either case), all of them. False on any other character or none at all.
inline bool ParseHexDigits(const std::string& text, size_t from, uint32_t& value)
{
    if (from >= text.size()) return false;
    uint32_t v = 0;
    for (size_t i = from; i < text.size(); ++i)
    {
        const char c = AsciiLower(text[i]);
        const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
        if (d < 0) return false;
        v = (v << 4) | static_cast<uint32_t>(d);
    }
    value = v;
    return true;
}

// True, with 'address', when 'text' is a reserved default spelling: "func_0x" or "bios_0x" and exactly
// eight hex digits, in any case. Such text always means that address, whatever names are stored.
inline bool ParseReservedFunctionName(const std::string& text, uint32_t& address)
{
    if (text.size() != 15) return false;
    const std::string prefix = text.substr(0, 7);
    if (!EqualsIgnoringCase(prefix, "func_0x") && !EqualsIgnoringCase(prefix, "bios_0x")) return false;
    return ParseHexDigits(text, 7, address);
}

// "'func_0x0600e882' is the default name of the function at 0600E882": the start of every message
// about a reserved spelling used as a user name.
inline std::string ReservedNameOwner(const std::string& name, uint32_t means)
{
    char b[16];
    std::snprintf(b, sizeof b, "%08X", means);
    return "'" + name + "' is the default name of the function at " + b;
}

// Why 'name' may not be given to the function at 'address', or "" when it may: a reserved default
// spelling that means a DIFFERENT function. The Rename Function dialog shows it; ResolveFunctionSymbol
// refuses the same collision, which is the guarantee, since an imported or older names file never
// passes through the dialog.
//
// The text is judged as FunctionNames::Rename will store it (CleanEntryText: white space at either end
// goes), so " func_0x06002000 " is refused like the name it would be saved as.
inline std::string ReservedNameConflict(const std::string& text, uint32_t address)
{
    const std::string name = CleanEntryText(text);
    uint32_t means = 0;
    if (!ParseReservedFunctionName(name, means) || FunctionFamily(means) == FunctionFamily(address)) return "";
    return ReservedNameOwner(name, means) + "; choose another name";
}

}  // namespace sfe
