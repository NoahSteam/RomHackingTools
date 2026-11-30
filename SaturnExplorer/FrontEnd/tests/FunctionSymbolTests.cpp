// ResolveFunctionSymbol: the lookup App hands to the assembler for branch targets and absolute
// PC-relative operands. Known name, the reserved func_0x/bios_0x spellings, the old sub_ spelling, a
// duplicate, an unknown name. Also DefaultFunctionName, the one spelling every panel prints, and the
// rule that no other front-end code formats one.
#include "Debug/FunctionSymbol.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>

#include "FileWrite.h"   // ListDirectory, ExistsAsNonRegularFile

using namespace sfe;

namespace
{
int gFail = 0;
void Check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); ++gFail; }
}
bool Has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

void TestDefaultFunctionName()
{
    Check(DefaultFunctionName(0x0600E882u) == "func_0x0600e882", "high work RAM: lowercase, eight digits, 0x");
    Check(DefaultFunctionName(0x00200010u) == "func_0x00200010", "low work RAM");
    Check(DefaultFunctionName(0x2600E882u) == "func_0x0600e882", "the cache-through mirror is the cached name");
    Check(DefaultFunctionName(0x07F0E882u) == "func_0x0600e882", "a high work RAM repeat folds");
    Check(DefaultFunctionName(0x27F0E882u) == "func_0x0600e882", "a repeat through the cache-through mirror folds");
    Check(DefaultFunctionName(0xC000E882u) == "func_0xc000e882", "an address CanonicalAddress refuses is formatted as given");
    Check(DefaultFunctionName(0x6000E882u) == "func_0x6000e882", "the cache address array is formatted as given");
    Check(DefaultFunctionName(0x0600E883u) == "func_0x0600e883", "an odd address is formatted, not rounded");
    Check(DefaultFunctionName(0x00000600u) == "bios_0x00000600", "BIOS");
    Check(DefaultFunctionName(0x20000600u) == "bios_0x00000600", "BIOS through the cache-through mirror");
    Check(DefaultFunctionName(0x0007FFFEu) == "bios_0x0007fffe", "the last BIOS address");
    Check(DefaultFunctionName(0x00080000u) == "func_0x00080000", "the first address past the BIOS");
    Check(DefaultFunctionName(0x40000600u) == "func_0x40000600", "a purge-space address is not BIOS");

    uint32_t a = 0;
    Check(ParseReservedFunctionName("func_0x0600e882", a) && a == 0x0600E882u, "reserved: lower case");
    Check(ParseReservedFunctionName("FUNC_0X0600E882", a) && a == 0x0600E882u, "reserved: upper case");
    Check(ParseReservedFunctionName("Bios_0x0000060A", a) && a == 0x0000060Au, "reserved: mixed case bios_");
    Check(!ParseReservedFunctionName("func_0x600e882", a), "reserved: seven digits are not reserved");
    Check(!ParseReservedFunctionName("func_0x0600e8823", a), "reserved: nine digits are not reserved");
    Check(!ParseReservedFunctionName("func_0x0600e88g", a), "reserved: a non-hex digit is not reserved");
    Check(!ParseReservedFunctionName("func_0600e8820", a), "reserved: the 0x is required");
}

