#ifndef PS2_VU1_NATIVE_H
#define PS2_VU1_NATIVE_H

#include "runtime/ps2_vu1.h"

#include <xmmintrin.h>
#include <emmintrin.h>
#include <smmintrin.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#if defined(_MSC_VER)
#define VU1N_INLINE __forceinline
#define VU1N_NOINLINE __declspec(noinline)
#else
#define VU1N_INLINE inline __attribute__((always_inline))
#define VU1N_NOINLINE __attribute__((noinline))
#endif

constexpr uint32_t kNativeMaxDepth = 4096u;

namespace vu_fpmode
{
    constexpr uint64_t kRoundMask = 0x6000u;
    constexpr uint64_t kRoundZero = 0x6000u;
    constexpr uint64_t kFlushZero = 0x8040u;

    VU1N_INLINE uint64_t get() { return static_cast<uint64_t>(_mm_getcsr()); }
    VU1N_INLINE void set(uint64_t mode) { _mm_setcsr(static_cast<unsigned int>(mode)); }
}

namespace vu1op
{
    inline bool enabled() { return false; }
}

struct VU1StepContext
{
    uint8_t *vuCode = nullptr;
    uint32_t codeSize = 0;
    uint8_t *vuData = nullptr;
    uint32_t dataSize = 0;
    GS *gs = nullptr;
    PS2Memory *memory = nullptr;
    uint64_t budgetEnd = 0;
    bool logStep = false;
};

struct VU1TailDesc
{
    uint8_t macCount = 0;
    uint8_t clipCount = 0;
    uint8_t macPair[3]{};
    uint8_t macMask[3]{};
    uint8_t clipPair[3]{};
};

struct alignas(16) VU1FlagTail
{
    const VU1TailDesc *desc = nullptr;
    const uint8_t *cyc = nullptr;
    uint64_t start = 0;
    __m128 q[4]{};
    uint32_t c[4]{};
};

// Keep layout strictly synchronized with emitRingPush() in ps2_vu1_x64.inl:
//   slots 0..3: ring entries, slot 4: most recently evicted entry.
struct alignas(16) VU1FlagRing
{
    __m128 raw[5]{};
    uint32_t value[5]{};
    uint32_t mask[5]{};
    VU1FlagTail *tail[5]{};
    uint64_t issue[5]{};
    uint32_t next = 0;
};

struct VU1NativeLanes
{
    uint64_t req[2]{};
    uint64_t gen[2]{};
    uint64_t keep[2]{};
};

struct VU1NativeCtx
{
    VU1State *s = nullptr;
    uint8_t *data = nullptr;
    VU1Interpreter *vu = nullptr;
    void *context = nullptr;
    uint32_t mask = 0;
    uint32_t pc = 0;
    uint32_t cycId = 0;
    uint32_t depth = 0;
    bool chain = false;
    uint64_t start = 0;
    const uint8_t *cyc = nullptr;
    VU1FlagRing *macRing = nullptr;
    VU1FlagRing *clipRing = nullptr;
    VU1FlagTail *tail = nullptr;
    void *slot = nullptr;
    uint64_t known0 = 0xFu;
    uint64_t known1 = 0u;
    uint64_t blocks = 0u;
    uint64_t pairs = 0u;
};

constexpr uint32_t kVu1nEnded = 0x80000000u;
constexpr uint32_t kVu1nBail = 0x40000000u;
constexpr uint32_t kVu1nDone = 0x20000000u;

using VU1NativeFn = uint32_t (*)(VU1NativeCtx &);

void vu1nRegisterBlock(uint64_t key, VU1NativeFn fn, uint32_t pairs, const VU1TailDesc *tail);
void vu1nRegisterBlock(uint64_t key, VU1NativeFn fn, uint32_t pairs, const VU1TailDesc *tail, const VU1NativeLanes *lanes);

struct VU1Interpreter::NativeState
{
    uint64_t generation = ~0ull;
    uint64_t exitCycle = 0;
    uint64_t arraysReadyBy = 0;
    uint64_t nextCommitCycle = ~0ull;
    uint8_t code[16384]{};
    bool codeValid = false;

