// SeTimeline.h compiled as C++14: the same constants and the same bytes as the C translation unit.
#include "SeTimeline.h"

static_assert(SE_TL_HEADER_LEN == 128 && SE_TL_FRAME_DESC_LEN == 64 && SE_TL_RECORD_BASE_LEN == 48, "blob sizes");
static_assert(SE_TL_STATUS_LEN == 72 && SE_TL_CHUNK_HEADER_LEN == 36, "transport sizes");
static_assert(SE_TL_CONTROL_RESERVE == 25728, "control reserve");
static_assert(SE_TL_EXT_BYTES(12) == 16 && SE_TL_EXT_BYTES(16) == 24 && SE_TL_EXT_BYTES(8) == 16, "extension units");

extern "C" unsigned int SeTlCxxRecord(unsigned char* out)
{
    SeTlRecord r = {};
    r.kind = SE_TL_KIND_VDP1_DRAW; r.track = SE_TL_TRACK_VDP1; r.producer = SE_TL_TRACK_VDP1;
    r.precision = SE_TL_PRECISION(SE_TL_PREC_EXACT, SE_TL_PREC_EMULATED); r.extUnits = 2;
    r.flags = 0; r.ordinal = 7; r.frameIndex = 1; r.startTick = 0x1122334455LL; r.endTick = 0x1122334499LL;
    r.spanId = 9; r.parentId = 0; r.addr = 0; r.arg = 0x010101;
    SeTlWriteRecord(out, &r);
    return SE_TL_RECORD_BASE_LEN + SeTlExtVdp1Work(out + SE_TL_RECORD_BASE_LEN, 2, 772);
}
