// Name -> address lookup the SH-2 assembler uses for branch targets and absolute PC-relative
// operands. A free function over the plain name map so it is testable without App or ImGui; App
// binds it to FunctionNames::Visible() (one name per function, the one that shows).
#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>

#include "Debug/DefaultFunctionName.h"

namespace sfe
{

namespace detail
{
inline std::string SymbolHex8(uint32_t a) { char b[16]; std::snprintf(b, sizeof b, "%08X", a); return b; }
inline bool SameTextIgnoringCase(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
    {
        const char x = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
        const char y = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
        if (x != y) return false;
    }
    return true;
}
}  // namespace detail

// Why 'name' may not be given to the function at 'address', or "" when it may: a reserved default
// spelling (func_0x/bios_0x and eight hex digits, any case) that means a DIFFERENT function. The Rename
// Function dialog shows it; ResolveFunctionSymbol refuses the same collision, which is the guarantee,
// since an imported or older names file never passes through the dialog.
inline std::string ReservedNameConflict(const std::string& name, uint32_t address)
{
    uint32_t means = 0;
    if (!ParseReservedFunctionName(name, means) || FunctionFamily(means) == FunctionFamily(address)) return "";
    return "'" + name + "' is the default name of the function at " + detail::SymbolHex8(means) +
           "; choose another name";
}

// Resolve 'name' to an address. First match decides:
//   1. A reserved default spelling, func_0x/bios_0x and eight hex digits in any case
//      (DefaultFunctionName), always means that address. A user name with that text (any case) stored
//      for a DIFFERENT function is a collision: refused, with both addresses listed. Stored for the
//      same function, through any mirror, it is simply that address.
//   2. User names, exact and case-sensitive. A name that maps to more than one address is refused
//      with the addresses listed: the assembler must never guess which function the user meant.
//   3. The old default spellings, still in users' notes and copied listings. "sub_XXXXXX" carries
//      only the low 24 bits of the address, so it names high work RAM (06000000..060FFFFF, printed
//      000000..0FFFFF) or low work RAM (00200000..002FFFFF, printed 200000..2FFFFF); any other value
//      is ambiguous between mirrors and is refused. Eight digits ("sub_0600ABCD") are the full
//      address. A stored user name of that text wins (step 2 comes first).
inline bool ResolveFunctionSymbol(const std::map<uint32_t, std::string>& names, const std::string& name,
                                  uint32_t& addr, std::string& err)
{
    using detail::SymbolHex8;

    uint32_t reserved = 0;
    if (ParseReservedFunctionName(name, reserved))
    {
        std::string clash;
        for (const auto& kv : names)
            if (detail::SameTextIgnoringCase(kv.second, name) && FunctionFamily(kv.first) != FunctionFamily(reserved))
                clash += ", " + SymbolHex8(kv.first);
        if (!clash.empty())
        {
            err = "'" + name + "' is the default name of the function at " + SymbolHex8(reserved) +
                  " and also a user name at " + clash.substr(2) + "; use the address instead";
            return false;
        }
        addr = reserved;
        return true;
    }

    uint32_t first = 0;
    size_t   count = 0;
    std::string list;
    for (const auto& kv : names)
        if (kv.second == name)
        {
            if (count == 0) first = kv.first;
            list += (count ? ", " : "") + SymbolHex8(kv.first);
            ++count;
        }
    if (count == 1) { addr = first; return true; }
    if (count > 1)
    {
        err = "'" + name + "' names " + std::to_string(count) + " functions (" + list +
              "); use the address instead";
        return false;
    }

    // The old default spelling, case-insensitive like the rest of the assembler's tokens.
    if (name.size() > 4 && (name[0] == 's' || name[0] == 'S') && (name[1] == 'u' || name[1] == 'U') &&
        (name[2] == 'b' || name[2] == 'B') && name[3] == '_')
    {
        const size_t digits = name.size() - 4;
        uint32_t v = 0;
        bool hex = digits == 6 || digits == 8;
        for (size_t i = 4; hex && i < name.size(); ++i)
        {
            const char c = name[i];
            const int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10
                        : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (d < 0) hex = false; else v = (v << 4) | (uint32_t)d;
        }
        if (hex)
        {
            if (digits == 8) { addr = v; return true; }
            if (v < 0x100000u)                    { addr = 0x06000000u | v; return true; }
            if (v >= 0x200000u && v < 0x300000u)  { addr = v; return true; }
            err = "'" + name + "' does not say which memory it is in (the old sub_ name keeps only 24 bits of the "
                  "address); use func_0x and all eight digits";
            return false;
        }
    }
    err = "unknown symbol '" + name + "' (not a function name or func_0xXXXXXXXX)";
    return false;
}

}  // namespace sfe
