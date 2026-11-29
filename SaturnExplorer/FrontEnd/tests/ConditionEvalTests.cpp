// Unit tests for the conditional-breakpoint / gated-tracepoint expression evaluator.
#include "Debug/ConditionEval.h"
#include "Debug/FormatString.h"

#include <cstdio>
#include <map>
#include <string>

using namespace sfe;

namespace
{
struct Mock : IFormatContext
{
    std::map<std::string, uint32_t> reg;
    std::map<uint32_t, uint8_t>     mem;
    bool GetValue(const std::string& n, uint32_t& o) const override
    {
        auto it = reg.find(n);
        if (it == reg.end()) return false;
        o = it->second; return true;
    }
    bool ReadMem(uint32_t a, uint32_t sz, uint32_t& o) const override
    {
        o = 0;
        for (uint32_t k = 0; k < sz; ++k)
        {
            auto it = mem.find(a + k);
            if (it == mem.end()) return false;
            o = (o << 8) | it->second;   // big-endian
        }
        return true;
    }
    bool ReadString(uint32_t, std::string&, size_t) const override { return false; }
};

int gFails = 0;
void chk(const Mock& m, const char* e, bool exp)
{
    const bool r = ConditionEval(e, m);
    if (r != exp) { std::printf("FAIL: '%s' got %d exp %d\n", e, r, exp); ++gFails; }
}
void chkValid(const char* e, bool wantErr)
{
    const bool has = !ConditionValidate(e).empty();
    if (has != wantErr) { std::printf("FAIL validate: '%s' err=%d exp=%d\n", e, has, wantErr); ++gFails; }
}
}  // namespace

int main()
{
    Mock m;
    m.reg = { {"r0",5}, {"r1",8}, {"r2",0x80}, {"r4",0}, {"pc",0x06001234} };
    m.mem = { {0x1000,0xDE}, {0x1001,0xAD}, {0x1002,0xBE}, {0x1003,0xEF} };

    chk(m, "r0 == 5", true);   chk(m, "r0 == 6", false);
    chk(m, "r4 != 0", false);  chk(m, "r0 != 0", true);
    chk(m, "r0 < 10 && r1 > 5", true);   chk(m, "r0 < 10 && r1 > 50", false);
    chk(m, "r0 == 5 || r0 == 9", true);
    chk(m, "r2 & 0x80", true);  chk(m, "r2 & 0x40", false);
    chk(m, "r2 & 0x80 == 0x80", true);    // comparison below bitwise (debugger DWIM)
    chk(m, "(r0 + r1) == 13", true);
    chk(m, "pc == 0x06001234", true);
    chk(m, "!r4", true);  chk(m, "!r0", false);
    chk(m, "~r0 == 0xFFFFFFFA", true);
    chk(m, "*0x1000 == 0xDEADBEEF", true);          // long, big-endian
    chk(m, "*0x1000:b == 0xDE", true);              // byte = high byte at addr
    chk(m, "*0x1000:w == 0xDEAD", true);
    chk(m, "r0 << 2 == 20", true);   chk(m, "r1 >> 1 == 4", true);
    chk(m, "", true);                               // empty guard = always true

    chkValid("r0 == 5", false);   chkValid("r0 ==", true);
    chkValid("*0x1000:z", true);  chkValid("(r0+1", true);
    chkValid("r0 & 3 == 3", false);
    // Names are checked as they are typed: a typo or a register that does not exist used to pass, and the guard then
    // failed open at the halt (the breakpoint stopped every time, silently).
    chkValid("r16 == 0", true);   chkValid("foo", true);   chkValid("r01 == 1", true);   chkValid("rx", true);
    chkValid("R15 == 0 && PC == 0x06000000", false);   chkValid("mach | macl", false);
    chkValid("frame > 3 && cycle >= 0", false);        chkValid("*(r4+8):b == 1", false);
    chkValid("sr & 1 && gbr && vbr && pr", false);

    // Format strings: a register name with a sign or a leading zero is refused when typed (it used to validate and
    // print "?" when the tracepoint fired), and the case of a hex spec is the spec's even after a blank.
    {
        auto fmtErr = [](const char* tmpl) { return !FormatValidate(tmpl).empty(); };
        if (!fmtErr("{r+5}") || !fmtErr("{r05}") || !fmtErr("{r16}") || fmtErr("{r15} {r0:X8} {*r4:u16}"))
        { std::printf("FAIL: format name validation\n"); ++gFails; }
        const std::string up = FormatEvaluate("{r1: X8}", m), low = FormatEvaluate("{r1: x8}", m);
        if (up != "00000008" || low != "00000008")   // 8 has no letters: check with a value that does
        { std::printf("FAIL: spaced spec '%s' '%s'\n", up.c_str(), low.c_str()); ++gFails; }
        Mock h = m;
        h.reg["r3"] = 0xABCDu;
        if (FormatEvaluate("{r3: X4}", h) != "ABCD" || FormatEvaluate("{r3: x4}", h) != "abcd")
        { std::printf("FAIL: spaced spec case '%s'\n", FormatEvaluate("{r3: X4}", h).c_str()); ++gFails; }
    }

    std::printf(gFails ? "ConditionEval: %d FAILED\n" : "ConditionEval: all passed\n", gFails);
    return gFails ? 1 : 0;
}
