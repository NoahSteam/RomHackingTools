// Unit tests for FunctionNames::Import — the symbol/map-file parser behind "Load Symbols".
// Writes a temp file exercising the tolerated formats (0x prefix, tabs, extra whitespace,
// comments, junk) and asserts the merged names + count.
#include "Debug/CallStack.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "AddressNameLine.h"
#include "Debug/DefaultFunctionName.h"
#include "Debug/FunctionSymbol.h"
#include "FileWrite.h"
#include "WorkFiles.h"
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace sfe;

namespace
{
int gFail = 0;
void Check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); ++gFail; }
}

const char* kTmp = "functest_symbols.tmp";

void Write(const char* body)
{
    std::ofstream f(kTmp, std::ios::binary);
    f << body;
}
std::string Slurp(const char* path)
{
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool Has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

// The save after a load (A9-18, A9-19, A9-20, A9-21, A9-25): each check fails with the matching fix reverted.
void SaveAfterLoadPins()
{
#ifndef _WIN32
    char dir[] = "functest_dir_XXXXXX";
    if (!mkdtemp(dir)) { Check(false, "temp folder"); return; }
    char old[4096];
    if (!getcwd(old, sizeof old) || chdir(dir) != 0) { Check(false, "chdir"); return; }
    const char* kFile = "saturn_functions.txt";

    // A9-18: a word of the letters a-f is a word; an old unpadded address with a digit still loads; eight letters are an address.
    {
        uint32_t a = 0;
        std::string n;
        Check(ParseAddressNameLine("Dead function in the old build", a, n) == AddressNameLine::Malformed, "A9-18: 'Dead function' is not an address");
        Check(ParseAddressNameLine("add it later", a, n) == AddressNameLine::Malformed, "A9-18: 'add it later' is not an address");
        Check(ParseAddressNameLine("a note", a, n) == AddressNameLine::Malformed, "A9-18: 'a note' is not an address");
        Check(ParseAddressNameLine("6004000 main", a, n) == AddressNameLine::Entry && a == 0x6004000u, "A9-18: an old unpadded address loads");
        Check(ParseAddressNameLine("0xdead main", a, n) == AddressNameLine::Entry && a == 0xDEADu, "A9-18: 0x makes letters an address");
        Check(ParseAddressNameLine("FFFFFFFF main", a, n) == AddressNameLine::Entry && a == 0xFFFFFFFFu, "A9-18: eight letters are an address");
    }
    // A9-18 + the save writes eight digits.
    {
        std::remove(kFile);
        FunctionNames fn;
        fn.Load();
        fn.Rename(0x00000ABCu, "low");
        Check(fn.Save(), "save to a new file");
        Check(Has(Slurp(kFile), "00000abc low\n"), "A9-18: the save writes eight digits");
        FunctionNames again;
        again.Load();
        Check(again.NameOf(0x00000ABCu) == "low", "A9-18: what is saved loads");
    }
    // A9-21 + A9-20 + A9-25: comments, skipped lines and another instance's names survive; an idle instance writes nothing.
    {
        std::ofstream(kFile, std::ios::binary) << "; names for the 1.01 release\r06004000 main_loop\r0000000106004100 from_a_64bit_tool\n";
        FunctionNames a, b;
        a.Load();
        b.Load();
        Check(a.All().size() == 1 && a.SkippedLines() == 1, "A9-25: a lone CR ends a line");
        a.Rename(0x06004200u, "read_pad");
        Check(a.Save(), "A saves");
        const std::string afterA = Slurp(kFile);
        struct stat s1, s2;
        ::stat(kFile, &s1);
        Check(b.Save(), "idle B saves");
        ::stat(kFile, &s2);
        Check(s1.st_ino == s2.st_ino && s1.st_mtime == s2.st_mtime, "A9-20: an idle instance does not even replace the file");
        Check(Slurp(kFile) == afterA, "A9-20: an instance that changed nothing writes nothing");
        b.Rename(0x06004300u, "wait_vblank");
        Check(b.Save(), "B saves its own rename");
        const std::string text = Slurp(kFile);
        Check(Has(text, "read_pad") && Has(text, "wait_vblank"), "A9-20: both instances' renames are in the file");
        Check(Has(text, "1.01 release") && Has(text, "from_a_64bit_tool"), "A9-21: the comment and the skipped line are kept");
        a.Rename(0x06004000u, "");
        Check(a.Save(), "A deletes");
        Check(!Has(Slurp(kFile), "main_loop") && Has(Slurp(kFile), "wait_vblank"), "A9-20: a delete removes only that name");
    }
    // A9-19: a file the loader refused is never replaced.
    {
        std::string big;
        for (int i = 0; big.size() < 8u * 1024u * 1024u + 100; ++i) big += "06000000 " + std::string(200, 'x') + "\n";
        std::ofstream(kFile, std::ios::binary) << big;
        FunctionNames fn;
        std::string err, serr;
        Check(!fn.Load(&err), "A9-19: an 8 MiB file is refused");
        Check(fn.Save(&serr), "A9-19: a refused store with no changes writes nothing and says nothing");
        fn.Rename(0x06004000u, "x");
        Check(!fn.Save(&serr) && Has(serr, kFile) && Has(serr, "refused"), "A9-19: a save over a refused file is refused, naming the file");
        Check(Slurp(kFile) == big, "A9-19: the refused file is untouched");
    }
    // A9-19: Load Symbols does not make a names file the next start refuses.
    {
        std::string own, map;
        char b[64];
        for (unsigned i = 0; i < 24000; ++i) { std::snprintf(b, sizeof b, "%08x ", 0x06000000u + 2 * i); own += b; own += "renamed_" + std::to_string(i) + std::string(200, 'x') + "\n"; }
        for (unsigned i = 0; i < 24000; ++i) { std::snprintf(b, sizeof b, "%08x ", 0x00200000u + 2 * i); map += b; map += "symbol_" + std::to_string(i) + std::string(200, 'x') + "\n"; }
        // The map is in low work RAM: 0x06100000 would be a repeat of 0x06000000, the same functions the
        // user's own file names, and a name follows its function across such aliases.
        std::ofstream(kFile, std::ios::binary) << own;
        std::ofstream("game.map", std::ios::binary) << map;
        FunctionNames fn;
        std::string err;
        fn.Load(&err);
        Check(fn.Import("game.map", &err) == 0 && Has(err, "not merged"), "A9-19: a merge that would pass the ceiling is refused with a message");
        Check(fn.NameOf(0x00200000u) == "func_0x00200000" && fn.All().size() == 24000u, "A9-19: and nothing of it was merged");
    }
    // A9-28: the mode is kept; a read-only file is not replaced.
    {
        std::ofstream(kFile, std::ios::binary) << "06004000 main_loop\n";
        ::chmod(kFile, 0600);
        FunctionNames fn;
        fn.Load();
        fn.Rename(0x06004100u, "init");
        Check(fn.Save(), "save a 0600 file");
        struct stat st;
        Check(::stat(kFile, &st) == 0 && (st.st_mode & 0777) == 0600, "A9-28: the mode is kept");
        ::chmod(kFile, 0444);
        fn.Rename(0x06004200u, "more");
        std::string err;
        Check(!fn.Save(&err) && Has(err, "read-only"), "A9-28: a read-only file is not replaced, and the save says so");
        ::chmod(kFile, 0644);
    }
    if (chdir(old) == 0) { std::string rm = std::string("rm -rf ") + dir; std::system(rm.c_str()); }
#endif
}

// A name belongs to the function, not to one spelling of its address (FunctionNamingPlan item 3). Every
// case goes through saturn_functions.txt: what is saved must load back as the same family, on every
// platform (the pins above are POSIX-only).
// Rename keeps its indexes up to date itself. Two things follow from that and are pinned here: what it
// leaves behind is exactly what a fresh rebuild (a save and a load) would give, through renames, clears
// and alias edits in any order; and a long run of renames is linear. Rebuilding the indexes on every
// rename made the 2,000-entry writers of LoaderFuzzTests slow enough to trip the sanitizer job.
void RenameIndexPins()
{
    const char* kDir = "functest_index";
    MakeDirectory(kDir);
    SetWorkFolder(kDir);
    const std::string file = WorkFilePath("saturn_functions.txt");
    std::remove(file.c_str());

    FunctionNames fn;
    uint32_t x = 12345;
    auto next = [&] { x = x * 1664525u + 1013904223u; return x >> 8; };
    const uint32_t spellings[] = { 0x06000000u, 0x26000000u, 0x06100000u, 0x00200000u, 0x20200000u };
    for (int i = 0; i < 4000; ++i)
    {
        const uint32_t address = spellings[next() % 5] + 2 * (next() % 64);
        fn.Rename(address, next() % 4 == 0 ? std::string() : "n" + std::to_string(next() % 1000));
    }
    Check(fn.Save(), "index pins: save");
    FunctionNames fresh;
    fresh.Load();
    bool same = fn.All() == fresh.All() && fn.Visible() == fresh.Visible();
    for (uint32_t base : spellings)
        for (uint32_t o = 0; o < 128; o += 2)
        {
            uint32_t a = 0, b = 0;
            const bool fa = fn.FunctionContaining(base + o, a), fb = fresh.FunctionContaining(base + o, b);
            same = same && fn.NameOf(base + o) == fresh.NameOf(base + o) && fn.HasName(base + o) == fresh.HasName(base + o) &&
                   fa == fb && (!fa || a == b);
        }
    Check(same, "index pins: after 4,000 mixed renames and clears the lookups equal a fresh load's");
    Check(fn.All().size() == fn.Visible().size(), "index pins: edits leave one key per function");

    FunctionNames big;
    const auto t0 = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < 20000; ++i) big.Rename(0x06000000u + 2 * i, "f" + std::to_string(i));
    for (uint32_t i = 0; i < 20000; ++i) big.Rename(0x26000000u + 2 * i, "g" + std::to_string(i));   // through the mirror
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  40,000 renames: %.0f ms\n", ms);
    Check(big.All().size() == 20000u && big.NameOf(0x06000000u) == "g0", "index pins: the mirror renames replaced, not added");
    Check(ms < 5000.0, "index pins: 40,000 renames are linear (a rebuild per rename took minutes)");

    std::remove(file.c_str());
}