void TestReservedSpellings()
{
    std::map<uint32_t, std::string> names;
    names[0x06004000u] = "Main";
    uint32_t a = 0;
    std::string err;
    Check(ResolveFunctionSymbol(names, "func_0x0600e882", a, err) && a == 0x0600E882u, "func_0x resolves");
    Check(ResolveFunctionSymbol(names, "FUNC_0X0600E882", a, err) && a == 0x0600E882u, "func_0x upper case");
    Check(ResolveFunctionSymbol(names, "Func_0x0600E882", a, err) && a == 0x0600E882u, "func_0x mixed case");
    Check(ResolveFunctionSymbol(names, "bios_0x00000600", a, err) && a == 0x00000600u, "bios_0x resolves");
    Check(ResolveFunctionSymbol(names, "BIOS_0X00000600", a, err) && a == 0x00000600u, "bios_0x upper case");
    Check(ResolveFunctionSymbol(names, "func_0x2600e882", a, err) && a == 0x2600E882u, "a reserved spelling is the address as written");

    // A user name with reserved text, stored for a different function: refused with both addresses.
    names[0x06001000u] = "func_0x0600e882";
    err.clear();
    Check(!ResolveFunctionSymbol(names, "func_0x0600e882", a, err), "a reserved spelling stored for another function is refused");
    Check(Has(err, "0600E882") && Has(err, "06001000"), "and both addresses are listed");
    err.clear();
    Check(!ResolveFunctionSymbol(names, "FUNC_0x0600E882", a, err) && Has(err, "06001000"), "also when the text differs only by case");
    names.erase(0x06001000u);
    names[0x06001000u] = "Func_0x0600E882";
    err.clear();
    Check(!ResolveFunctionSymbol(names, "func_0x0600e882", a, err), "and when the stored name differs only by case");
    names.erase(0x06001000u);

    // Stored for the same function, through a mirror: simply that address.
    names[0x2600E882u] = "func_0x0600e882";
    Check(ResolveFunctionSymbol(names, "func_0x0600e882", a, err) && a == 0x0600E882u, "the same function through its mirror resolves");
    names[0x2600E882u] = "FUNC_0x0600E882";
    Check(ResolveFunctionSymbol(names, "func_0x0600e882", a, err) && a == 0x0600E882u, "and in another case");

    // The Rename Function dialog's check.
    Check(!ReservedNameConflict("func_0x0600e882", 0x06001000u).empty(), "rename: another function's default spelling is refused");
    Check(Has(ReservedNameConflict("FUNC_0X0600E882", 0x06001000u), "0600E882"), "rename: any case, and the message names the address");
    Check(ReservedNameConflict("func_0x0600e882", 0x0600E882u).empty(), "rename: the function's own default spelling is allowed");
    Check(ReservedNameConflict("func_0x0600e882", 0x2600E882u).empty(), "rename: through a mirror it is the same function");
    Check(ReservedNameConflict("UpdatePlayer", 0x06001000u).empty(), "rename: an ordinary name is allowed");
    Check(ReservedNameConflict("func_0x600e882", 0x06001000u).empty(), "rename: only the exact reserved form is reserved");
    // Rename stores the text without the white space at its ends, so the check judges it that way.
    Check(!ReservedNameConflict(" func_0x0600e882 ", 0x06001000u).empty(), "rename: padded with spaces, it is still another function's default");
    Check(!ReservedNameConflict("\tFunc_0X0600E882\r\n", 0x06001000u).empty(), "rename: padded, mixed case");
    Check(Has(ReservedNameConflict("  BIOS_0x00000600", 0x06001000u), "'BIOS_0x00000600'"), "rename: the message quotes the name as it would be stored");
    Check(ReservedNameConflict(" func_0x0600e882 ", 0x2600E882u).empty(), "rename: padded, the function's own default is allowed");
    {
        // The whole path: what the dialog lets through is what Rename stores, and it must still resolve.
        std::map<uint32_t, std::string> stored;
        const std::string typed = " func_0x06002000 ";
        if (ReservedNameConflict(typed, 0x06001000u).empty()) stored[0x06001000u] = CleanEntryText(typed);
        uint32_t a = 0;
        std::string e;
        Check(stored.empty() && ResolveFunctionSymbol(stored, "func_0x06002000", a, e) && a == 0x06002000u,
              "rename: a padded reserved spelling cannot be stored, so the default still resolves");
    }

    err.clear();
    Check(!ResolveFunctionSymbol(names, "nope", a, err) && Has(err, "func_0x"), "the unknown-symbol error names the new spelling");
}