    struct BlockTiming
    {
        struct Variant
        {
            uint32_t id = 0;
            std::vector<uint8_t> cyc;
        };
        std::vector<VU1Interpreter::DecodedInstructionPair> dec;
        std::unordered_map<uint64_t, Variant> variants;
        std::vector<uint8_t> scalarPairs;
        uint32_t scalarRead = 0;
        uint32_t nextVariantId = 1u;
        bool readsEntryFlags = false;
    };
    std::unordered_map<uint64_t, BlockTiming> timings;

    static constexpr uint32_t maxLat = 16u;

    struct alignas(64) Slot
    {
        VU1NativeFn fn = nullptr;
        const uint8_t *idle = nullptr;
        BlockTiming *bt = nullptr;
        const VU1TailDesc *tail = nullptr;
        uint64_t laneReq[2]{};
        uint16_t pairs = 0;
        uint16_t idleEnd = 0;
        bool known = false;
        bool readsEntryFlags = false;
        bool memoable = false;
        bool fastSelf = false;
        uint8_t scalarCount = 0;
        struct Scalar
        {
            uint8_t pair = 0;
            uint8_t latency = 0;
            bool fdiv = false;
        } scalar[2]{};

        alignas(64) const BlockTiming *memoPred = nullptr;
        const uint8_t *memoCyc = nullptr;
        uint32_t memoPredId = 0;
        uint32_t memoId = 0;
        uint64_t laneGen[2]{};
        uint64_t laneKeep[2]{};
    };
    static_assert(sizeof(Slot) == 128);

    static constexpr uint8_t kScalarMany = 0xFFu;
    Slot slots[2048]{};

    static constexpr size_t kHist = 16u;
    struct Hist
    {
        BlockTiming *bt = nullptr;
        const uint8_t *cyc = nullptr;
        uint32_t cycId = 0;
        uint64_t start = 0;
        uint64_t end = 0;
        VU1FlagTail tail{};
    };
    Hist hist[kHist]{};
    uint32_t histNext = 0;
    uint32_t histCount = 0;

    VU1FlagRing macRing{};
    VU1FlagRing clipRing{};
    bool flagsInRings = false;
    bool fastMode = false;
    bool progReadsMac = true;
    bool progHasTightClip = true;

    bool enabled = []()
    {
        const char *bv = std::getenv("BASARA_VU1_X64");
        const char *gv = std::getenv("GOW_VU1N_X64");
        return bv ? (bv[0] && bv[0] != '0') : !(gv && gv[0] == '0');
    }();
    bool chain = []()
    {
        const char *v = std::getenv("GOW_VU1N_CHAIN");
        return v ? v[0] != '0' : true;
    }();
    bool diag = std::getenv("GOW_VU1N_DIAG") != nullptr || std::getenv("BASARA_VU1_DIAG") != nullptr;

    unsigned long long nativePairs = 0;
    unsigned long long nativeBlocks = 0;
    unsigned long long missBlocks = 0;
    unsigned long long nativeRuns = 0;
    unsigned long long codeChanges = 0;
    unsigned long long slotSetups = 0;
    unsigned long long laneChecks = 0;
    unsigned long long laneFails = 0;
    unsigned long long selfBlocks = 0;
    unsigned long long selfPairs = 0;
    std::unordered_map<uint32_t, unsigned> missPcs;
    std::unordered_map<uint32_t, unsigned> missHits;
};

struct VU1NativeEdgeOffsets
{
    uint32_t ctxVu, ctxChain, ctxContext, ctxDepth, ctxKnown0, ctxKnown1, ctxSlot, ctxCyc, ctxCycId, ctxStart, ctxPc,
        ctxBlocks, ctxPairs, ctxTail;
    uint32_t vuCycle, vuNextCommit, vuStop, vuNative;
    uint32_t statePc, scBudgetEnd, scCodeSize;
    uint32_t nsSlots, nsHist, nsHistNext, nsHistCount, nsLaneChecks;
    uint32_t slFn, slIdle, slBt, slTail, slLaneReq, slLaneGen, slLaneKeep, slPairs, slIdleEnd, slKnown, slReadsEntryFlags,
        slScalarCount;
    uint32_t histSize, histMask, hBt, hCyc, hCycId, hStart, hEnd, hTail, tDesc, tCyc, tStart;
    uint32_t maxDepth;
};