void AliasFamilyPins()
{
    const char* kDir = "functest_alias";
    MakeDirectory(kDir);
    SetWorkFolder(kDir);
    const std::string file = WorkFilePath("saturn_functions.txt");
    auto start = [&](const char* body) {
        std::remove(file.c_str());
        if (body) std::ofstream(file, std::ios::binary) << body;
    };
    auto reload = [&](FunctionNames& out) { out = FunctionNames(); return out.Load(); };

    // Stored at the cache-through address, shown at the cached one (and the reverse), after a save and reload.
    {
        start("2600e882 Mirror\n");
        FunctionNames fn;
        fn.Load();
        Check(fn.NameOf(0x0600E882u) == "Mirror" && fn.HasName(0x0600E882u), "alias: a cache-through key names the cached address");
        Check(fn.NameOf(0x2600E882u) == "Mirror", "alias: and its own spelling");
        uint32_t entry = 0;
        Check(fn.FunctionContaining(0x0600E8A0u, entry) && entry == 0x0600E882u, "alias: FunctionContaining finds it from the cached side");
        fn.Rename(0x06001000u, "other");   // an unrelated edit, so the save writes
        Check(fn.Save(), "alias: save");
        FunctionNames back;
        Check(reload(back) && back.NameOf(0x0600E882u) == "Mirror", "alias: after reload the cached address still shows it");
        Check(back.All().count(0x2600E882u) == 1, "alias: load leaves the key as the file has it");
    }
    // Rename from the opposite mirror: one key, the new name at both spellings.
    {
        start("0600e882 Old\n");
        FunctionNames fn;
        fn.Load();
        fn.Rename(0x2600E882u, "New");
        Check(fn.All().size() == 1 && fn.All().count(0x2600E882u) == 1, "alias rename: one key, where the rename was made");
        Check(fn.Save(), "alias rename: save");
        FunctionNames back;
        reload(back);
        Check(back.All().size() == 1 && back.NameOf(0x0600E882u) == "New" && back.NameOf(0x2600E882u) == "New",
              "alias rename: after reload one key, the new name at both spellings");
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        Check(!Has(ss.str(), "Old") && !Has(ss.str(), "0600e882"), "alias rename: the old alias line is gone from the file");
    }
    // Clear from the opposite mirror: no key, the default name at both spellings ({2600E882: "Old"}, clear at 0600E882).
    {
        start("2600e882 Old\n");
        FunctionNames fn;
        fn.Load();
        fn.Rename(0x0600E882u, "");
        Check(fn.All().empty() && !fn.HasName(0x2600E882u), "alias clear: no key left");
        Check(fn.Save(), "alias clear: save");
        FunctionNames back;
        reload(back);
        Check(back.All().empty(), "alias clear: after reload no key");
        Check(back.NameOf(0x0600E882u) == "func_0x0600e882" && back.NameOf(0x2600E882u) == "func_0x0600e882",
              "alias clear: the default name at both spellings");
    }
    // A file with different names at the cached and cache-through keys: the highest key wins everywhere
    // (the engine registers the same one: Sh2DecompilerTests, TestAliasNamesAgreeWithPanels). A rename then
    // leaves one key.
    {
        start("0600e882 Cached\n2600e882 Through\n");
        FunctionNames fn;
        fn.Load();
        Check(fn.All().size() == 2, "alias conflict: load rewrites nothing");
        Check(fn.NameOf(0x0600E882u) == "Through" && fn.NameOf(0x2600E882u) == "Through", "alias conflict: the highest key's name shows");
        Check(fn.Visible().size() == 1 && fn.Visible().count(0x2600E882u) == 1, "alias conflict: only that name is visible to a name lookup");
        uint32_t entry = 0;
        Check(fn.FunctionContaining(0x0600E884u, entry) && fn.NameOf(entry) == "Through", "alias conflict: FunctionContaining agrees");
        fn.Rename(0x0600E882u, "Edited");
        Check(fn.All().size() == 1 && fn.NameOf(0x2600E882u) == "Edited", "alias conflict: a rename leaves one key");
        Check(fn.Save(), "alias conflict: save");
        FunctionNames back;
        reload(back);
        Check(back.All().size() == 1 && back.NameOf(0x0600E882u) == "Edited", "alias conflict: after reload one key");
    }
    // A high work RAM repeat as the stored key, read and edited through 06......
    {
        start("07f0e882 Repeat\n");
        FunctionNames fn;
        fn.Load();
        Check(fn.NameOf(0x0600E882u) == "Repeat" && fn.NameOf(0x2600E882u) == "Repeat", "repeat: 07F0 key names 0600 and 2600");
        uint32_t entry = 0;
        Check(fn.FunctionContaining(0x0600E890u, entry) && entry == 0x0600E882u, "repeat: FunctionContaining gives the canonical entry");
        fn.Rename(0x0600E882u, "Edited");
        Check(fn.All().size() == 1 && fn.All().count(0x0600E882u) == 1, "repeat: the edit replaces the repeat key");
        Check(fn.Save(), "repeat: save");
        FunctionNames back;
        reload(back);
        Check(back.All().size() == 1 && back.NameOf(0x07F0E882u) == "Edited", "repeat: after reload, one key, seen through the repeat");
        back.Rename(0x27F0E882u, "");
        Check(back.Save(), "repeat: clear saved");
        FunctionNames cleared;
        reload(cleared);
        Check(cleared.All().empty(), "repeat: a clear through another repeat leaves no key");
    }
    // Import keeps keys as the file has them, too; the lookup rule resolves the conflict.
    {
        start(nullptr);
        FunctionNames fn;
        fn.Load();
        fn.Rename(0x0600E882u, "Mine");
        std::ofstream("functest_alias_import.tmp", std::ios::binary) << "2600e882 Theirs\n";
        Check(fn.Import("functest_alias_import.tmp") == 1, "import: one row");
        Check(fn.All().size() == 2 && fn.NameOf(0x0600E882u) == "Theirs", "import: both keys kept, the highest wins");
        std::remove("functest_alias_import.tmp");
    }
    // An address CanonicalAddress refuses is its own family of one.
    {
        start(nullptr);
        FunctionNames fn;
        fn.Load();
        fn.Rename(0xC000E882u, "onchip");
        Check(fn.NameOf(0xC000E882u) == "onchip" && !fn.HasName(0x0000E882u) && !fn.HasName(0x2000E882u),
              "a refused address names only itself");
    }
    // The Rename Function field starts blank for an unnamed function, so confirming it cannot store a default.
    {
        FunctionNames fn;
        Check(fn.UserName(0x0600E882u).empty(), "rename field: blank for an unnamed function");
        fn.Rename(0x2600E882u, "Named");
        Check(fn.UserName(0x0600E882u) == "Named", "rename field: the user's name through a mirror");
    }
    // A user name equal to another function's default spelling, arriving in an imported symbol file: the
    // assembler's lookup refuses it and lists both addresses (the Rename dialog never saw it).
    {
        FunctionNames fn;
        std::ofstream("functest_reserved.tmp", std::ios::binary) << "06001000 FUNC_0x0600E882\n";
        Check(fn.Import("functest_reserved.tmp") == 1, "reserved import: the line is a name like any other");
        uint32_t a = 0;
        std::string err;
        Check(!ResolveFunctionSymbol(fn.Visible(), "func_0x0600e882", a, err) && Has(err, "06001000") && Has(err, "0600E882"),
              "reserved import: the lookup refuses the collision with both addresses");
        std::remove("functest_reserved.tmp");
    }
    SetWorkFolder("");
    RemoveFlatDirectory(kDir);
}
}  // namespace

