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
    auto hex8 = [](uint32_t a) { char b[16]; std::snprintf(b, sizeof b, "%08X", a); return std::string(b); };

    uint32_t reserved = 0;
    if (ParseReservedFunctionName(name, reserved))
    {
        std::string clash;
        for (const auto& kv : names)
            if (EqualsIgnoringCase(kv.second, name) && FunctionFamily(kv.first) != FunctionFamily(reserved))
                clash += ", " + hex8(kv.first);
        if (!clash.empty())
        {
            err = ReservedNameOwner(name, reserved) + " and also a user name at " + clash.substr(2) +
                  "; use the address instead";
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
            list += (count ? ", " : "") + hex8(kv.first);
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
    const size_t digits = name.size() > 4 ? name.size() - 4 : 0;
    uint32_t v = 0;
    if ((digits == 6 || digits == 8) && EqualsIgnoringCase(name.substr(0, 4), "sub_") && ParseHexDigits(name, 4, v))
    {
        if (digits == 8) { addr = v; return true; }
        if (v < 0x100000u)                    { addr = 0x06000000u | v; return true; }
        if (v >= 0x200000u && v < 0x300000u)  { addr = v; return true; }
        err = "'" + name + "' does not say which memory it is in (the old sub_ name keeps only 24 bits of the "
              "address); use func_0x and all eight digits";
        return false;
    }
    err = "unknown symbol '" + name + "' (not a function name or func_0xXXXXXXXX)";
    return false;
}

}  // namespace sfe