struct VU1NativeAccess
{
    static uint32_t macAt(VU1NativeCtx &n, uint8_t cycOff);
    static uint32_t clipAt(VU1NativeCtx &n, uint8_t cycOff);
    static uint32_t clipChain(VU1NativeCtx &n);
    static void pushMacRaw(VU1NativeCtx &n, uint8_t cycOff, __m128 q, uint32_t m, VU1FlagTail *tail);
    static void pushClip(VU1NativeCtx &n, uint8_t cycOff, uint32_t clip);
    static void pushClipTail(VU1NativeCtx &n, uint8_t cycOff, uint32_t clip, VU1FlagTail *tail);

    static void scalarStart(VU1Interpreter &vu, uint64_t issue, uint32_t latency, bool fdiv);
    static void commitDue(VU1Interpreter &vu);
    static const uint8_t *blockTiming(VU1Interpreter &vu, VU1Interpreter::NativeState::Slot &sl, uint32_t &cycId);
    static void finishBlockTiming(VU1Interpreter &vu, const VU1Interpreter::NativeState::Slot &sl, const uint8_t *cyc,
                                  uint32_t cycId, uint64_t start);
    static void codeChanged(VU1Interpreter::NativeState &ns, const uint8_t *code, uint32_t codeSize = 16384u);
    static VU1Interpreter::NativeState::Slot &slotFor(VU1Interpreter &vu, const uint8_t *code, uint32_t codeSize, uint32_t pc);
    static void importFlags(VU1Interpreter &vu);
    static void exportFlags(VU1Interpreter &vu, bool programEnded);
    static void syncInflight(VU1Interpreter &vu);
    static void initBlockTiming(VU1Interpreter &vu, VU1Interpreter::NativeState::BlockTiming &bt,
                                const uint8_t *code, uint32_t pc, uint32_t count, std::vector<uint8_t> &idleOut,
                                uint32_t codeSize = 16384u);

    static VU1Interpreter::NativeState::Slot *chain(VU1NativeCtx &n, uint32_t next);
    static VU1NativeFn chainFn(VU1NativeCtx &n, uint32_t next);
    static const VU1NativeEdgeOffsets &edgeOffsets();

    static void callLower(VU1NativeCtx &n, uint32_t pc, uint32_t lower, uint32_t upper);
    static void callUpper(VU1NativeCtx &n, uint32_t pc, uint32_t upper);
    static void xgkick(VU1NativeCtx &n, uint32_t qwordAddress);
};

// The VU arithmetic must not be reassociated, contracted, or assumed finite (runtime defaults to /fp:fast).
#if defined(_MSC_VER)
#pragma float_control(precise, on, push)
#endif