int main()
{
    // Mixed formats: bare hex, 0x-prefixed, tab separator, extra spaces, comments, junk, blank.
    Write("06001234 main\n"
          "0x06005678\tvblank_handler\n"
          "   0600abcd   spaced_name  \n"
          "; a comment line\n"
          "# another comment\n"
          "// slash comment\n"
          "nothex should_be_ignored\n"
          "\n"
          "06009999\n"                 // address but no name -> ignored
          "0600AAAA lower_hex_addr\r\n" // CRLF line ending trimmed
    );

    FunctionNames fn;
    const size_t n = fn.Import(kTmp);

    Check(n == 4, "imported exactly the four named rows");
    Check(fn.NameOf(0x06001234) == "main", "bare hex + name");
    Check(fn.NameOf(0x06005678) == "vblank_handler", "0x prefix + tab separator");
    Check(fn.NameOf(0x0600ABCD) == "spaced_name", "leading/trailing/inner whitespace trimmed");
    Check(fn.NameOf(0x0600AAAA) == "lower_hex_addr", "CRLF trimmed, uppercase hex");
    Check(fn.HasName(0x06001234) && !fn.HasName(0x06009999), "no-name row not stored");
    Check(!fn.HasName(0x06002000), "unseen address has no name");
    Check(fn.NameOf(0x06002000) == "func_0x06002000", "unknown falls back to the default spelling");

    // A second import merges (and overrides) without dropping the first batch.
    Write("06001234 main_renamed\n0600BBBB extra\n");
    const size_t n2 = fn.Import(kTmp);
    Check(n2 == 2, "second import counts its own rows");
    Check(fn.NameOf(0x06001234) == "main_renamed", "later import overrides an address");
    Check(fn.NameOf(0x06005678) == "vblank_handler", "earlier names survive the merge");
    Check(fn.NameOf(0x0600BBBB) == "extra", "new name from the second import");

    // Missing file imports nothing, harmlessly.
    Check(fn.Import("no_such_file_here.tmp") == 0, "missing file imports zero");

    std::remove(kTmp);
    SaveAfterLoadPins();
    AliasFamilyPins();
    RenameIndexPins();
    if (gFail == 0) std::printf("All FunctionNames tests passed.\n");
    return gFail == 0 ? 0 : 1;
}