// No front-end code but DefaultFunctionName.h formats a default name (FunctionNamingPlan item 2). The
// engine's BiosFunctionName in Sh2Decompiler.cpp is the one exemption.
void ListSources(const std::string& dir, std::vector<std::string>& out)
{
    std::vector<std::string> names;
    ListDirectory(dir, names);
    for (const std::string& n : names)
    {
        const std::string p = dir + "/" + n;
        if (ExistsAsNonRegularFile(p)) ListSources(p, out);
        else out.push_back(p);
    }
}

void TestNoOtherFormatter()
{
    std::vector<std::string> files;
    ListSources(SE_FRONTEND_SRC, files);
    Check(files.size() > 50, "the front-end sources were found");
    for (const std::string& f : files)
    {
        const bool source = f.size() > 2 && (f.compare(f.size() - 4, 4, ".cpp") == 0 || f.compare(f.size() - 2, 2, ".h") == 0);
        if (!source || Has(f, "DefaultFunctionName.h")) continue;
        std::ifstream in(f, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string text = ss.str();
        const bool engine = Has(f, "Decompiler/Sh2Decompiler.cpp");
        for (const char* pattern : { "\"sub_%", "\"func_0x%", "\"bios_0x%" })
        {
            size_t count = 0;
            for (size_t at = text.find(pattern); at != std::string::npos; at = text.find(pattern, at + 1)) ++count;
            const size_t allowed = engine && std::string(pattern) == "\"bios_0x%" ? 1 : 0;   // BiosFunctionName
            if (count > allowed) std::printf("FAIL detail: %s formats %s\n", f.c_str(), pattern);
            Check(count <= allowed, "no front-end code but DefaultFunctionName.h formats a default name");
        }
    }
}
}  // namespace

int main()
{
    std::map<uint32_t, std::string> names;
    names[0x06004000u] = "Main";
    names[0x06005000u] = "Twin";
    names[0x06006000u] = "Twin";
    uint32_t a = 0;
    std::string err;

    Check(ResolveFunctionSymbol(names, "Main", a, err) && a == 0x06004000u, "known name resolves");

    err.clear();
    Check(!ResolveFunctionSymbol(names, "Twin", a, err), "a duplicate name is refused");
    Check(err.find("06005000") != std::string::npos && err.find("06006000") != std::string::npos,
          "and the error lists both addresses");

    err.clear();
    Check(!ResolveFunctionSymbol(names, "Nope", a, err) && err.find("Nope") != std::string::npos,
          "an unknown name is refused and named in the message");
    Check(!ResolveFunctionSymbol(names, "main", a, err), "names are case-sensitive");

    // The old default spelling: low 24 bits only. Still resolves, after user names.
    Check(ResolveFunctionSymbol(names, "sub_00ABCD", a, err) && a == 0x0600ABCDu, "sub_ in high work RAM");
    Check(ResolveFunctionSymbol(names, "SUB_00abcd", a, err) && a == 0x0600ABCDu, "sub_ is case-insensitive");
    Check(ResolveFunctionSymbol(names, "sub_200010", a, err) && a == 0x00200010u, "sub_ in low work RAM");
    Check(ResolveFunctionSymbol(names, "sub_0600ABCD", a, err) && a == 0x0600ABCDu, "eight digits are the full address");
    err.clear();
    Check(!ResolveFunctionSymbol(names, "sub_400000", a, err) && !err.empty(), "an ambiguous 24-bit value is refused");
    Check(!ResolveFunctionSymbol(names, "sub_12", a, err), "wrong digit count is unknown");
    Check(!ResolveFunctionSymbol(names, "sub_00ABCG", a, err), "non-hex digits are unknown");

    // A user name wins over the default spelling.
    names[0x06000100u] = "sub_00ABCD";
    Check(ResolveFunctionSymbol(names, "sub_00ABCD", a, err) && a == 0x06000100u, "a stored name wins over sub_");

    TestDefaultFunctionName();
    TestReservedSpellings();
    TestNoOtherFormatter();

    if (gFail == 0) std::printf("FunctionSymbolTests: all passed\n");
    return gFail == 0 ? 0 : 1;
}