namespace vu1n
{
    constexpr int kRev4[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
    constexpr uint32_t kSignMask = 0x80000000u;
    constexpr uint32_t kAbsMask = 0x7FFFFFFFu;
    constexpr uint32_t kExpMask = 0x7F800000u;
    constexpr uint32_t kFloatMaxBits = 0x7F7FFFFFu;
    constexpr uint32_t kFloatMaxMinus1 = 0x7F7FFFFEu;
    constexpr int32_t kIntMax = 0x7FFFFFFF;
    constexpr float kIntOverflowFloat = 2147483648.0f;
    constexpr uint32_t kClipHistory = 0xFFFFFFu;

    VU1N_INLINE __m128 ld(const VU1State &s, int r) { return _mm_loadu_ps(s.vf[r]); }

    VU1N_INLINE __m128 nrm(__m128 v)
    {
        const __m128i b = _mm_castps_si128(v);
        const __m128i mag = _mm_min_epu32(_mm_and_si128(b, _mm_set1_epi32(static_cast<int>(kAbsMask))),
                                          _mm_set1_epi32(static_cast<int>(kFloatMaxBits)));
        return _mm_castsi128_ps(_mm_or_si128(mag, _mm_and_si128(b, _mm_set1_epi32(static_cast<int>(kSignMask)))));
    }

    VU1N_INLINE __m128 ldn(const VU1State &s, int r) { return nrm(_mm_loadu_ps(s.vf[r])); }

    VU1N_INLINE bool lanesClean(const VU1State &s, uint64_t need0, uint64_t need1)
    {
        const __m128i expMask = _mm_set1_epi32(static_cast<int>(kExpMask));
        for (int half = 0; half < 2; ++half)
        {
            for (uint64_t need = half ? need1 : need0; need != 0u;)
            {
                const int bit = std::countr_zero(need);
                const int base = bit & ~3;
                const int lanesWanted = static_cast<int>((need >> base) & 0xFu);
                const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i *>(s.vf[half * 16 + base / 4]));
                if (_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(b, expMask), expMask))) & lanesWanted)
                    return false;
                need &= ~(0xFull << base);
            }
        }
        return true;
    }

    VU1N_INLINE __m128 ldAcc(const VU1State &s) { return _mm_loadu_ps(s.acc); }

    template <int M>
    VU1N_INLINE void stf(float *p, __m128 v)
    {
        if constexpr (M == 15)
            _mm_storeu_ps(p, v);
        else if constexpr (M != 0)
            _mm_storeu_ps(p, _mm_blend_ps(_mm_loadu_ps(p), v, M));
    }

    template <int M>
    VU1N_INLINE void accw(__m128 &a, __m128 v)
    {
        if constexpr (M == 15)
            a = v;
        else if constexpr (M != 0)
            a = _mm_blend_ps(a, v, M);
    }

    VU1N_INLINE void stAcc(VU1State &s, __m128 v) { _mm_storeu_ps(s.acc, v); }

    template <int C>
    VU1N_INLINE __m128 bc(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(C, C, C, C)); }

    VU1N_INLINE __m128 clampv(__m128 r)
    {
        return _mm_min_ps(_mm_max_ps(r, _mm_set1_ps(-FLT_MAX)), _mm_set1_ps(FLT_MAX));
    }

    VU1N_INLINE uint32_t macBits(__m128 r, uint32_t m)
    {
        const __m128i b = _mm_castps_si128(r);
        const __m128i abs = _mm_and_si128(b, _mm_set1_epi32(static_cast<int>(kAbsMask)));
        const int z = _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(abs, _mm_setzero_si128()))) & static_cast<int>(m);
        const int sg = _mm_movemask_ps(r) & static_cast<int>(m);
        const __m128i big = _mm_cmpeq_epi32(abs, _mm_set1_epi32(static_cast<int>(kFloatMaxBits)));
        const int o = _mm_movemask_ps(_mm_castsi128_ps(_mm_or_si128(
                          _mm_cmpeq_epi32(_mm_and_si128(b, _mm_set1_epi32(static_cast<int>(kExpMask))),
                                          _mm_set1_epi32(static_cast<int>(kExpMask))),
                          big))) &
                      static_cast<int>(m);
        return static_cast<uint32_t>(kRev4[z] | (kRev4[sg] << 4) | (kRev4[o] << 12));
    }

    inline uint32_t macValRt(__m128 r, uint32_t m) { return macBits(r, m); }

    template <int M>
    VU1N_INLINE uint32_t macVal(__m128 r) { return macBits(r, static_cast<uint32_t>(M)); }

    template <bool Sub>
    VU1N_NOINLINE __m128 maddWide(__m128 acc, __m128 a, __m128 b)
    {
        alignas(16) float accf[4], af[4], bf[4], out[4];
        _mm_store_ps(accf, acc);
        _mm_store_ps(af, a);
        _mm_store_ps(bf, b);
        for (int c = 0; c < 4; ++c)
        {
            const double p = static_cast<double>(af[c]) * static_cast<double>(bf[c]);
            const double r = Sub ? (static_cast<double>(accf[c]) - p) : (static_cast<double>(accf[c]) + p);
            out[c] = static_cast<float>(r);
        }
        return _mm_load_ps(out);
    }

    template <bool Sub>
    VU1N_INLINE __m128 madd(__m128 acc, __m128 a, __m128 b)
    {
        const __m128 p = _mm_mul_ps(a, b);
        const __m128 r = Sub ? _mm_sub_ps(acc, p) : _mm_add_ps(acc, p);
        const __m128i lim = _mm_set1_epi32(static_cast<int>(kFloatMaxMinus1));
        const __m128i hot = _mm_or_si128(_mm_cmpgt_epi32(_mm_and_si128(_mm_castps_si128(p), _mm_set1_epi32(static_cast<int>(kAbsMask))), lim),
                                         _mm_cmpgt_epi32(_mm_and_si128(_mm_castps_si128(r), _mm_set1_epi32(static_cast<int>(kAbsMask))), lim));
        if (_mm_movemask_epi8(hot) == 0)
            return r;
        return maddWide<Sub>(acc, a, b);
    }

    template <bool Sub>
    VU1N_INLINE __m128 maddc(__m128 acc, __m128 a, __m128 b)
    {
        return clampv(madd<Sub>(acc, a, b));
    }

    VU1N_INLINE uint32_t clipBits(const float *v, float w, uint32_t prev)
    {
        uint32_t f = 0;
        if (v[0] > w) f |= 0x01u;
        if (v[0] < -w) f |= 0x02u;
        if (v[1] > w) f |= 0x04u;
        if (v[1] < -w) f |= 0x08u;
        if (v[2] > w) f |= 0x10u;
        if (v[2] < -w) f |= 0x20u;
        return ((prev << 6) | f) & kClipHistory;
    }

    VU1N_INLINE uint32_t clipVal(const VU1State &s, int fs, int ft, uint32_t prev)
    {
        alignas(16) float v[4], t[4];
        _mm_store_ps(v, ldn(s, fs));
        _mm_store_ps(t, ldn(s, ft));
        return clipBits(v, std::fabs(t[3]), prev);
    }

    template <int Shift, int M>
    VU1N_INLINE void itof(VU1State &s, int fs, int ft)
    {
        if constexpr (M == 0)
            return;
        const __m128i iv = _mm_loadu_si128(reinterpret_cast<const __m128i *>(s.vf[fs]));
        __m128 fv = _mm_cvtepi32_ps(iv);
        if constexpr (Shift == 4)
            fv = _mm_mul_ps(fv, _mm_set1_ps(1.0f / 16.0f));
        else if constexpr (Shift == 12)
            fv = _mm_mul_ps(fv, _mm_set1_ps(1.0f / 4096.0f));
        else if constexpr (Shift == 15)
            fv = _mm_mul_ps(fv, _mm_set1_ps(1.0f / 32768.0f));
        stf<M>(s.vf[ft], fv);
    }

    template <int Shift, int M>
    VU1N_INLINE void ftoi(VU1State &s, int fs, int ft)
    {
        if constexpr (M == 0)
            return;
        constexpr float scale = Shift == 0 ? 1.0f : Shift == 4 ? 16.0f : Shift == 12 ? 4096.0f : 32768.0f;
        __m128 v = _mm_mul_ps(clampv(ldn(s, fs)), _mm_set1_ps(scale));
        const __m128 big = _mm_cmpge_ps(v, _mm_set1_ps(kIntOverflowFloat));
        __m128i i = _mm_cvttps_epi32(v);
        i = _mm_castps_si128(_mm_blendv_ps(_mm_castsi128_ps(i), _mm_castsi128_ps(_mm_set1_epi32(kIntMax)), big));
        stf<M>(s.vf[ft], _mm_castsi128_ps(i));
    }

    template <int M>
    VU1N_INLINE void absOp(VU1State &s, int fs, int ft)
    {
        stf<M>(s.vf[ft], _mm_and_ps(ldn(s, fs), _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(kAbsMask)))));
    }

    VU1N_INLINE float qSanitize(float x)
    {
        uint32_t b = 0;
        std::memcpy(&b, &x, 4);
        const uint32_t e = (b >> 23) & 0xFFu;
        if (e == 0u)
            b &= kSignMask;
        else if (e == 255u)
            b = (b & kSignMask) | kFloatMaxBits;
        std::memcpy(&x, &b, 4);
        return x;
    }

    VU1N_INLINE float qnorm(float x) { return qSanitize(x); }
    VU1N_INLINE float qfinish(float x) { return qSanitize(x); }

    VU1N_INLINE void divOp(VU1State &s, int fs, int fsf, int ft, int ftf)
    {
        const float num = qnorm(s.vf[fs][fsf]);
        const float den = qnorm(s.vf[ft][ftf]);
        if (den == 0.0f)
        {
            const uint32_t sn = std::bit_cast<uint32_t>(num) & kSignMask;
            const uint32_t sd = std::bit_cast<uint32_t>(den) & kSignMask;
            s.q = std::bit_cast<float>((sn ^ sd) | kFloatMaxBits);
        }
        else
        {
            s.q = qfinish(num / den);
        }
    }

    VU1N_INLINE void sqrtOp(VU1State &s, int ft, int ftf)
    {
        const float x = std::fabs(qnorm(s.vf[ft][ftf]));
        s.q = qfinish(std::sqrt(x));
    }

    VU1N_INLINE void rsqrtOp(VU1State &s, int fs, int fsf, int ft, int ftf)
    {
        const float num = qnorm(s.vf[fs][fsf]);
        const float den = std::sqrt(std::fabs(qnorm(s.vf[ft][ftf])));
        if (den == 0.0f)
        {
            const uint32_t sn = std::bit_cast<uint32_t>(num) & kSignMask;
            s.q = std::bit_cast<float>(sn | kFloatMaxBits);
        }
        else
        {
            s.q = qfinish(num / den);
        }
    }

    VU1N_INLINE int32_t sx16(int32_t v)
    {
        return static_cast<int32_t>(static_cast<int16_t>(v & 0xFFFF));
    }

    VU1N_INLINE void viSet(VU1State &s, uint32_t reg, int32_t val)
    {
        if (reg != 0u)
            s.vi[reg] = sx16(val);
    }

    VU1N_INLINE uint32_t qaddr(const VU1NativeCtx &n, int32_t qw)
    {
        return (static_cast<uint32_t>(qw) * 16u) & n.mask;
    }

    VU1N_INLINE __m128 ldq(const VU1NativeCtx &n, uint32_t byteOffset)
    {
        return _mm_loadu_ps(reinterpret_cast<const float *>(n.data + byteOffset));
    }

    VU1N_INLINE int32_t ldWord(const VU1NativeCtx &n, uint32_t byteOffset, uint32_t comp)
    {
        int32_t w = 0;
        std::memcpy(&w, n.data + byteOffset + comp * 4u, sizeof(w));
        return sx16(w);
    }

    VU1N_INLINE void stWords(VU1NativeCtx &n, uint32_t byteOffset, int32_t value, uint32_t dest)
    {
        const uint32_t v = static_cast<uint32_t>(static_cast<uint16_t>(value));
        for (uint32_t c = 0; c < 4u; ++c)
        {
            if (dest & (8u >> c))
                std::memcpy(n.data + byteOffset + c * 4u, &v, sizeof(v));
        }
    }

    VU1N_INLINE int32_t compBits(const VU1State &s, uint32_t fs, uint32_t fsf)
    {
        int32_t bits = 0;
        std::memcpy(&bits, &s.vf[fs][fsf], sizeof(bits));
        return sx16(bits);
    }

    VU1N_INLINE __m128 fromInt(int32_t v)
    {
        return _mm_castsi128_ps(_mm_set1_epi32(v));
    }

    inline uint64_t blockKey(uint32_t pc, const uint32_t *words, uint32_t wordCount)
    {
        uint64_t h = 14695981039346656037ull;
        auto mix32 = [&](uint32_t w)
        {
            for (int k = 0; k < 4; ++k)
            {
                h ^= (w >> (k * 8)) & 0xFFu;
                h *= 1099511628211ull;
            }
        };
        mix32(pc);
        for (uint32_t i = 0; i < wordCount; ++i)
            mix32(words[i]);
        return h;
    }
}

#if defined(_MSC_VER)
#pragma float_control(pop)
#endif

#endif
