/* The timeline recorder (se_timeline_capture.c) and its wire layouts (SeTimeline.h), with no emulator and no
 * socket: the test is both the export server (control half) and the emulate thread. A small reader below
 * checks every sealed blob against the schema's rules, so each scenario is also a validity test.
 * Contract: Docs/ProfilerTimelineSchema.md; the tests it owes are listed in its section 10. */
#include "se_timeline_capture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int gFailures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #expr); ++gFailures; } } while (0)
#define CHECK_EQ(got, want) do { const long long g_ = (long long)(got), w_ = (long long)(want); \
    if (g_ != w_) { fprintf(stderr, "CHECK failed at line %d: %s == %lld, want %lld\n", __LINE__, #got, g_, w_); ++gFailures; } } while (0)

unsigned int SeTlCxxRecord(unsigned char* out);

/* ---- a downloaded capture ---- */
#define MAXREC 4096
static unsigned char* gBlob;
static unsigned long long gLen;
static SeTlHeader gH;
static SeTlFrameDesc gD[64];
static SeTlRecord gR[MAXREC];
static const unsigned char* gExt[MAXREC];
static unsigned int gN;

/* Reads the sealed blob in two chunks of unequal size, the way a client would. */
static void Download(unsigned int conn, unsigned int id)
{
    SeTlChunkHeader c;
    unsigned long long at = 0;
    unsigned char probe[1];
    SeTlRead(conn, id, 0, 0, probe, &c);
    CHECK_EQ(c.result, SE_TL_RES_OK);
    gLen = c.totalLen;
    free(gBlob);
    gBlob = (unsigned char*)malloc((size_t)gLen + 1);
    while (at < gLen)
    {
        SeTlRead(conn, id, at, at ? 1000u : 100u, gBlob + at, &c);
        CHECK_EQ(c.result, SE_TL_RES_OK);
        CHECK_EQ(c.offset, at);
        if (!c.length) break;
        at += c.length;
    }
    CHECK_EQ(at, gLen);
}

/* The schema's rules a reader enforces. Returns 0 for a blob it must reject. */
static int Parse(void)
{
    unsigned int i, lastOrdinal[SE_TL_TRACK_LIMIT], seen[SE_TL_TRACK_LIMIT];
    long long lastEnd[SE_TL_TRACK_LIMIT], captureEnd = 0;
    unsigned long long off;
    unsigned char crcCopy[4];
    unsigned int crc;
    gN = 0;
    if (gLen < SE_TL_HEADER_LEN || !SeTlReadHeader(gBlob, &gH)) return 0;
    if (gH.schemaVersion != SE_TL_SCHEMA_VERSION || gH.headerLen < SE_TL_HEADER_LEN || gH.totalLen != gLen) return 0;
    if (gH.frameDescLen < SE_TL_FRAME_DESC_LEN || gH.recordBaseLen < SE_TL_RECORD_BASE_LEN) return 0;
    memcpy(crcCopy, gBlob + 96, 4);
    memset(gBlob + 96, 0, 4);
    crc = SeTlCrc32(0, gBlob, gLen);
    memcpy(gBlob + 96, crcCopy, 4);
    if (crc != gH.crc32) return 0;
    off = gH.headerLen;
    if (gH.frameDescCount > 64u || off + (unsigned long long)gH.frameDescCount * gH.frameDescLen + gH.recordBytes != gLen) return 0;
    for (i = 0; i < gH.frameDescCount; i++, off += gH.frameDescLen)
    {
        SeTlReadFrameDesc(gBlob + off, &gD[i]);
        if (gD[i].startTick != captureEnd) return 0;
        captureEnd += gD[i].lengthCycles;
        if ((gD[i].flags & SE_TL_FRAME_F_PARTIAL) && i + 1u != gH.frameDescCount) return 0;
    }
    memset(seen, 0, sizeof(seen));
    while (off < gLen)
    {
        SeTlRecord* r = &gR[gN];
        unsigned int want;
        if (gN >= MAXREC || off + gH.recordBaseLen > gLen) return 0;
        SeTlReadRecord(gBlob + off, r);
        gExt[gN] = gBlob + off + gH.recordBaseLen;
        off += gH.recordBaseLen + 8u * (unsigned long long)r->extUnits;
        if (off > gLen || r->producer >= SE_TL_TRACK_LIMIT) return 0;
        if (r->startTick < 0 || r->startTick > r->endTick || r->endTick > captureEnd) return 0;
        if ((r->flags & SE_TL_F_MARKER) && r->startTick != r->endTick) return 0;
        if (seen[r->producer])
        {
            if (r->ordinal != lastOrdinal[r->producer] + 1u) return 0;
            if (!((SE_TL_PRODUCERS_UNORDERED >> r->producer) & 1u) && r->endTick < lastEnd[r->producer]) return 0;
        }
        else if (r->ordinal != 0u) return 0;
        seen[r->producer] = 1; lastOrdinal[r->producer] = r->ordinal; lastEnd[r->producer] = r->endTick;
        /* frame assignment: the frame owning endTick, a boundary tick going to the later frame, captureEnd to the last */
        want = SE_TL_NO_FRAME;
        for (i = 0; i < gH.frameDescCount; i++)
            if (r->endTick >= gD[i].startTick && (r->endTick < gD[i].startTick + gD[i].lengthCycles || i + 1u == gH.frameDescCount)) { want = i; break; }
        if (r->frameIndex != want) return 0;
        gN++;
    }
    return gN == gH.recordCount;
}

static const SeTlRecord* FindKind(unsigned int kind, unsigned int nth)
{
    unsigned int i;
    for (i = 0; i < gN; i++) if (gR[i].kind == kind && !nth--) return &gR[i];
    return 0;
}
static unsigned int CountKind(unsigned int kind)
{
    unsigned int i, n = 0;
    for (i = 0; i < gN; i++) if (gR[i].kind == kind) n++;
    return n;
}

/* ---- driving the recorder ---- */
static unsigned int gReq = 100;
static unsigned int Begin(unsigned int conn, unsigned int frames, unsigned int bytes, unsigned int mode, unsigned int* id)
{
    SeTlRequest r;
    memset(&r, 0, sizeof(r));
    r.op = SE_TL_OP_BEGIN; r.payloadVersion = 1; r.requestId = ++gReq;
    r.mode = mode; r.frameCount = frames; r.byteLimit = bytes;
    return SeTlBegin(conn, &r, id);
}
static unsigned long long gFrameNo = 5000;
static void FrameBegin2(int masterTs, int slaveTs, unsigned int divisor)
{
    SeTlFrameInfo f;
    memset(&f, 0, sizeof(f));
    f.frameNo = gFrameNo++; f.timelineId = 3; f.clockDivisor = divisor; f.masterClockHz = 1746818182u; f.cacheMode = 1;
    f.cpuTs[0] = masterTs; f.cpuTs[1] = slaveTs;
    SeTlEmuFrameBegin(&f);
}
static void FrameBegin(void) { FrameBegin2(0, 0, 61); }
static void FrameClose(int endTs) { int c[2] = { 0, 0 }; SeTlEmuFrameClose(endTs, c); }
static unsigned int State(unsigned int conn) { SeTlStatus s; SeTlGetStatus(conn, &s); return s.state; }
static void Fresh(void) { SeTlResetAll(); SeTlSetSupport(SE_TL_TRACKS_DEFINED, 1); SeTlSetIdentity(0x1122334455667788ULL, 0xABCD0001u); }
static int Vblank(int ts, unsigned int in) { return SeTlMarker(SE_TL_KIND_VBLANK, SE_TL_TRACK_DISPLAY, SE_TL_TRACK_DISPLAY, SE_TL_PREC_EXACT, ts, 0, in, 0, 0, 0); }

/* ------------------------------------------------------------------------------------------------------ */
static void Layouts(void)
{
    unsigned char b[256], c[256];
    SeTlHeader h, h2; SeTlFrameDesc d, d2; SeTlRecord r, r2; SeTlStatus s, s2; SeTlChunkHeader k, k2; SeTlRequest q, q2;
    static const unsigned char example[16] = { 0x02,0x00, 0x0C,0x00, 0x02,0,0,0, 0x04,0x03,0,0,0,0,0,0 };
    unsigned int n, len;
    const unsigned char* pay;

    /* the round trips compare whole structs, so padding must match: start every one from zero */
    memset(&h2, 0, sizeof(h2)); memset(&d2, 0, sizeof(d2)); memset(&r2, 0, sizeof(r2)); memset(&s2, 0, sizeof(s2));
    memset(&k2, 0, sizeof(k2)); memset(&q2, 0, sizeof(q2));

    /* the worked example of schema section 8 */
    memset(b, 0xEE, sizeof(b));
    CHECK_EQ(SeTlExtVdp1Work(b, 2, 772), 16);
    CHECK(memcmp(b, example, 16) == 0);

    memset(&h, 0, sizeof(h));
    h.schemaVersion = 1; h.headerLen = 128; h.captureId = 0x01020304u; h.requestId = 0x05060708u;
    h.modeRequested = 2; h.modeActual = 1; h.cacheMode = 3; h.terminalReason = 4; h.flags = 0x11121314u;
    h.trackMask = 0x21222324u; h.frameDescLen = 64; h.frameDescCount = 0x31323334u; h.recordBaseLen = 48;
    h.recordCount = 0x4142434445464748ULL; h.recordBytes = 0x5152535455565758ULL; h.totalLen = 0x6162636465666768ULL;
    h.runId = 0x7172737475767778ULL; h.timelineId = 0x81828384u; h.patchId = 0x91929394u; h.triggerKind = 5;
    h.triggerFrameIndex = 0xA1A2A3A4u; h.triggerTick = -2; h.crc32 = 0xB1B2B3B4u;
    h.cpuCarryIn[0] = 7; h.cpuCarryIn[1] = -8; h.cpuCarryOut[0] = 9; h.cpuCarryOut[1] = -10;
    memset(b, 0xEE, sizeof(b));
    SeTlWriteHeader(b, &h);
    CHECK(memcmp(b, "SETL", 4) == 0);
    CHECK_EQ(b[4], 1); CHECK_EQ(b[6], 128); CHECK_EQ(b[8], 0x04); CHECK_EQ(b[11], 0x01); CHECK_EQ(b[12], 0x08);
    CHECK_EQ(b[16], 2); CHECK_EQ(b[17], 1); CHECK_EQ(b[18], 3); CHECK_EQ(b[19], 4); CHECK_EQ(b[20], 0x14); CHECK_EQ(b[24], 0x24);
    CHECK_EQ(b[28], 64); CHECK_EQ(b[32], 0x34); CHECK_EQ(b[36], 48); CHECK_EQ(b[40], 0x48); CHECK_EQ(b[47], 0x41);
    CHECK_EQ(b[48], 0x58); CHECK_EQ(b[56], 0x68); CHECK_EQ(b[64], 0x78); CHECK_EQ(b[72], 0x84); CHECK_EQ(b[76], 0x94);
    CHECK_EQ(b[80], 5); CHECK_EQ(b[81], 0); CHECK_EQ(b[84], 0xA4); CHECK_EQ(b[88], 0xFE); CHECK_EQ(b[95], 0xFF);
    CHECK_EQ(b[96], 0xB4); CHECK_EQ(b[100], 7); CHECK_EQ(b[104], 0xF8); CHECK_EQ(b[108], 9); CHECK_EQ(b[112], 0xF6);
    CHECK_EQ(b[116], 0); CHECK_EQ(b[127], 0); CHECK_EQ(b[128], 0xEE);
    CHECK(SeTlReadHeader(b, &h2) && memcmp(&h, &h2, sizeof(h)) == 0);
    b[0] = 'X'; CHECK(!SeTlReadHeader(b, &h2));

    memset(&d, 0, sizeof(d));
    d.frameNo = 0x0102030405060708ULL; d.timelineId = 0x11121314u; d.flags = 0x0F; d.startTick = 0x2122232425262728LL;
    d.lengthCycles = 0x31323334u; d.clockDivisor = 61; d.masterClockHz = 1746818182u;
    memset(b, 0xEE, sizeof(b));
    SeTlWriteFrameDesc(b, &d);
    CHECK_EQ(b[0], 0x08); CHECK_EQ(b[8], 0x14); CHECK_EQ(b[12], 0x0F); CHECK_EQ(b[16], 0x28); CHECK_EQ(b[24], 0x34);
    CHECK_EQ(b[28], 61); CHECK_EQ(SeTlGet32(b + 32), 1746818182u); CHECK_EQ(b[36], 0); CHECK_EQ(b[63], 0); CHECK_EQ(b[64], 0xEE);
    SeTlReadFrameDesc(b, &d2); CHECK(memcmp(&d, &d2, sizeof(d)) == 0);

    memset(&r, 0, sizeof(r));
    r.kind = 9; r.track = 10; r.precision = 0x20; r.extUnits = 3; r.flags = 0x0102; r.producer = 0x0A;
    r.ordinal = 0x11121314u; r.frameIndex = 0x21222324u; r.startTick = 0x3132333435363738LL; r.endTick = 0x4142434445464748LL;
    r.spanId = 0x51525354u; r.parentId = 0x61626364u; r.addr = 0x71727374u; r.arg = 0x81828384u;
    memset(b, 0xEE, sizeof(b));
    SeTlWriteRecord(b, &r);
    CHECK_EQ(b[0], 9); CHECK_EQ(b[1], 10); CHECK_EQ(b[2], 0x20); CHECK_EQ(b[3], 3); CHECK_EQ(b[4], 0x02); CHECK_EQ(b[5], 0x01);
    CHECK_EQ(b[6], 0x0A); CHECK_EQ(b[8], 0x14); CHECK_EQ(b[12], 0x24); CHECK_EQ(b[16], 0x38); CHECK_EQ(b[24], 0x48);
    CHECK_EQ(b[32], 0x54); CHECK_EQ(b[36], 0x64); CHECK_EQ(b[40], 0x74); CHECK_EQ(b[44], 0x84); CHECK_EQ(b[48], 0xEE);
    SeTlReadRecord(b, &r2); CHECK(memcmp(&r, &r2, sizeof(r)) == 0);

    /* one record with its extension, written by the C++ unit, must be these bytes here too */
    memset(b, 0, sizeof(b)); memset(c, 0, sizeof(c));
    n = SeTlCxxRecord(c);
    CHECK_EQ(n, 64);
    memset(&r, 0, sizeof(r));
    r.kind = SE_TL_KIND_VDP1_DRAW; r.track = 7; r.producer = 7; r.precision = 0x10; r.extUnits = 2; r.ordinal = 7; r.frameIndex = 1;
    r.startTick = 0x1122334455LL; r.endTick = 0x1122334499LL; r.spanId = 9; r.arg = 0x010101;
    SeTlWriteRecord(b, &r); SeTlExtVdp1Work(b + 48, 2, 772);
    CHECK(memcmp(b, c, 64) == 0);
    CHECK(memcmp(c + 48, example, 16) == 0);

    /* the other extensions: lengths, units and that a reader finds each by type */
    n = SeTlExtException(b, 0x06001000u, 0x06002000u, 0xF0u); CHECK_EQ(n, 16);
    n += SeTlExtDma(b + n, 0x05A00000u, 0x32, 1, 3, 2, 77, 1); CHECK_EQ(n, 40);
    n += SeTlExtDspWork(b + n, 0x0102030405ULL); CHECK_EQ(n, 56);
    pay = SeTlExtFind(b, n, SE_TL_EXT_DMA, &len);
    CHECK(pay && len == 16 && SeTlGet32(pay) == 0x05A00000u && pay[4] == 0x32 && pay[5] == 1 && pay[6] == 3 && pay[7] == 2
          && SeTlGet32(pay + 8) == 77 && SeTlGet32(pay + 12) == 1);
    pay = SeTlExtFind(b, n, SE_TL_EXT_DSP_WORK, &len); CHECK(pay && len == 8 && SeTlGet64(pay) == 0x0102030405ULL);
    pay = SeTlExtFind(b, n, SE_TL_EXT_EXCEPTION, &len); CHECK(pay && len == 12 && SeTlGet32(pay + 8) == 0xF0u);
    CHECK(SeTlExtFind(b, n, 99, &len) == 0);
    CHECK(SeTlExtFind(b, 12, SE_TL_EXT_DMA, &len) == 0);   /* truncated area: no read past it */

    memset(&s, 0, sizeof(s));
    s.state = 4; s.captureId = 0x11; s.lastRequestId = 0x12; s.lastResult = 6; s.flags = 3; s.terminalReason = 2; s.modeActual = 1;
    s.supportedTracks = 0x80FFFE; s.supportedTriggers = 1; s.framesRequested = 60; s.framesCompleted = 59;
    s.recordBytes = 0x0102030405ULL; s.totalLen = 0x0607080910ULL; s.recordLimit = 0x4000000; s.maxChunk = 0x100000;
    SeTlWriteStatus(b, &s);
    CHECK_EQ(SeTlGet32(b), 72); CHECK_EQ(b[4], 4); CHECK_EQ(b[8], 0x11); CHECK_EQ(b[12], 0x12); CHECK_EQ(b[16], 6); CHECK_EQ(b[20], 3);
    CHECK_EQ(b[24], 2); CHECK_EQ(b[28], 1); CHECK_EQ(b[36], 1); CHECK_EQ(b[40], 60); CHECK_EQ(b[44], 59); CHECK_EQ(b[48], 5);
    CHECK_EQ(b[56], 0x10); CHECK_EQ(SeTlGet32(b + 64), 0x4000000); CHECK_EQ(SeTlGet32(b + 68), 0x100000);
    CHECK_EQ(SeTlReadStatus(b, &s2), 72); CHECK(memcmp(&s, &s2, sizeof(s)) == 0);
    SeTlPut32(b, 80); CHECK_EQ(SeTlReadStatus(b, &s2), 80);   /* a longer section: read what is known, skip 80 */
    SeTlPut32(b, 40); CHECK_EQ(SeTlReadStatus(b, &s2), 0);

    memset(&k, 0, sizeof(k));
    k.captureId = 0x21; k.result = 6; k.offset = 0x0102030405ULL; k.totalLen = 0x0607080910ULL; k.length = 0x1000;
    SeTlWriteChunkHeader(b, &k);
    CHECK(memcmp(b, "SETC", 4) == 0); CHECK_EQ(SeTlGet32(b + 4), 36); CHECK_EQ(b[8], 0x21); CHECK_EQ(b[12], 6); CHECK_EQ(b[16], 5);
    CHECK_EQ(b[24], 0x10); CHECK_EQ(SeTlGet32(b + 32), 0x1000);
    CHECK_EQ(SeTlReadChunkHeader(b, &k2), 36); CHECK(memcmp(&k, &k2, sizeof(k)) == 0);
    b[3] = 'L'; CHECK_EQ(SeTlReadChunkHeader(b, &k2), 0);

    memset(&q, 0, sizeof(q));
    q.op = SE_TL_OP_BEGIN; q.payloadVersion = 1; q.requestId = 0x31; q.captureId = 0; q.mode = 2; q.triggerKind = 0; q.flags = 0;
    q.trackMask = 0xFE; q.frameCount = 60; q.byteLimit = 0x100000; q.preTriggerFrames = 0;
    CHECK_EQ(SeTlWriteRequest(b, &q), 48);
    CHECK_EQ(b[0], 1); CHECK_EQ(b[2], 1); CHECK_EQ(b[4], 0x31); CHECK_EQ(b[12], 2); CHECK_EQ(b[13], 0); CHECK_EQ(b[16], 0xFE);
    CHECK_EQ(b[20], 60); CHECK_EQ(SeTlGet32(b + 24), 0x100000);
    CHECK_EQ(SeTlReadRequest(b, 48, &q2), SE_TL_RES_OK); CHECK(memcmp(&q, &q2, sizeof(q)) == 0);
    CHECK_EQ(SeTlReadRequest(b, 47, &q2), SE_TL_RES_BAD_REQUEST);
    b[2] = 2; CHECK_EQ(SeTlReadRequest(b, 48, &q2), SE_TL_RES_BAD_REQUEST);
    memset(&q, 0, sizeof(q));
    q.op = SE_TL_OP_READ; q.payloadVersion = 1; q.requestId = 0x32; q.captureId = 9; q.offset = 0x0102030405ULL; q.maxLen = 0x10000;
    CHECK_EQ(SeTlWriteRequest(b, &q), 24); CHECK_EQ(b[12], 5); CHECK_EQ(SeTlGet32(b + 20), 0x10000);
    CHECK_EQ(SeTlReadRequest(b, 24, &q2), SE_TL_RES_OK); CHECK(memcmp(&q, &q2, sizeof(q)) == 0);
    q.op = SE_TL_OP_STOP; CHECK_EQ(SeTlWriteRequest(b, &q), 12);

    CHECK_EQ(SeTlCrc32(0, (const unsigned char*)"123456789", 9), 0xCBF43926u);
    CHECK_EQ(SeTlCrc32(SeTlCrc32(0, (const unsigned char*)"1234", 4), (const unsigned char*)"56789", 5), 0xCBF43926u);

    /* Sh2Dmac arg: bytes from TCR and the CHCR transfer size */
    CHECK_EQ(SeTlDmacBytes(8, 0u << 10), 8);
    CHECK_EQ(SeTlDmacBytes(8, 1u << 10), 16);
    CHECK_EQ(SeTlDmacBytes(8, 2u << 10), 32);
    CHECK_EQ(SeTlDmacBytes(8, 3u << 10), 32);            /* the 16-byte mode counts longwords */
    CHECK_EQ(SeTlDmacBytes(0, 2u << 10), 0x4000000u);    /* TCR 0 is 0x1000000 units */
    CHECK_EQ(SeTlDmacBytes(4090, 2u << 10), 16360);      /* a re-enabled channel: what is left */
    CHECK_EQ(SE_TL_TRACK_CPU_FUNC(1), 6); CHECK_EQ(SE_TL_TRACK_DMAC(1), 14); CHECK_EQ(SE_TL_TRACK_SCU_DMA(2), 11);
}

/* Exactly N frames, the descriptor chain, and frame assignment at boundaries. */
static void ExactFrames(void)
{
    unsigned int id = 0, i;
    SeTlStatus st;
    Fresh();
    CHECK_EQ(Begin(1, 3, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    CHECK(id != 0);
    CHECK_EQ(State(1), SE_TL_STATE_ARMED);
    CHECK_EQ(Vblank(5, 1), 0);                 /* armed is not recording */
    FrameClose(999);                           /* a frame already in progress when armed is not part of it */
    CHECK_EQ(State(1), SE_TL_STATE_ARMED);
    FrameBegin2(12, 0, 61);
    CHECK_EQ(State(1), SE_TL_STATE_RECORDING);
    CHECK(Vblank(0, 0));                       /* tick 0 */
    CHECK(Vblank(1000, 1));                    /* exactly on the boundary between frames 0 and 1 */
    FrameClose(1000);
    SeTlGetStatus(1, &st); CHECK_EQ(st.framesCompleted, 1); CHECK_EQ(st.recordBytes, 96); CHECK_EQ(st.framesRequested, 3);
    FrameBegin();
    /* a device clock lagging the frame start (a rejected DMA seen on a stale DMA clock): tick 990, frame 0 */
    CHECK(SeTlMarker(SE_TL_KIND_SCU_DMA, SE_TL_TRACK_SCU_DMA(0), SE_TL_TRACK_SCU_DMA(0), SE_TL_PREC_OBSERVED, -10, 0, 0, 0, 0, 0));
    CHECK(Vblank(500, 1));
    FrameClose(1200);
    FrameBegin2(0, 0, 65);
    CHECK(Vblank(700, 0));
    CHECK(Vblank(800, 1));                     /* exactly at captureEnd */
    { int c[2] = { 3, 0 }; SeTlEmuFrameClose(800, c); }
    CHECK_EQ(State(1), SE_TL_STATE_READY);
    CHECK_EQ(SeTlActive, 0);
    FrameBegin(); CHECK_EQ(Vblank(1, 1), 0); FrameClose(1000);   /* later frames are not recorded */
    SeTlGetStatus(1, &st);
    CHECK_EQ(st.terminalReason, SE_TL_END_FRAME_LIMIT); CHECK_EQ(st.framesCompleted, 3); CHECK(st.flags & SE_TL_STATUS_F_OWNER);
    Download(1, id);
    CHECK(Parse());
    CHECK_EQ(gH.frameDescCount, 3); CHECK_EQ(gH.terminalReason, SE_TL_END_FRAME_LIMIT); CHECK_EQ(gH.flags, 0);
    CHECK_EQ(gH.captureId, id); CHECK_EQ(gH.requestId, gReq); CHECK_EQ(gH.modeActual, 1); CHECK_EQ(gH.cacheMode, 1);
    CHECK(gH.runId == 0x1122334455667788ULL); CHECK_EQ(gH.patchId, 0xABCD0001u); CHECK_EQ(gH.timelineId, 3);
    CHECK_EQ(gH.cpuCarryIn[0], 12); CHECK_EQ(gH.cpuCarryOut[0], 3); CHECK_EQ(gH.triggerFrameIndex, SE_TL_NO_FRAME);
    CHECK_EQ(gH.totalLen, 128 + 3 * 64 + 6 * 48);
    CHECK_EQ(gD[0].startTick, 0); CHECK_EQ(gD[0].lengthCycles, 1000); CHECK_EQ(gD[1].startTick, 1000); CHECK_EQ(gD[1].lengthCycles, 1200);
    CHECK_EQ(gD[2].startTick, 2200); CHECK_EQ(gD[2].lengthCycles, 800);
    CHECK(gD[0].frameNo + 1 == gD[1].frameNo); CHECK_EQ(gD[0].clockDivisor, 61);
    CHECK_EQ(gD[1].flags, 0); CHECK_EQ(gD[2].flags, SE_TL_FRAME_F_DIV_CHANGED); CHECK_EQ(gD[2].clockDivisor, 65);
    CHECK_EQ(gN, 6);
    CHECK_EQ(gR[0].endTick, 0); CHECK_EQ(gR[0].frameIndex, 0);
    CHECK_EQ(gR[1].endTick, 1000); CHECK_EQ(gR[1].frameIndex, 1);     /* the boundary belongs to the later frame */
    CHECK_EQ(gR[2].endTick, 990); CHECK_EQ(gR[2].frameIndex, 0);
    CHECK_EQ(gR[3].endTick, 1500); CHECK_EQ(gR[3].frameIndex, 1);
    CHECK_EQ(gR[5].endTick, 3000); CHECK_EQ(gR[5].frameIndex, 2);     /* captureEnd belongs to the last frame */
    CHECK_EQ(gR[2].ordinal, 0); CHECK_EQ(gR[2].producer, 9);
    for (i = 0; i < gN; i++) { if (i != 2) CHECK_EQ(gR[i].ordinal, i - (i > 2)); CHECK_EQ(gR[i].flags, SE_TL_F_MARKER); }
}

/* A span open from before the capture to after it, and a CPU step overshooting the final boundary. */
static unsigned int gSeedCalls, gSealCalls;
static void SeedSleep(void)
{
    gSeedCalls++;
    CHECK(SeTlSlotOpenAtStart(SE_TL_SLOT_CPU_STATE(0), SE_TL_KIND_CPU_STATE, SE_TL_TRACK_CPU_STATE(0), SE_TL_TRACK_CPU_STATE(0), 0x06004000u, SE_TL_CPU_SLEEP) != 0);
}
static void BeforeSeal(void)
{
    unsigned char e[16];
    gSealCalls++;
    if (SeTlSlotSpanId(SE_TL_SLOT_VDP1)) SeTlSlotSetExt(SE_TL_SLOT_VDP1, e, SeTlExtVdp1Work(e, 41, 9000));
}
static void OpenAcross(void)
{
    unsigned int id, len;
    const SeTlRecord* r;
    const unsigned char* pay;
    int carry[2] = { 0, 14 };
    Fresh();
    gSeedCalls = gSealCalls = 0;
    SeTlSetCallbacks(SeedSleep, BeforeSeal);
    CHECK_EQ(Begin(0, 1, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    FrameBegin();
    CHECK_EQ(gSeedCalls, 1);
    CHECK(SeTlSlotOpen(SE_TL_SLOT_VDP1, SE_TL_KIND_VDP1_DRAW, SE_TL_TRACK_VDP1, SE_TL_TRACK_VDP1, SE_TL_PREC_EXACT, 300, 0, 1u << 8, 0) != 0);
    /* the slave's last step runs 14 cycles past the frame: its state change and a marker inside the overshoot */
    CHECK(SeTlSlotOpen(SE_TL_SLOT_CPU_STATE(1), SE_TL_KIND_CPU_STATE, SE_TL_TRACK_CPU_STATE(1), SE_TL_TRACK_CPU_STATE(1), SE_TL_PREC_EXACT, 1010, 0, SE_TL_CPU_STALL, 0) != 0);
    CHECK(SeTlMarker(SE_TL_KIND_EXC_RETURN, SE_TL_TRACK_CPU_INT(1), SE_TL_TRACK_CPU_INT(1), SE_TL_PREC_INFERRED, 1012, 0x06001234u, 0x06002000u, 0, 0, 0));
    SeTlEmuFrameClose(1000, carry);
    CHECK_EQ(gSealCalls, 1);
    Download(0, id);
    CHECK(Parse());
    CHECK_EQ(gH.frameDescCount, 1); CHECK_EQ(gH.cpuCarryOut[1], 14); CHECK_EQ(gN, 4);
    r = FindKind(SE_TL_KIND_CPU_STATE, 0);     /* the master asleep for the whole capture: one record */
    CHECK(r && r->track == 1 && r->startTick == 0 && r->endTick == 1000 && r->frameIndex == 0);
    if (r) { CHECK_EQ(r->flags, SE_TL_F_OPEN_AT_START | SE_TL_F_CLOSED_BY_END); CHECK_EQ(r->precision, 0x44); CHECK_EQ(r->arg, SE_TL_CPU_SLEEP); CHECK_EQ(r->addr, 0x06004000u); }
    r = FindKind(SE_TL_KIND_CPU_STATE, 1);     /* opened inside the overshoot: clipped to nothing at captureEnd */
    CHECK(r && r->track == 4 && r->startTick == 1000 && r->endTick == 1000 && (r->flags & SE_TL_F_CLOSED_BY_END));
    r = FindKind(SE_TL_KIND_EXC_RETURN, 0);
    CHECK(r && r->endTick == 1000 && r->frameIndex == 0 && (r->flags & SE_TL_F_CLOSED_BY_END) && (r->flags & SE_TL_F_MARKER));
    r = FindKind(SE_TL_KIND_VDP1_DRAW, 0);     /* closed at seal with the extension the producer refreshed */
    CHECK(r && r->startTick == 300 && r->endTick == 1000 && r->extUnits == 2 && r->flags == SE_TL_F_CLOSED_BY_END && r->spanId != 0);
    if (r)
    {
        pay = SeTlExtFind(gExt[r - gR], 16, SE_TL_EXT_VDP1_WORK, &len);
        CHECK(pay && SeTlGet32(pay) == 41 && SeTlGet64(pay + 4) == 9000);
    }
}

/* Spans closed by their producer, across frames, and the two-clock ordering exception. */
static void Spans(void)
{
    unsigned int id, a, b2;
    unsigned char e[24];
    const SeTlRecord* r;
    Fresh();
    CHECK_EQ(Begin(0, 2, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    FrameBegin();
    a = SeTlSlotOpen(SE_TL_SLOT_SCU_DMA(1), SE_TL_KIND_SCU_DMA, SE_TL_TRACK_SCU_DMA(1), SE_TL_TRACK_SCU_DMA(1), SE_TL_PREC_EXACT, 900, 0x06004000u, 0x400, 0);
    CHECK(a != 0);
    CHECK_EQ(SeTlSlotSpanId(SE_TL_SLOT_SCU_DMA(1)), a);
    /* two channels of one CPU's DMAC, closed in hook order on two clocks: the later close has the earlier tick */
    SeTlSlotOpen(SE_TL_SLOT_DMAC(0, 0), SE_TL_KIND_SH2_DMAC, SE_TL_TRACK_DMAC(0), SE_TL_TRACK_DMAC(0), SE_TL_PREC_EXACT, 100, 0x06008000u, 4, 0);
    SeTlSlotOpen(SE_TL_SLOT_DMAC(0, 1), SE_TL_KIND_SH2_DMAC, SE_TL_TRACK_DMAC(0), SE_TL_TRACK_DMAC(0), SE_TL_PREC_EXACT, 100, 0x06009000u, 0x400, 0);
    SeTlSlotSetExt(SE_TL_SLOT_DMAC(0, 0), e, SeTlExtDma(e, 0x00200000u, 0, 3, SE_TL_DMA_END_COMPLETE, 0, 1, 0));
    SeTlSlotClose(SE_TL_SLOT_DMAC(0, 0), SE_TL_PREC_OBSERVED, 519, 0);
    SeTlSlotSetExt(SE_TL_SLOT_DMAC(0, 1), e, SeTlExtDma(e, 0x00201000u, 0, 3, SE_TL_DMA_END_DISABLED, 1, 1, 0));
    SeTlSlotClose(SE_TL_SLOT_DMAC(0, 1), SE_TL_PREC_EXACT, 501, 0);
    /* an end on a clock behind the span's own start is written at the start */
    b2 = SeTlSlotOpen(SE_TL_SLOT_DMAC(1, 0), SE_TL_KIND_SH2_DMAC, SE_TL_TRACK_DMAC(1), SE_TL_TRACK_DMAC(1), SE_TL_PREC_EXACT, 600, 0, 16, 0);
    SeTlSlotClose(SE_TL_SLOT_DMAC(1, 0), SE_TL_PREC_OBSERVED, 552, 0);
    CHECK_EQ(SeTlSlotSpanId(SE_TL_SLOT_DMAC(1, 0)), 0);
    FrameClose(1000);
    FrameBegin();
    SeTlSlotSetExt(SE_TL_SLOT_SCU_DMA(1), e, SeTlExtDma(e, 0x05A00000u, 0x32, 1, SE_TL_DMA_END_COMPLETE, 1, 1, 0));
    SeTlSlotClose(SE_TL_SLOT_SCU_DMA(1), SE_TL_PREC_EXACT, 250, 0);
    /* opened twice with no close seen: the first is written as lost at the second's start */
    SeTlSlotOpen(SE_TL_SLOT_SCU_DSP, SE_TL_KIND_SCU_DSP, SE_TL_TRACK_SCU_DSP, SE_TL_TRACK_SCU_DSP, SE_TL_PREC_EXACT, 300, 0, 1, 0);
    SeTlSlotOpen(SE_TL_SLOT_SCU_DSP, SE_TL_KIND_SCU_DSP, SE_TL_TRACK_SCU_DSP, SE_TL_TRACK_SCU_DSP, SE_TL_PREC_EXACT, 400, 0, 1, 0);
    SeTlSlotSetArg(SE_TL_SLOT_SCU_DSP, 1u | (1u << 8));
    SeTlSlotClose(SE_TL_SLOT_SCU_DSP, SE_TL_PREC_EMULATED, 450, 0);
    FrameClose(1000);
    CHECK_EQ(State(0), SE_TL_STATE_READY);
    Download(0, id);
    CHECK(Parse());                             /* the reader accepts the DMAC pair */
    r = FindKind(SE_TL_KIND_SH2_DMAC, 0); CHECK(r && r->endTick == 519 && r->ordinal == 0 && r->precision == 0x20 && r->extUnits == 3);
    r = FindKind(SE_TL_KIND_SH2_DMAC, 1); CHECK(r && r->endTick == 501 && r->ordinal == 1 && r->precision == 0x00);
    r = FindKind(SE_TL_KIND_SH2_DMAC, 2); CHECK(r && r->spanId == b2 && r->startTick == 600 && r->endTick == 600);
    r = FindKind(SE_TL_KIND_SCU_DMA, 0);       /* one record for a span crossing a frame boundary */
    CHECK(r && r->spanId == a && r->startTick == 900 && r->endTick == 1250 && r->frameIndex == 1 && r->flags == 0 && r->arg == 0x400);
    CHECK_EQ(CountKind(SE_TL_KIND_SCU_DMA), 1);
    r = FindKind(SE_TL_KIND_SCU_DSP, 0); CHECK(r && r->startTick == 1300 && r->endTick == 1400 && r->flags == SE_TL_F_CLOSED_BY_LOSS);
    r = FindKind(SE_TL_KIND_SCU_DSP, 1); CHECK(r && r->startTick == 1400 && r->endTick == 1450 && r->flags == 0 && r->arg == 0x101 && r->precision == 0x10);

    /* The same inversion in any other producer is rejected by the reader. */
    Fresh();
    CHECK_EQ(Begin(0, 1, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    FrameBegin(); Vblank(519, 1); Vblank(501, 0); FrameClose(1000);
    Download(0, id);
    CHECK(!Parse());
    gBlob[130] ^= 1; CHECK(!Parse());           /* and so is a blob whose checksum does not match */
}

/* The record budget: stop early, keep a bounded partial result, close what is open from the reserve. */
static void Capacity(void)
{
    unsigned int id, i, wrote = 0;
    SeTlStatus st;
    const SeTlRecord* r;
    Fresh();
    CHECK_EQ(Begin(0, 10, 10 * 48, SE_TL_MODE_FUNCTIONS, &id), SE_TL_RES_OK);
    FrameBegin(); for (i = 0; i < 4; i++) wrote += (unsigned)Vblank(100 * (int)i, i & 1); FrameClose(1000);
    FrameBegin();
    SeTlSlotOpen(SE_TL_SLOT_VDP1, SE_TL_KIND_VDP1_DRAW, SE_TL_TRACK_VDP1, SE_TL_TRACK_VDP1, SE_TL_PREC_EXACT, 50, 0, 1u << 8, 0);
    SeTlFuncCall(0, 60, 0x06010000u, 0x06000100u, 0);
    SeTlFuncCall(0, 70, 0x06020000u, 0x06010010u, 0);
    for (i = 0; i < 20; i++) wrote += (unsigned)Vblank(100 + 10 * (int)i, i & 1);
    CHECK_EQ(wrote, 10);                        /* the eleventh did not fit */
    CHECK_EQ(SeTlActive, 0);
    CHECK_EQ(State(0), SE_TL_STATE_READY);
    CHECK_EQ(SeTlFuncDepth(0), 0);
    FrameClose(1000);                           /* the frame it stopped in closing later changes nothing */
    SeTlGetStatus(0, &st);
    CHECK_EQ(st.terminalReason, SE_TL_END_BUFFER_FULL); CHECK_EQ(st.framesCompleted, 1); CHECK_EQ(st.recordLimit, 480);
    Download(0, id);
    CHECK(Parse());
    CHECK_EQ(gH.flags, SE_TL_HDR_F_PARTIAL_LAST | SE_TL_HDR_F_TRUNCATED); CHECK_EQ(gH.frameDescCount, 2);
    CHECK_EQ(gD[1].flags, SE_TL_FRAME_F_PARTIAL); CHECK_EQ(gD[1].lengthCycles, 160);   /* up to the record that did not fit */
    CHECK_EQ(gN, 13); CHECK_EQ(gH.recordBytes, 13 * 48); CHECK_EQ(gH.modeActual, 2);
    r = FindKind(SE_TL_KIND_FUNCTION, 0);       /* the child first, its parent named though written after it */
    CHECK(r && r->addr == 0x06020000u && r->endTick == 1160 && r->flags == (SE_TL_F_CLOSED_BY_END | SE_TL_F_CLOSED_NO_SPACE));
    if (r) { const SeTlRecord* p = FindKind(SE_TL_KIND_FUNCTION, 1); CHECK(p && p->addr == 0x06010000u && r->parentId == p->spanId && p->parentId == 0 && p->arg == 0x06000100u); }
    r = FindKind(SE_TL_KIND_VDP1_DRAW, 0);
    CHECK(r && r->startTick == 1050 && r->endTick == 1160 && r->flags == (SE_TL_F_CLOSED_BY_END | SE_TL_F_CLOSED_NO_SPACE));
}

/* Function stacks: nesting, the depth ceiling, loss of observation. */
static void Functions(void)
{
    unsigned int id, i;
    const SeTlRecord *r, *p;
    Fresh();
    CHECK_EQ(Begin(0, 1, 0, SE_TL_MODE_FUNCTIONS, &id), SE_TL_RES_OK);
    FrameBegin();
    SeTlFuncReturn(1, 5);                       /* a return from an unknown root closes nothing */
    SeTlFuncCall(1, 10, 0x06000A00u, 0x06000900u, 0);
    SeTlFuncCall(1, 20, 0x06000B00u, 0x06000A10u, SE_TL_F_EXC_HANDLER);
    SeTlFuncReturn(1, 30);
    /* a foreign callback owner takes over: coverage is lost until the next call */
    SeTlFuncLost(1, 40, SE_TL_GAP_FOREIGN);
    CHECK_EQ(SeTlFuncDepth(1), 0);
    SeTlFuncLost(1, 45, SE_TL_GAP_LOST);        /* a second loss inside the gap does not start another */
    SeTlFuncCall(1, 60, 0x06000C00u, 0, 0);
    SeTlFuncReturn(1, 70);
    /* the master goes 257 deep */
    for (i = 0; i < 256; i++) SeTlFuncCall(0, 100 + (int)i, 0x06100000u + i * 16u, 0x06000000u, 0);
    CHECK_EQ(SeTlFuncDepth(0), 256);
    SeTlFuncCall(0, 400, 0x06200000u, 0, 0);
    CHECK_EQ(SeTlFuncDepth(0), 0);
    SeTlFuncCall(0, 450, 0x06300000u, 0x06300100u, 0);   /* the next call reseeds from an unknown root */
    CHECK_EQ(SeTlFuncDepth(0), 1);
    SeTlFuncReturn(0, 460);
    FrameClose(1000);
    Download(0, id);
    CHECK(Parse());
    CHECK(gH.flags & SE_TL_HDR_F_FUNC_GAPS);
    r = FindKind(SE_TL_KIND_FUNCTION, 0);       /* slave: the handler, then its caller closed by the loss */
    p = FindKind(SE_TL_KIND_FUNCTION, 1);
    CHECK(r && p && r->track == 6 && r->addr == 0x06000B00u && r->startTick == 20 && r->endTick == 30 && r->flags == SE_TL_F_EXC_HANDLER
          && r->parentId == p->spanId && p->endTick == 40 && p->flags == SE_TL_F_CLOSED_BY_LOSS);
    r = FindKind(SE_TL_KIND_FUNCTION_GAP, 0);
    CHECK(r && r->track == 6 && r->startTick == 40 && r->endTick == 60 && r->arg == SE_TL_GAP_FOREIGN);
    r = FindKind(SE_TL_KIND_FUNCTION, 2); CHECK(r && r->addr == 0x06000C00u && r->parentId == 0 && r->flags == 0);
    /* master: 256 spans closed at the overflow, deepest first, then the gap, then the reseeded call */
    r = FindKind(SE_TL_KIND_FUNCTION, 3);
    CHECK(r && r->track == 3 && r->addr == 0x06100000u + 255u * 16u && r->endTick == 400 && r->flags == SE_TL_F_CLOSED_BY_LOSS);
    r = FindKind(SE_TL_KIND_FUNCTION, 3 + 255);
    CHECK(r && r->addr == 0x06100000u && r->startTick == 100 && r->endTick == 400 && r->parentId == 0);
    r = FindKind(SE_TL_KIND_FUNCTION_GAP, 1);
    CHECK(r && r->track == 3 && r->startTick == 400 && r->endTick == 450 && r->arg == SE_TL_GAP_DEPTH);
    r = FindKind(SE_TL_KIND_FUNCTION, 3 + 256);
    CHECK(r && r->addr == 0x06300000u && r->startTick == 450 && r->endTick == 460 && r->parentId == 0);
    CHECK_EQ(CountKind(SE_TL_KIND_FUNCTION), 3 + 256 + 1); CHECK_EQ(CountKind(SE_TL_KIND_FUNCTION_GAP), 2);

    /* a track left out of the mask records nothing and costs no bytes */
    Fresh();
    { SeTlRequest q; memset(&q, 0, sizeof(q)); q.requestId = ++gReq; q.mode = 1; q.frameCount = 1; q.trackMask = 1u << SE_TL_TRACK_DISPLAY;
      CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_OK); }
    FrameBegin();
    SeTlFuncCall(0, 1, 2, 3, 0); CHECK_EQ(SeTlFuncDepth(0), 0);
    CHECK_EQ(SeTlSlotOpen(SE_TL_SLOT_VDP1, SE_TL_KIND_VDP1_DRAW, SE_TL_TRACK_VDP1, SE_TL_TRACK_VDP1, 0, 5, 0, 0, 0), 0);
    CHECK(Vblank(10, 1));
    FrameClose(100);
    Download(0, id); CHECK(Parse()); CHECK_EQ(gN, 1); CHECK_EQ(gH.trackMask, 1u << SE_TL_TRACK_DISPLAY);
}

/* State load, whole-machine reset, Stop, and captures that seal with no frame. */
static void Interruptions(void)
{
    unsigned int id;
    const SeTlRecord* r;
    SeTlStatus st;
    /* a state load inside the second frame */
    Fresh();
    CHECK_EQ(Begin(0, 5, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    FrameBegin(); Vblank(10, 1); FrameClose(1000);
    FrameBegin();
    SeTlSlotOpen(SE_TL_SLOT_VDP1, SE_TL_KIND_VDP1_DRAW, SE_TL_TRACK_VDP1, SE_TL_TRACK_VDP1, SE_TL_PREC_EXACT, 100, 0, 1u << 8, 0);
    SeTlEmuStateLoaded(350);
    CHECK_EQ(State(0), SE_TL_STATE_READY);
    Download(0, id); CHECK(Parse());
    CHECK_EQ(gH.terminalReason, SE_TL_END_STATE_LOAD); CHECK_EQ(gH.frameDescCount, 2); CHECK_EQ(gH.flags, SE_TL_HDR_F_PARTIAL_LAST);
    CHECK_EQ(gD[1].lengthCycles, 350); CHECK_EQ(gD[1].flags, SE_TL_FRAME_F_PARTIAL);
    r = FindKind(SE_TL_KIND_VDP1_DRAW, 0);
    CHECK(r && r->endTick == 1350 && r->frameIndex == 1 && r->flags == (SE_TL_F_CLOSED_BY_END | SE_TL_F_CLOSED_BY_RESET));
    SeTlGetStatus(0, &st); CHECK_EQ(st.framesCompleted, 1);
    /* no replacement recording starts by itself */
    FrameBegin(); CHECK_EQ(SeTlActive, 0); FrameClose(1000);

    /* a whole-machine reset lands at a frame start, before the begin hook: the completed frames are kept.
     * A record that overshot the last boundary is clipped back into the last frame. */
    Fresh();
    CHECK_EQ(Begin(0, 5, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    FrameBegin(); Vblank(1004, 1); FrameClose(1000);
    SeTlEmuMachineReset();
    CHECK_EQ(State(0), SE_TL_STATE_READY);
    Download(0, id); CHECK(Parse());
    CHECK_EQ(gH.terminalReason, SE_TL_END_MACHINE_RESET); CHECK_EQ(gH.frameDescCount, 1); CHECK_EQ(gH.flags, 0);
    CHECK_EQ(gN, 1); CHECK_EQ(gR[0].endTick, 1000); CHECK_EQ(gR[0].frameIndex, 0); CHECK(gR[0].flags & SE_TL_F_CLOSED_BY_END);

    /* Stop: recording goes on to the next frame close */
    Fresh();
    CHECK_EQ(Begin(0, 50, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    FrameBegin(); FrameClose(1000); FrameBegin();
    CHECK_EQ(SeTlStop(0, ++gReq, id), SE_TL_RES_OK);
    SeTlEmuHaltGate();
    CHECK_EQ(State(0), SE_TL_STATE_RECORDING);
    CHECK(Vblank(20, 1));
    FrameClose(900);
    CHECK_EQ(State(0), SE_TL_STATE_READY);
    Download(0, id); CHECK(Parse());
    CHECK_EQ(gH.terminalReason, SE_TL_END_STOPPED); CHECK_EQ(gH.frameDescCount, 2); CHECK_EQ(gH.flags, 0); CHECK_EQ(gN, 1);
    CHECK_EQ(SeTlStop(0, ++gReq, id), SE_TL_RES_NOT_READY);

    /* Stop while Armed and halted: an empty capture is sealed at the halt gate */
    Fresh();
    CHECK_EQ(Begin(0, 5, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    SeTlEmuHaltGate(); CHECK_EQ(State(0), SE_TL_STATE_ARMED);
    CHECK_EQ(SeTlStop(0, ++gReq, id), SE_TL_RES_OK);
    SeTlEmuHaltGate(); CHECK_EQ(State(0), SE_TL_STATE_READY);
    Download(0, id); CHECK(Parse());
    CHECK_EQ(gLen, 128); CHECK_EQ(gH.frameDescCount, 0); CHECK_EQ(gH.recordCount, 0); CHECK_EQ(gH.terminalReason, SE_TL_END_STOPPED);
    CHECK_EQ(gH.captureId, id); CHECK_EQ(gH.modeRequested, 1);

    /* a load, and a reset, while Armed */
    Fresh();
    CHECK_EQ(Begin(0, 5, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    SeTlEmuStateLoaded(77);
    CHECK_EQ(State(0), SE_TL_STATE_READY);
    Download(0, id); CHECK(Parse()); CHECK_EQ(gH.terminalReason, SE_TL_END_STATE_LOAD); CHECK_EQ(gH.frameDescCount, 0);
    Fresh();
    CHECK_EQ(Begin(0, 5, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    SeTlEmuMachineReset();
    Download(0, id); CHECK(Parse()); CHECK_EQ(gH.terminalReason, SE_TL_END_MACHINE_RESET);
    /* with nothing armed, neither does anything */
    Fresh(); SeTlEmuStateLoaded(1); SeTlEmuMachineReset(); SeTlEmuHaltGate(); CHECK_EQ(State(0), SE_TL_STATE_IDLE);

    /* a load in the first frame: zero complete frames, still sealed, so the client can show why */
    Fresh();
    CHECK_EQ(Begin(0, 5, 0, SE_TL_MODE_HARDWARE, &id), SE_TL_RES_OK);
    FrameBegin(); Vblank(40, 1); SeTlEmuStateLoaded(0);
    Download(0, id); CHECK(Parse());
    CHECK_EQ(gH.frameDescCount, 1); CHECK_EQ(gD[0].flags, SE_TL_FRAME_F_PARTIAL); CHECK_EQ(gD[0].lengthCycles, 40);
    SeTlGetStatus(0, &st); CHECK_EQ(st.framesCompleted, 0);
}

static unsigned int gCancelConn, gCancelId, gSawFinalizing;
static void CancelMidSeal(void)
{
    SeTlStatus st;
    SeTlGetStatus(gCancelConn, &st);
    if (st.state == SE_TL_STATE_FINALIZING) gSawFinalizing = 1;
    SeTlCancel(gCancelConn, 0x7F000000u, gCancelId);
}

/* Every row of the lifecycle table, ownership, idempotent requests and Read's boundaries. */
static void Lifecycle(void)
{
    unsigned int id, id2 = 0, again = 0;
    SeTlRequest q;
    SeTlStatus st;
    SeTlChunkHeader c;
    unsigned char buf[4096];
    Fresh();
    /* requests the server must refuse without starting anything */
    memset(&q, 0, sizeof(q)); q.mode = 1; q.frameCount = 1;
    q.requestId = ++gReq; q.triggerKind = 3; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_UNSUPPORTED); q.triggerKind = 0;
    q.requestId = ++gReq; q.triggerKind = 9; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_BAD_REQUEST); q.triggerKind = 0;
    q.requestId = ++gReq; q.triggerArg[2] = 1; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_BAD_REQUEST); q.triggerArg[2] = 0;
    q.requestId = ++gReq; q.preTriggerFrames = 1; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_BAD_REQUEST); q.preTriggerFrames = 0;
    q.requestId = ++gReq; q.flags = 1; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_BAD_REQUEST); q.flags = 0;
    q.requestId = ++gReq; q.mode = 3; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_BAD_REQUEST); q.mode = 1;
    q.requestId = ++gReq; q.frameCount = 0; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_BAD_REQUEST);
    q.requestId = ++gReq; q.frameCount = 3601; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_BAD_REQUEST); q.frameCount = 1;
    q.requestId = ++gReq; q.byteLimit = SE_TL_RECORD_BYTES_MAX + 1u; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_BAD_REQUEST); q.byteLimit = 0;
    q.requestId = ++gReq; q.trackMask = 1u << 20; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_UNSUPPORTED); q.trackMask = 0;
    SeTlSetSupport(SE_TL_TRACKS_DEFINED, 0);
    q.requestId = ++gReq; q.mode = 2; CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_UNSUPPORTED); q.mode = 1;
    CHECK_EQ(SeTlBegin(SE_TL_MAX_CONN, &q, &id), SE_TL_RES_NO_SLOT);
    CHECK_EQ(State(0), SE_TL_STATE_IDLE);
    SeTlGetStatus(0, &st);
    CHECK_EQ(st.lastRequestId, gReq); CHECK_EQ(st.lastResult, SE_TL_RES_UNSUPPORTED); CHECK_EQ(st.captureId, 0);
    CHECK_EQ(st.supportedTriggers, 1); CHECK_EQ(st.supportedTracks, SE_TL_TRACKS_DEFINED); CHECK_EQ(st.maxChunk, SE_TL_CHUNK_MAX);

    /* Idle -> Armed, and a repeated Begin returns the first result with no second effect */
    q.requestId = ++gReq;
    CHECK_EQ(SeTlBegin(0, &q, &id), SE_TL_RES_OK);
    CHECK_EQ(SeTlBegin(0, &q, &again), SE_TL_RES_OK); CHECK_EQ(again, id);
    /* any but Idle: Begin from anyone is Busy; other connections keep working and see who owns it */
    CHECK_EQ(Begin(1, 1, 0, 1, &id2), SE_TL_RES_BUSY); CHECK_EQ(id2, 0);
    CHECK_EQ(Begin(0, 1, 0, 1, &id2), SE_TL_RES_BUSY);
    SeTlGetStatus(1, &st); CHECK_EQ(st.state, SE_TL_STATE_ARMED); CHECK_EQ(st.captureId, id); CHECK_EQ(st.flags, 0); CHECK_EQ(st.lastResult, SE_TL_RES_BUSY);
    SeTlGetStatus(0, &st); CHECK_EQ(st.flags, SE_TL_STATUS_F_OWNER);
    /* ops naming another capture, or from a connection that does not own it */
    CHECK_EQ(SeTlStop(0, ++gReq, id + 1), SE_TL_RES_WRONG_CAPTURE);
    CHECK_EQ(SeTlCancel(1, ++gReq, id), SE_TL_RES_NOT_OWNER);
    CHECK_EQ(SeTlRelease(0, ++gReq, id), SE_TL_RES_NOT_READY);
    SeTlRead(0, id, 0, 100, buf, &c); CHECK_EQ(c.result, SE_TL_RES_NOT_READY); CHECK_EQ(c.length, 0);   /* before Ready */
    CHECK_EQ(State(0), SE_TL_STATE_ARMED);

    /* Armed -> Recording -> Ready */
    FrameBegin(); CHECK_EQ(State(0), SE_TL_STATE_RECORDING);
    Vblank(1, 1); Vblank(2, 0);
    SeTlRead(0, id, 0, 100, buf, &c); CHECK_EQ(c.result, SE_TL_RES_NOT_READY);
    FrameClose(500); CHECK_EQ(State(0), SE_TL_STATE_READY);
    SeTlGetStatus(0, &st); CHECK_EQ(st.totalLen, 128 + 64 + 96);
    /* Read: offset 0, the last byte, the end, past the end, wrong capture, not the owner, a huge maxLen */
    SeTlRead(0, id, 0, 16, buf, &c); CHECK_EQ(c.result, 0); CHECK_EQ(c.length, 16); CHECK_EQ(c.totalLen, 288); CHECK(memcmp(buf, "SETL", 4) == 0);
    SeTlRead(0, id, 287, 16, buf, &c); CHECK_EQ(c.result, 0); CHECK_EQ(c.length, 1); CHECK_EQ(c.offset, 287);
    SeTlRead(0, id, 288, 16, buf, &c); CHECK_EQ(c.result, 0); CHECK_EQ(c.length, 0);
    SeTlRead(0, id, 289, 16, buf, &c); CHECK_EQ(c.result, SE_TL_RES_BAD_REQUEST); CHECK_EQ(c.length, 0);
    SeTlRead(0, id + 1, 0, 16, buf, &c); CHECK_EQ(c.result, SE_TL_RES_WRONG_CAPTURE); CHECK_EQ(c.captureId, id + 1);
    SeTlRead(1, id, 0, 16, buf, &c); CHECK_EQ(c.result, SE_TL_RES_NOT_OWNER);
    SeTlRead(0, id, 0, 0xFFFFFFFFu, buf, &c); CHECK_EQ(c.result, 0); CHECK_EQ(c.length, 288);
    SeTlRead(SE_TL_MAX_CONN, id, 0, 16, buf, &c); CHECK_EQ(c.result, SE_TL_RES_NO_SLOT);
    /* Ready is kept until released, whatever the emulator does */
    FrameBegin(); FrameClose(500); SeTlEmuHaltGate(); SeTlEmuStateLoaded(0);
    CHECK_EQ(State(0), SE_TL_STATE_READY);
    CHECK_EQ(SeTlCancel(1, ++gReq, id), SE_TL_RES_NOT_OWNER);

    /* Ready -> Cancelling by Release; the storage is not reusable until the emulate thread acknowledges */
    { const unsigned int rel = ++gReq;
      CHECK_EQ(SeTlRelease(0, rel, id), SE_TL_RES_OK);
      CHECK_EQ(SeTlRelease(0, rel, id), SE_TL_RES_OK); }        /* the same request again: same answer, nothing more */
    SeTlGetStatus(1, &st); CHECK_EQ(st.state, SE_TL_STATE_CANCELLING); CHECK_EQ(st.flags, SE_TL_STATUS_F_RETRY); CHECK_EQ(st.captureId, 0);
    CHECK_EQ(Begin(1, 1, 0, 1, &id2), SE_TL_RES_BUSY);          /* Begin against an unacknowledged generation */
    SeTlRead(0, id, 0, 16, buf, &c); CHECK_EQ(c.result, SE_TL_RES_WRONG_CAPTURE);
    CHECK_EQ(SeTlCancel(0, ++gReq, id), SE_TL_RES_WRONG_CAPTURE);   /* a late cancel from the old owner */
    SeTlEmuHaltGate();                                           /* acknowledged while halted */
    CHECK_EQ(State(1), SE_TL_STATE_IDLE);
    CHECK_EQ(Begin(1, 2, 0, 1, &id2), SE_TL_RES_OK); CHECK(id2 != id && id2 != 0);

    /* Recording -> Cancelling by Cancel; the old owner's late cancel cannot touch the next capture */
    FrameBegin(); Vblank(1, 1);
    CHECK_EQ(SeTlCancel(1, ++gReq, id2), SE_TL_RES_OK);
    CHECK_EQ(State(1), SE_TL_STATE_CANCELLING);
    CHECK_EQ(SeTlActive, 1);                                     /* the emulate thread has not seen it yet */
    Vblank(2, 0);                                                /* and may still be writing */
    FrameClose(500);
    CHECK_EQ(State(1), SE_TL_STATE_IDLE); CHECK_EQ(SeTlActive, 0);
    CHECK_EQ(Begin(2, 1, 0, 1, &id), SE_TL_RES_OK);
    CHECK_EQ(SeTlCancel(1, ++gReq, id2), SE_TL_RES_WRONG_CAPTURE);
    CHECK_EQ(State(2), SE_TL_STATE_ARMED);

    /* Armed -> Cancelling by the owner's disconnect; a passive peer's disconnect changes nothing */
    SeTlDisconnect(1); CHECK_EQ(State(2), SE_TL_STATE_ARMED);
    SeTlDisconnect(2); CHECK_EQ(State(0), SE_TL_STATE_CANCELLING);
    FrameBegin(); CHECK_EQ(State(0), SE_TL_STATE_IDLE); CHECK_EQ(SeTlActive, 0);
    SeTlGetStatus(2, &st); CHECK_EQ(st.lastRequestId, 0); CHECK_EQ(st.lastResult, 0);   /* a reconnect starts clean */

    /* a cancel that arrives while the capture is being sealed wins: nothing becomes Ready */
    CHECK_EQ(Begin(3, 1, 0, 1, &id), SE_TL_RES_OK);
    FrameBegin();
    CHECK_EQ(SeTlCancel(3, ++gReq, id), SE_TL_RES_OK);
    FrameClose(500);
    CHECK_EQ(State(3), SE_TL_STATE_IDLE);

    /* Finalizing -> Cancelling: the owner cancels while the emulate thread is sealing (here, from the
     * callback the recorder makes mid-seal). The sealed result must not be published over the cancellation. */
    CHECK_EQ(Begin(3, 1, 0, 1, &id), SE_TL_RES_OK);
    gCancelConn = 3; gCancelId = id; gSawFinalizing = 0;
    SeTlSetCallbacks(0, CancelMidSeal);
    FrameBegin(); Vblank(1, 1); FrameClose(500);
    CHECK_EQ(gSawFinalizing, 1);
    CHECK_EQ(State(3), SE_TL_STATE_CANCELLING);
    SeTlRead(3, id, 0, 16, buf, &c); CHECK_EQ(c.result, SE_TL_RES_WRONG_CAPTURE);
    SeTlEmuHaltGate(); CHECK_EQ(State(3), SE_TL_STATE_IDLE);
    SeTlSetCallbacks(0, 0);

    /* Ready -> Cancelling by the owner's disconnect */
    CHECK_EQ(Begin(3, 1, 0, 1, &id), SE_TL_RES_OK);
    FrameBegin(); FrameClose(500); CHECK_EQ(State(3), SE_TL_STATE_READY);
    SeTlDisconnect(3); CHECK_EQ(State(0), SE_TL_STATE_CANCELLING);
    SeTlEmuHaltGate(); CHECK_EQ(State(0), SE_TL_STATE_IDLE);
}

int main(void)
{
    Layouts();
    ExactFrames();
    OpenAcross();
    Spans();
    Capacity();
    Functions();
    Interruptions();
    Lifecycle();
    SeTlResetAll();
    free(gBlob);
    if (gFailures) { fprintf(stderr, "%d check(s) failed\n", gFailures); return 1; }
    printf("timeline recorder: all checks passed\n");
    return 0;
}
