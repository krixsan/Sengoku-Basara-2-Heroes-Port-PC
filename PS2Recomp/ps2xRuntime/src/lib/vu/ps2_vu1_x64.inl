// gow-native-pc: in-process x86-64 JIT for VU1 blocks (included by ps2_vu1_native.inl). Opt-in: GOW_VU1N_X64=1.
//
// A VU1 block the game reaches without native code (no build-time block, no background-compiled module) is translated
// at its first slot setup, in microseconds, without a compiler, Python or files, and registered like the build's blocks.
//
// Translation (vu1x::translate) is a line-by-line port of tools/vu1/vu1n_gen.py gen_block(): the same structural checks
// (unsupported shapes fall back to the exact engine), the same order of lower/upper ops, the same flag model (MAC / clip
// writers visible after kFmacLatency on the exact engine's issue cycles n.cyc, flush at D/T exits, tail records and
// ring pushes at the block end), the same clean-operand choice between ld and ldn, the same VI backups for branches in a
// delay slot. Every C++ statement the generator would write becomes one statement here (Stmt): a helper function that
// runs exactly that statement with the same vu1n:: helpers (the reference, bit-identical by construction), and, with the
// inline tier on (default; GOW_VU1X_INLINE=0 runs the helpers), x86 code for it (see "inline tier": every statement but
// the exact-engine call-outs, XGKICK, flag reads that can reach an earlier block's flags and the rare path of an enabled
// D/T exit / an overflowing MADD).
//
// Speed (docs/research/vu1-x64-jit.md, tests/vu1_bench.cpp): the inline tier keeps nrm() results of a register for its
// later reads in the block (frame.nv), stores MAC results only when read later, uses AVX three-operand forms when the
// CPU has AVX (GOW_VU1X_AVX=0: SSE4.1 only; same bits), and compiles each block for the VF lanes clean in the state it
// is first run with (speculation, GOW_VU1X_SPECULATE=0 off: the runtime checks those lanes on every entry, a failed
// check recompiles the block without the assumption, despeculate()). Blocks jump to a JIT successor past its prologue,
// keeping frame and registers (one reserved code range, see CodeArena).
//
// Code: System V (Linux) and Windows x64 calling conventions; rbx = VU1NativeCtx *, rbp = constant table, r12 = the
// frame (temporaries: unclamped FMAC results, MAC / clip values, VI backups, cached nrm() values), r13 = the next pc,
// r14 = VU1State *, r15 = VU data. xmm0-xmm5 are the scratch registers; with GOW_VU1_ACC_REG=1 (patch 78, off by default)
// xmm15 holds the accumulator for the whole chain (the prologue parks the caller's xmm15 in the frame). Code
// memory: a reserved 1 GB range committed read-write-execute 1 MB at a time, never freed (a block's code stays valid for
// the process lifetime, like the build's). Statement data (operands, flag-source lists) lives next to the block, also
// never freed. GOW_VU1X_DUMP=<dir> writes each block's code (objdump -D -b binary -mi386:x86-64).
//
// Tests: tests/vu1_jit_test.cpp (mode x64: digest must equal the build's compiled-in blocks), tests/vu1_x64_fuzz_test.cpp
// (random programs: x64 JIT digest == background-compiler digest == vu1n_gen.py's code, in every mode above;
// GOW_FUZZ_SPECIAL=1 with Inf / NaN registers: speculation on == off) and tests/vu1_bench.cpp (speed against the AOT
// code). Docs: docs/research/vu1-x64-jit.md in gow-native-pc.

#if defined(__x86_64__) || defined(_M_X64)
#define VU1X_SUPPORTED 1
#else
#define VU1X_SUPPORTED 0
#endif

// Experimental VU1 switches (all OFF by default, none in the default path). Kept because each one is a measured,
// documented alternative, not because it is expected to ship:
//   GOW_GS_ASYNC_SUBMIT=1  patch 77, submit XGKICK packets through the GS worker's drain queue instead of parsing on
//                          the VU1 thread. Ship deck t=15-45 s: vu_ms +1.5%, fps flat -> not used.
//   GOW_VU1_ACC_REG=1      patch 78, keep VU1State.acc in a GPR/xmm15 for a whole block. Ship deck t=45-60 s:
//                          vu_ms +0.33% -> not used.
//   GOW_VU1_VF_FWD=1       patch 79, x64 JIT store->load forwarding of whole VF writes. vu_ms -0.9% (inside noise) ->
//                          kept off, not in the default path.
// Any of them changes VU1 codegen, so an A/B needs a fresh build and the vu1 verify path (GOW_VU1N_VERIFY=1).

#if VU1X_SUPPORTED
#if !defined(_WIN32)
#include <sys/mman.h>
#endif
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif
#include <cstddef>
#include <bit>
#include <cstdlib>
#include <deque>
#include <initializer_list>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace vu1x
{
    // GOW-Port (patch 60): the fast VU semantics patch 51 compiles into the AOT blocks, applied to the JIT translator: no
    // Inf/NaN operand normalisation and no MADD/MSUB overflow check (plain a * b +/- acc; the clamp field still applies).
    // Read on first use, after main has restored the boot profile (not during static initialisation, see patch 29a).
    inline bool fastMode()
    {
        static const bool fast = []
        {
            if (const char *ex = std::getenv("BASARA_VU1_EXACT"); ex && ex[0] == '1')
                return false;
            if (const char *bv = std::getenv("BASARA_VU1_FAST"); bv && bv[0])
                return bv[0] != '0';
            if (const char *v = std::getenv("GOW_VU1_FAST"); v && v[0])
                return v[0] != '0';
            return true;
        }();
        return fast;
    }

    // GOW-Port (patch 78): keep the accumulator (VU1State.acc) in xmm15 for the whole block instead of loading it for
    // every MADD/MSUB and storing it for every ACC destination (ACC read 47-48% of the pairs, ACC destination 29.7-30.8%,
    // patch 65). Same semantics as tools/vu1/vu1n_gen.py GOW_VU1_ACC_REG: DEST-masked writes blend into the resident
    // value, helpers (exact-engine call-outs) store it before and reload after, and the epilogue stores it. A block entered
    // by the JIT -> JIT jump keeps xmm15 live (the prologue that saved the caller's xmm15 also loaded it), and the epilogue
    // that ends the chain restores it, so the per-block cost is zero; only chain starts/ends touch memory.
    // Windows x64: xmm6-xmm15 are non-volatile, so chainFn and the helpers preserve xmm15. System V: every xmm is
    // caller-saved and chainFn would clobber it, so the switch is forced off there.
    inline bool accReg()
    {
#if defined(_WIN32)
        static const bool on = []
        {
            const char *v = std::getenv("GOW_VU1_ACC_REG");
            return !(v && v[0] == '0');
        }();
        return on;
#else
        return false;
#endif
    }

    // GOW-Port (patch 79): store -> load forwarding. A statement that writes a VF register whole leaves the result in
    // xmm14, and the statements that read that register before anything else writes it take it from xmm14 instead of
    // re-reading the memory the store just wrote (a 16-byte store followed by a 16-byte load the CPU can only forward
    // at 4-5 cycles). Same rule as vu1n_gen.py's per-pair cache (`cache['next']`), so the two producers stay
    // isomorphic: only whole-register writes are kept, any other write to the register (or a helper, which may write
    // any other VF register) drops it. The store itself stays (exits and helpers read the state); the saving is the
    // load, i.e. the store-to-load round trip.
    // xmm14 is non-volatile on Windows x64, so the prologue parks the caller's value and the epilogue that ends the
    // chain restores it; the JIT -> JIT jump into a body keeps it live, and the value is dead at a block's end (the
    // cache is a per-block, compile-time fact).
    inline bool vfFwd()
    {
#if defined(_WIN32)
        static const bool on = []
        {
            const char *v = std::getenv("GOW_VU1_VF_FWD");
            return !(v && v[0] == '0');
        }();
        return on;
#else
        return false;
#endif
    }

    // GOW-Port (patch 88): GOW_VU1_BLOCKCODE=1 inlines the exit/entry bookkeeping of VU1NativeAccess::chain into the block
    // that ends here (see emitBlockCodeEdge): the successor is entered by a direct jump, without the chainFn call and the
    // second indirect jump. The interpreter and the unmodified chain path stay as the fallback; a failed check jumps to the
    // ordinary chainFn sequence, which then does exactly what it does with the switch off. Off by default: the A/B on the
    // ship deck is in the patch header (engine/patches/88-vu1-blockcode.patch).
    // Any of them changes VU1 codegen, so an A/B needs a fresh build and the vu1 verify path (GOW_VU1N_VERIFY=1).
    inline bool blockCode()
    {
        static const bool on = []
        {
            const char *v = std::getenv("GOW_VU1_BLOCKCODE");
            return !(v && v[0] == '0');
        }();
        return on;
    }

    // ------------------------------------------------------------------------------------------------- decode (vu1n_gen.py)
    constexpr uint32_t kFlat = 4u; // FLAT in vu1n_gen.py = VU1Interpreter::kFmacLatency (private there)
    constexpr int kRev4[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};

    enum Kind : uint8_t
    {
        K_NOP, K_ADD, K_SUB, K_MADD, K_MSUB, K_MAX, K_MINI, K_MUL, K_ITOF, K_FTOI, K_ABS, K_CLIP, K_OPMSUB, K_OPMULA, K_OTHER
    };
    enum Src : uint8_t
    {
        S_NONE, S_BC, S_Q, S_I, S_V
    };
    struct UpperOp
    {
        Kind kind = K_OTHER;
        Src src = S_V;
        bool toAcc = false;
        uint8_t bc = 0;    // broadcast lane
        uint8_t shift = 0; // ITOF / FTOI: 0, 4, 12, 15
    };

    inline bool isArith(Kind k) { return k == K_ADD || k == K_SUB || k == K_MADD || k == K_MSUB || k == K_MAX || k == K_MINI || k == K_MUL; }
    inline bool isBranchOp(uint32_t op)
    {
        switch (op)
        {
        case 0x20: case 0x21: case 0x24: case 0x25: case 0x28: case 0x29: case 0x2C: case 0x2D: case 0x2E: case 0x2F:
            return true;
        default:
            return false;
        }
    }
    inline bool isBranch(uint32_t l, uint32_t u) { return !(u >> 31) && isBranchOp(l >> 25); }
    inline int32_t sx(uint32_t v, int bits)
    {
        v &= (1u << bits) - 1u;
        return (v & (1u << (bits - 1))) ? static_cast<int32_t>(v) - (1 << bits) : static_cast<int32_t>(v);
    }

    UpperOp classify(uint32_t u)
    {
        UpperOp r;
        const uint32_t op = u & 0x3Fu;
        auto set = [&](Kind k, Src s, bool acc, uint32_t bc) { r.kind = k, r.src = s, r.toAcc = acc, r.bc = static_cast<uint8_t>(bc); return r; };
        if (op < 0x3C)
        {
            const uint32_t c = op;
            if (c <= 0x03) return set(K_ADD, S_BC, false, c & 3);
            if (c <= 0x07) return set(K_SUB, S_BC, false, c & 3);
            if (c <= 0x0B) return set(K_MADD, S_BC, false, c & 3);
            if (c <= 0x0F) return set(K_MSUB, S_BC, false, c & 3);
            if (c <= 0x13) return set(K_MAX, S_BC, false, c & 3);
            if (c <= 0x17) return set(K_MINI, S_BC, false, c & 3);
            if (c <= 0x1B) return set(K_MUL, S_BC, false, c & 3);
            switch (c)
            {
            case 0x1C: return set(K_MUL, S_Q, false, 0);
            case 0x1D: return set(K_MAX, S_I, false, 0);
            case 0x1E: return set(K_MUL, S_I, false, 0);
            case 0x1F: return set(K_MINI, S_I, false, 0);
            case 0x20: return set(K_ADD, S_Q, false, 0);
            case 0x21: return set(K_MADD, S_Q, false, 0);
            case 0x22: return set(K_ADD, S_I, false, 0);
            case 0x23: return set(K_MADD, S_I, false, 0);
            case 0x24: return set(K_SUB, S_Q, false, 0);
            case 0x25: return set(K_MSUB, S_Q, false, 0);
            case 0x26: return set(K_SUB, S_I, false, 0);
            case 0x27: return set(K_MSUB, S_I, false, 0);
            case 0x28: return set(K_ADD, S_V, false, 0);
            case 0x29: return set(K_MADD, S_V, false, 0);
            case 0x2A: return set(K_MUL, S_V, false, 0);
            case 0x2B: return set(K_MAX, S_V, false, 0);
            case 0x2C: return set(K_SUB, S_V, false, 0);
            case 0x2D: return set(K_MSUB, S_V, false, 0);
            case 0x2E: return set(K_OPMSUB, S_V, false, 0);
            case 0x2F: return set(K_MINI, S_V, false, 0);
            default: return set(K_OTHER, S_V, false, 0);
            }
        }
        const uint32_t sp = (u & 3u) | ((u >> 4) & 0x7Cu);
        if (sp <= 0x03) return set(K_ADD, S_BC, true, sp & 3);
        if (sp <= 0x07) return set(K_SUB, S_BC, true, sp & 3);
        if (sp <= 0x0B) return set(K_MADD, S_BC, true, sp & 3);
        if (sp <= 0x0F) return set(K_MSUB, S_BC, true, sp & 3);
        static const uint8_t kShift[4] = {0, 4, 12, 15};
        if (sp >= 0x10 && sp <= 0x13) { set(K_ITOF, S_NONE, false, 0); r.shift = kShift[sp & 3]; return r; }
        if (sp >= 0x14 && sp <= 0x17) { set(K_FTOI, S_NONE, false, 0); r.shift = kShift[sp & 3]; return r; }
        if (sp >= 0x18 && sp <= 0x1B) return set(K_MUL, S_BC, true, sp & 3);
        if (sp == 0x1D) return set(K_ABS, S_NONE, false, 0);
        if (sp == 0x1F) return set(K_CLIP, S_NONE, false, 0);
        if (sp == 0x2F || sp == 0x30) return set(K_NOP, S_NONE, false, 0);
        switch (sp)
        {
        case 0x1C: return set(K_MUL, S_Q, true, 0);
        case 0x1E: return set(K_MUL, S_I, true, 0);
        case 0x20: return set(K_ADD, S_Q, true, 0);
        case 0x21: return set(K_MADD, S_Q, true, 0);
        case 0x22: return set(K_ADD, S_I, true, 0);
        case 0x23: return set(K_MADD, S_I, true, 0);
        case 0x24: return set(K_SUB, S_Q, true, 0);
        case 0x25: return set(K_MSUB, S_Q, true, 0);
        case 0x26: return set(K_SUB, S_I, true, 0);
        case 0x27: return set(K_MSUB, S_I, true, 0);
        case 0x28: return set(K_ADD, S_V, true, 0);
        case 0x29: return set(K_MADD, S_V, true, 0);
        case 0x2A: return set(K_MUL, S_V, true, 0);
        case 0x2C: return set(K_SUB, S_V, true, 0);
        case 0x2D: return set(K_MSUB, S_V, true, 0);
        case 0x2E: return set(K_OPMULA, S_V, true, 0);
        default: return set(K_OTHER, S_V, false, 0);
        }
    }

    struct UpperInfo
    {
        uint32_t writes = 0, reads = 0; // VF register bit sets
        bool writesMac = false, readsQ = false;
    };
    UpperInfo upperInfo(uint32_t u)
    {
        UpperInfo r;
        const UpperOp k = classify(u);
        const uint32_t dest = (u >> 21) & 0xFu, ft = (u >> 16) & 31u, fs = (u >> 11) & 31u, fd = (u >> 6) & 31u;
        if (k.kind == K_NOP || (dest == 0 && k.kind != K_CLIP))
            return r;
        if (isArith(k.kind))
        {
            r.reads |= 1u << fs;
            if (k.src == S_BC || k.src == S_V)
                r.reads |= 1u << ft;
            if (!k.toAcc)
                r.writes |= 1u << fd;
        }
        else if (k.kind == K_ITOF || k.kind == K_FTOI || k.kind == K_ABS)
        {
            r.reads |= 1u << fs;
            r.writes |= 1u << ft;
        }
        else if (k.kind == K_CLIP)
            r.reads |= (1u << fs) | (1u << ft);
        else if (k.kind == K_OPMSUB || k.kind == K_OPMULA || k.kind == K_OTHER)
        {
            r.reads |= (1u << fs) | (1u << ft);
            if (!k.toAcc)
                r.writes |= 1u << fd;
        }
        r.writesMac = (k.kind == K_ADD || k.kind == K_SUB || k.kind == K_MADD || k.kind == K_MSUB || k.kind == K_MUL) && dest != 0;
        r.readsQ = k.src == S_Q;
        r.writes &= ~1u; // vf00 is never written
        return r;
    }

    struct LowerInfo
    {
        uint32_t vfw = 0, vfr = 0, viReads = 0;
        bool readsMac = false, readsClip = false, writesQ = false, native = true, callsOut = false;
        uint8_t delay = 0, branch = 0;
    };
    inline uint32_t lowerSpecial(uint32_t l) { return (l & 3u) | ((l >> 4) & 0x7Cu); }
    LowerInfo lowerInfo(uint32_t l)
    {
        LowerInfo info;
        const uint32_t op = l >> 25;
        if (l == 0u || l == 0x8000033Cu)
            return info;
        const uint32_t ft = (l >> 16) & 31u, fs = (l >> 11) & 31u, vid = (l >> 6) & 31u;
        const auto bit = [](uint32_t r) { return 1u << r; };
        if (op == 0x00) { info.vfw = bit(ft); info.viReads = bit(fs); }
        else if (op == 0x01) { info.vfr = bit(fs); info.viReads = bit(ft); }
        else if (op == 0x04 || op == 0x05) info.viReads = op == 0x05 ? (bit(fs) | bit(ft)) : bit(fs);
        else if (op == 0x08 || op == 0x09) { info.delay = static_cast<uint8_t>(ft); info.viReads = bit(fs); }
        else if (op == 0x10 || op == 0x11 || op == 0x12 || op == 0x13 || op == 0x1C) info.readsClip = op != 0x11;
        else if (op == 0x18 || op == 0x1A || op == 0x1B) { info.readsMac = true; info.viReads = bit(fs); }
        else if (isBranchOp(op))
        {
            info.branch = static_cast<uint8_t>(op);
            if (op == 0x28 || op == 0x29)
                info.viReads = bit(fs) | bit(ft);
            else if (op == 0x24 || op == 0x25 || op == 0x2C || op == 0x2D || op == 0x2E || op == 0x2F)
                info.viReads = bit(fs);
        }
        else if (op == 0x40)
        {
            const uint32_t fn = l & 0x3Fu;
            if (fn == 0x30 || fn == 0x31 || fn == 0x34 || fn == 0x35) { info.delay = static_cast<uint8_t>(vid); info.viReads = bit(fs) | bit(ft); }
            else if (fn == 0x32) { info.delay = static_cast<uint8_t>(ft); info.viReads = bit(fs); }
            else if (fn >= 0x3C)
            {
                const uint32_t sp = lowerSpecial(l);
                switch (sp)
                {
                case 0x30: case 0x31: info.vfw = bit(ft); info.vfr = bit(fs); break;
                case 0x34: case 0x36: info.vfw = bit(ft); info.delay = static_cast<uint8_t>(fs); info.viReads = bit(fs); break;
                case 0x35: case 0x37: info.vfr = bit(fs); info.delay = static_cast<uint8_t>(ft); info.viReads = bit(ft); break;
                case 0x38: info.vfr = bit(fs) | bit(ft); info.writesQ = true; break;
                case 0x39: info.vfr = bit(ft); info.writesQ = true; break;
                case 0x3A: info.vfr = bit(fs) | bit(ft); info.writesQ = true; break;
                case 0x3B: break;
                case 0x3C: info.vfr = bit(fs); info.delay = static_cast<uint8_t>(ft); break;
                case 0x3D: info.vfw = bit(ft); info.viReads = bit(fs); break;
                case 0x3E: case 0x3F: info.viReads = bit(fs) | bit(ft); break;
                case 0x64: info.vfw = bit(ft); break;
                case 0x68: case 0x69: break;
                case 0x6C: info.viReads = bit(fs); break;
                default: info.native = false; info.callsOut = true; info.vfr = bit(fs) | bit(ft); info.vfw = bit(ft); break;
                }
            }
            else { info.native = false; info.callsOut = true; }
        }
        else { info.native = false; info.callsOut = true; info.vfr = bit(fs) | bit(ft); info.vfw = bit(ft); }
        info.vfw &= ~1u;
        return info;
    }

    // clean-operand lanes: bit r*4 + lane (vu1n_gen.py pair_effect / apply_pair / block_summary)
    struct L128
    {
        uint64_t w[2] = {0, 0};
        static L128 all() { L128 x; x.w[0] = x.w[1] = ~0ull; return x; }
        static L128 lanes(uint32_t r, uint32_t m = 0xF)
        {
            L128 x;
            const uint32_t b = r * 4u;
            x.w[b >> 6] = static_cast<uint64_t>(m & 0xFu) << (b & 63u);
            return x;
        }
        L128 operator&(const L128 &o) const { L128 x; x.w[0] = w[0] & o.w[0]; x.w[1] = w[1] & o.w[1]; return x; }
        L128 operator|(const L128 &o) const { L128 x; x.w[0] = w[0] | o.w[0]; x.w[1] = w[1] | o.w[1]; return x; }
        L128 operator~() const { L128 x; x.w[0] = ~w[0]; x.w[1] = ~w[1]; return x; }
        bool operator==(const L128 &o) const { return w[0] == o.w[0] && w[1] == o.w[1]; }
    };
    struct PairEffect
    {
        L128 killLower, killUpper, setUpper;
    };
    PairEffect pairEffect(uint32_t l, uint32_t u)
    {
        PairEffect e;
        const bool iBit = (u >> 31) != 0u;
        const LowerInfo li = lowerInfo(iBit ? 0u : l);
        for (uint32_t r = 1; r < 32; ++r)
            if (li.vfw & (1u << r))
                e.killLower = e.killLower | L128::lanes(r);
        const UpperOp k = classify(u);
        const uint32_t dest = (u >> 21) & 0xFu, ft = (u >> 16) & 31u, fd = (u >> 6) & 31u;
        const uint32_t m = static_cast<uint32_t>(kRev4[dest]);
        const uint32_t uw = upperInfo(u).writes;
        // MAX / MINI are not clamped: clean only with normalised VF operands (MAXi / MINIi read the I register raw)
        if (isArith(k.kind) && !k.toAcc && fd && dest && !((k.kind == K_MAX || k.kind == K_MINI) && (k.src == S_Q || k.src == S_I)))
            e.setUpper = L128::lanes(fd, m);
        else if (k.kind == K_ITOF && ft && dest)
            e.setUpper = L128::lanes(ft, m);
        else
            for (uint32_t r = 1; r < 32; ++r)
                if (uw & (1u << r))
                    e.killUpper = e.killUpper | L128::lanes(r);
        return e;
    }
    // vu1n_gen.py apply_pair: lanes both ops of the pair write count as unknown (the upper result wins for the native lower
    // ops, see suppress below; the lower one for exact-engine call-outs)
    L128 applyPair(L128 st, const PairEffect &e)
    {
        return (st & ~e.killLower & ~e.killUpper) | (e.setUpper & ~e.killLower);
    }

    // ------------------------------------------------------------------------------------------------- statements
    struct alignas(16) Frame
    {
        __m128 accSave;   // patch 78: caller's xmm15, restored by the epilogue that ends the chain
        __m128 fwdSave;   // patch 79: caller's xmm14, restored by the epilogue that ends the chain
        __m128 q[64];     // unclamped FMAC results of MAC writers (q{j})
        __m128 nv[32];    // inline tier: nrm(vf[r]) kept for later reads of the same register in the block
        uint32_t m[64];   // MAC values (m{j})
        uint32_t c[64];   // clip values (c{j})
        int32_t vib[64];  // VI backups for branches (vib{j})
        uint32_t taken, target;
    };
    // a flag read: the newest earlier writer already visible at the reader's issue cycle (gen_block visible())
    struct FlagSrc
    {
        uint8_t i = 0, nNear = 0, isClip = 0;
        uint8_t nearJ[3] = {0, 0, 0}; // writers 1-3 pairs before the reader, newest first
        int8_t farJ = -1;              // newest writer 4+ pairs before (always visible), -1: the entry value (macAt / clipAt)
    };
    // writers queued at a D/T exit (gen_block flush()): last one always, older ones only while their successor is not
    // visible yet at the exit
    struct FlushList
    {
        uint8_t n = 0;
        uint8_t j[4] = {0, 0, 0, 0};
        int8_t next[4] = {-1, -1, -1, -1}; // successor writer (condition), -1: unconditional
        uint8_t mask[4] = {0, 0, 0, 0};    // MAC: DEST in SSE order
    };
    struct Imm
    {
        uint8_t i = 0, op = 0, fs = 0, ft = 0, fd = 0, m = 0, dest = 0;
        uint8_t aNorm = 0, bNorm = 0, bc = 0, src = 0, toAcc = 0, mac = 0, clamp = 0, store = 0, shift = 0;
        uint8_t fsf = 0, ftf = 0, comp = 0, flagT = 0, hasTail = 0, k = 0, j = 0;
        uint8_t macM = 0; // FMAC: its MAC value (m{i}) is read by a flag op of this block (the inline tier computes it only then)
        uint8_t qNeed = 0; // FMAC MAC writer: q{i} is read later (flag op, flag push at the end / at a D/T exit, tail record)
        int8_t prevClip = -1;
        int32_t imm = 0;
        uint32_t pc = 0, lower = 0, upper = 0, endPc = 0;
        bool useVibFs = false, useVibFt = false;
        FlagSrc flag;
        FlushList fm, fc;
    };
    using HelperFn = uint32_t (*)(VU1NativeCtx *, Frame *, const Imm *);
    enum InlineKind : uint8_t
    {
        IN_NONE, IN_FMAC, IN_MOVE, IN_LQ, IN_SQ, IN_LQI, IN_SQI, IN_IADDIU, IN_ISUBIU, IN_IADDI, IN_IADD, IN_ISUB, IN_IAND, IN_IOR,
        IN_ISET, IN_ITOF, IN_FTOI, IN_ABS, IN_CLIP, IN_FLAG, IN_SPECIAL, IN_ILW, IN_ISW, IN_BACKUP, IN_BRANCH, IN_HALT, IN_TAILQ,
        IN_TAILC, IN_PUSHMAC, IN_PUSHCLIP, IN_NEXT
    };
    struct Stmt
    {
        HelperFn fn = nullptr;
        uint32_t imm = 0;       // index into the block's Imm array
        bool exitIfNonZero = false;
        InlineKind inl = IN_NONE; // statements the inline tier emits as x86 (the helper stays the reference)
    };
    struct Block
    {
        std::vector<Stmt> stmts;
        std::vector<Imm> imms;
        bool ebit = false, readsEntry = false;
        uint32_t endPc = 0;
        VU1TailDesc tail{};
        bool hasTail = false;
        VU1NativeLanes lanes{};
        // for a later conservative recompile (despeculate): the block's words, key, and whether it assumes lanes clean
        uint32_t pc = 0, count = 0;
        uint32_t codeSize = 16384u, codeMask = 0x3FFFu;
        uint64_t key = 0;
        std::vector<uint32_t> words;
        bool speculative = false, replaced = false;
        bool trackMac = true, fastClip = false;
    };

    // ------------------------------------------------------------------------------------------------- helpers
    using namespace vu1n;
    inline __m128 ldv(const VU1State &s, int r, bool norm) { return norm ? ldn(s, r) : ld(s, r); }
    inline __m128 bcRt(__m128 v, int lane)
    {
        switch (lane)
        {
        case 0: return bc<0>(v);
        case 1: return bc<1>(v);
        case 2: return bc<2>(v);
        default: return bc<3>(v);
        }
    }
    template <int... M>
    void stfDispatch(float *p, __m128 v, int m, std::integer_sequence<int, M...>)
    {
        ((m == M ? (stf<M>(p, v), 0) : 0), ...);
    }
    inline void stfRt(float *p, __m128 v, int m) { stfDispatch(p, v, m, std::make_integer_sequence<int, 16>{}); }
    template <int S, int... M>
    void itofDispatch(VU1State &s, int fs, int ft, int m, std::integer_sequence<int, M...>) { ((m == M ? (itof<S, M>(s, fs, ft), 0) : 0), ...); }
    template <int S, int... M>
    void ftoiDispatch(VU1State &s, int fs, int ft, int m, std::integer_sequence<int, M...>) { ((m == M ? (ftoi<S, M>(s, fs, ft), 0) : 0), ...); }
    template <int... M>
    void absDispatch(VU1State &s, int fs, int ft, int m, std::integer_sequence<int, M...>) { ((m == M ? (absOp<M>(s, fs, ft), 0) : 0), ...); }

    uint32_t flagValue(VU1NativeCtx *n, Frame *f, const FlagSrc &src)
    {
        for (uint32_t k = 0; k < src.nNear; ++k)
        {
            const uint32_t j = src.nearJ[k];
            if (static_cast<int>(n->cyc[src.i]) - static_cast<int>(n->cyc[j]) >= static_cast<int>(kFlat))
                return src.isClip ? f->c[j] : f->m[j];
        }
        if (src.farJ >= 0)
            return src.isClip ? f->c[src.farJ] : f->m[src.farJ];
        return src.isClip ? VU1NativeAccess::clipAt(*n, n->cyc[src.i]) : VU1NativeAccess::macAt(*n, n->cyc[src.i]);
    }

    // --- upper
    uint32_t hFmac(VU1NativeCtx *n, Frame *f, const Imm *k)
    {
        VU1State &s = *n->s;
        const __m128 a = ldv(s, k->fs, k->aNorm);
        __m128 b;
        switch (k->src)
        {
        case S_BC: b = bcRt(ldv(s, k->ft, k->bNorm), k->bc); break;
        case S_Q: b = _mm_set1_ps(s.q); break;
        case S_I: b = _mm_set1_ps(s.i); break;
        default: b = ldv(s, k->ft, k->bNorm); break;
        }
        __m128 r;
        switch (k->op)
        {
        case K_ADD: r = _mm_add_ps(a, b); break;
        case K_SUB: r = _mm_sub_ps(a, b); break;
        case K_MUL: r = _mm_mul_ps(a, b); break;
        case K_MADD: r = madd<false>(ldAcc(s), a, b); break;
        case K_MSUB: r = madd<true>(ldAcc(s), a, b); break;
        case K_MAX: r = _mm_max_ps(a, b); break;
        default: r = _mm_min_ps(a, b); break;
        }
        if (k->mac)
        {
            f->m[k->i] = macValRt(r, k->m);
            f->q[k->i] = r;
        }
        if (k->clamp)
            r = clampv(r);
        if (k->store)
            stfRt(k->toAcc ? s.acc : s.vf[k->fd], r, k->m);
        return 0;
    }
    // inline tier: m{i} from the stored unclamped result (same macValRt as hFmac)
    uint32_t hMacVal(VU1NativeCtx *, Frame *f, const Imm *k)
    {
        f->m[k->i] = macValRt(f->q[k->i], k->m);
        return 0;
    }
    uint32_t hClip(VU1NativeCtx *n, Frame *f, const Imm *k)
    {
        const uint32_t prev = k->prevClip >= 0 ? f->c[k->prevClip] : VU1NativeAccess::clipChain(*n);
        f->c[k->i] = clipVal(*n->s, k->fs, k->ft, prev);
        return 0;
    }
    uint32_t hItof(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        const auto seq = std::make_integer_sequence<int, 16>{};
        switch (k->shift)
        {
        case 0: itofDispatch<0>(*n->s, k->fs, k->ft, k->m, seq); break;
        case 4: itofDispatch<4>(*n->s, k->fs, k->ft, k->m, seq); break;
        case 12: itofDispatch<12>(*n->s, k->fs, k->ft, k->m, seq); break;
        default: itofDispatch<15>(*n->s, k->fs, k->ft, k->m, seq); break;
        }
        return 0;
    }
    uint32_t hFtoi(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        const auto seq = std::make_integer_sequence<int, 16>{};
        switch (k->shift)
        {
        case 0: ftoiDispatch<0>(*n->s, k->fs, k->ft, k->m, seq); break;
        case 4: ftoiDispatch<4>(*n->s, k->fs, k->ft, k->m, seq); break;
        case 12: ftoiDispatch<12>(*n->s, k->fs, k->ft, k->m, seq); break;
        default: ftoiDispatch<15>(*n->s, k->fs, k->ft, k->m, seq); break;
        }
        return 0;
    }
    uint32_t hAbs(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        absDispatch(*n->s, k->fs, k->ft, k->m, std::make_integer_sequence<int, 16>{});
        return 0;
    }
    uint32_t hCallUpper(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        VU1NativeAccess::callUpper(*n, k->pc, k->upper);
        return 0;
    }

    // --- lower
    inline void viSet(VU1State &s, uint32_t reg, int32_t v)
    {
        if (reg)
            s.vi[reg] = v;
    }
    uint32_t hCallLower(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        VU1NativeAccess::callLower(*n, k->pc, k->lower, k->upper);
        return 0;
    }
    uint32_t hLQ(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        VU1State &s = *n->s;
        const uint32_t a = qaddr(*n, s.vi[k->fs] + k->imm);
        stfRt(s.vf[k->ft], ldq(*n, a), k->m);
        return 0;
    }
    uint32_t hSQ(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        VU1State &s = *n->s;
        const uint32_t a = qaddr(*n, s.vi[k->ft] + k->imm);
        stfRt(reinterpret_cast<float *>(n->data + a), ld(s, k->fs), k->m);
        return 0;
    }
    uint32_t hILW(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        VU1State &s = *n->s;
        viSet(s, k->ft, ldWord(*n, qaddr(*n, s.vi[k->fs] + k->imm), k->comp));
        return 0;
    }
    uint32_t hISW(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        VU1State &s = *n->s;
        stWords(*n, qaddr(*n, s.vi[k->fs] + k->imm), s.vi[k->ft], k->dest);
        return 0;
    }
    uint32_t hIADDIU(VU1NativeCtx *n, Frame *, const Imm *k) { viSet(*n->s, k->ft, sx16(n->s->vi[k->fs] + k->imm)); return 0; }
    uint32_t hISUBIU(VU1NativeCtx *n, Frame *, const Imm *k) { viSet(*n->s, k->ft, sx16(n->s->vi[k->fs] - k->imm)); return 0; }
    uint32_t hIADDI(VU1NativeCtx *n, Frame *, const Imm *k) { viSet(*n->s, k->ft, sx16(n->s->vi[k->fs] + k->imm)); return 0; }
    uint32_t hIADD(VU1NativeCtx *n, Frame *, const Imm *k) { viSet(*n->s, k->fd, sx16(n->s->vi[k->fs] + n->s->vi[k->ft])); return 0; }
    uint32_t hISUB(VU1NativeCtx *n, Frame *, const Imm *k) { viSet(*n->s, k->fd, sx16(n->s->vi[k->fs] - n->s->vi[k->ft])); return 0; }
    uint32_t hIAND(VU1NativeCtx *n, Frame *, const Imm *k) { viSet(*n->s, k->fd, n->s->vi[k->fs] & n->s->vi[k->ft]); return 0; }
    uint32_t hIOR(VU1NativeCtx *n, Frame *, const Imm *k) { viSet(*n->s, k->fd, n->s->vi[k->fs] | n->s->vi[k->ft]); return 0; }
    // flag ops: op = lower opcode
    uint32_t hFlagOp(VU1NativeCtx *n, Frame *f, const Imm *k)
    {
        VU1State &s = *n->s;
        const uint32_t imm24 = static_cast<uint32_t>(k->imm) & 0xFFFFFFu;
        switch (k->op)
        {
        case 0x10: viSet(s, 1, ((flagValue(n, f, k->flag) & 0xFFFFFFu) == imm24) ? 1 : 0); break;
        case 0x11: f->c[k->i] = imm24; break;
        case 0x12: viSet(s, 1, ((flagValue(n, f, k->flag) & imm24) != 0u) ? 1 : 0); break;
        case 0x13: viSet(s, 1, ((flagValue(n, f, k->flag) | imm24) == 0xFFFFFFu) ? 1 : 0); break;
        case 0x18: viSet(s, k->ft, ((flagValue(n, f, k->flag) & 0xFFFFu) == static_cast<uint32_t>(static_cast<uint16_t>(s.vi[k->fs]))) ? 1 : 0); break;
        case 0x1A: viSet(s, k->ft, static_cast<int32_t>(flagValue(n, f, k->flag) & static_cast<uint32_t>(static_cast<uint16_t>(s.vi[k->fs])))); break;
        case 0x1B: viSet(s, k->ft, static_cast<int32_t>(flagValue(n, f, k->flag) | static_cast<uint32_t>(static_cast<uint16_t>(s.vi[k->fs])))); break;
        case 0x1C: viSet(s, k->ft, static_cast<int32_t>(flagValue(n, f, k->flag) & 0x0FFFu)); break;
        default: break;
        }
        return 0;
    }
    // 0x40 special group: op = special code
    uint32_t hSpecial(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        VU1State &s = *n->s;
        switch (k->op)
        {
        case 0x30: stfRt(s.vf[k->ft], ld(s, k->fs), k->m); break;
        case 0x31: { const __m128 v = ld(s, k->fs); stfRt(s.vf[k->ft], _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 3, 2, 1)), k->m); break; }
        case 0x34: // LQI
            if (k->ft) stfRt(s.vf[k->ft], ldq(*n, qaddr(*n, static_cast<uint16_t>(s.vi[k->fs]))), k->m);
            if (k->fs) s.vi[k->fs] = sx16(s.vi[k->fs] + 1);
            break;
        case 0x35: // SQI
            stfRt(reinterpret_cast<float *>(n->data + qaddr(*n, static_cast<uint16_t>(s.vi[k->ft]))), ld(s, k->fs), k->m);
            if (k->ft) s.vi[k->ft] = sx16(s.vi[k->ft] + 1);
            break;
        case 0x36: // LQD
            if (k->fs) s.vi[k->fs] = sx16(s.vi[k->fs] - 1);
            if (k->ft) stfRt(s.vf[k->ft], ldq(*n, qaddr(*n, static_cast<uint16_t>(s.vi[k->fs]))), k->m);
            break;
        case 0x37: // SQD
            if (k->ft) s.vi[k->ft] = sx16(s.vi[k->ft] - 1);
            stfRt(reinterpret_cast<float *>(n->data + qaddr(*n, static_cast<uint16_t>(s.vi[k->ft]))), ld(s, k->fs), k->m);
            break;
        case 0x38: divOp(s, k->fs, k->fsf, k->ft, k->ftf); break;
        case 0x39: sqrtOp(s, k->ft, k->ftf); break;
        case 0x3A: rsqrtOp(s, k->fs, k->fsf, k->ft, k->ftf); break;
        case 0x3C: viSet(s, k->ft, compBits(s, k->fs, k->fsf)); break;
        case 0x3D: stfRt(s.vf[k->ft], fromInt(sx16(s.vi[k->fs])), k->m); break;
        case 0x3E: viSet(s, k->ft, ldWord(*n, qaddr(*n, static_cast<uint16_t>(s.vi[k->fs])), k->comp)); break;
        case 0x3F: stWords(*n, qaddr(*n, static_cast<uint16_t>(s.vi[k->fs])), s.vi[k->ft], k->dest); break;
        case 0x64: stfRt(s.vf[k->ft], _mm_set1_ps(s.p), k->m); break;
        case 0x68: viSet(s, k->ft, static_cast<int32_t>(s.top & 0x3FFu)); break;
        case 0x69: viSet(s, k->ft, static_cast<int32_t>(s.itop & 0x3FFu)); break;
        case 0x6C: VU1NativeAccess::xgkick(*n, static_cast<uint32_t>(static_cast<uint16_t>(s.vi[k->fs]))); break;
        default: break;
        }
        return 0;
    }
    uint32_t hISet(VU1NativeCtx *n, Frame *, const Imm *k)
    {
        float imm;
        std::memcpy(&imm, &k->lower, 4);
        n->s->i = qnorm(imm);
        return 0;
    }
    uint32_t hBackup(VU1NativeCtx *n, Frame *f, const Imm *k)
    {
        f->vib[k->i] = n->s->vi[k->fs];
        return 0;
    }
    uint32_t hBranch(VU1NativeCtx *n, Frame *f, const Imm *k)
    {
        VU1State &s = *n->s;
        const auto rd = [&](uint32_t reg, bool vib) { return vib ? f->vib[k->i] : s.vi[reg]; };
        const uint32_t link = (k->pc + 16u) / 8u;
        const uint32_t codeMask = n->context
                                      ? (static_cast<const VU1StepContext *>(n->context)->codeSize - 1u)
                                      : 0x3FFFu;
        switch (k->op)
        {
        case 0x20: f->taken = 1; f->target = static_cast<uint32_t>(k->imm); break;
        case 0x21: if (k->ft) s.vi[k->ft] = static_cast<int32_t>(link); f->taken = 1; f->target = static_cast<uint32_t>(k->imm); break;
        case 0x24: f->taken = 1; f->target = (static_cast<uint32_t>(static_cast<uint16_t>(s.vi[k->fs])) * 8u) & codeMask; break;
        case 0x25:
            f->target = (static_cast<uint32_t>(static_cast<uint16_t>(s.vi[k->fs])) * 8u) & codeMask;
            if (k->ft) s.vi[k->ft] = static_cast<int32_t>(link);
            f->taken = 1;
            break;
        default:
        {
            const int16_t a = static_cast<int16_t>(rd(k->fs, k->useVibFs));
            const int16_t b = static_cast<int16_t>(rd(k->ft, k->useVibFt));
            bool t = false;
            switch (k->op)
            {
            case 0x28: t = a == b; break;
            case 0x29: t = a != b; break;
            case 0x2C: t = a < 0; break;
            case 0x2D: t = a > 0; break;
            case 0x2E: t = a <= 0; break;
            default: t = a >= 0; break;
            }
            f->taken = t ? 1u : 0u;
            f->target = static_cast<uint32_t>(k->imm);
            break;
        }
        }
        return 0;
    }

    // --- flag flush / block end
    void pushList(VU1NativeCtx *n, Frame *f, const FlushList &l, bool clip, uint32_t i)
    {
        for (uint32_t k = 0; k < l.n; ++k)
        {
            if (l.next[k] >= 0 && !(static_cast<uint32_t>(n->cyc[l.next[k]]) + kFlat > static_cast<uint32_t>(n->cyc[i]) + 1u))
                continue;
            if (clip)
                VU1NativeAccess::pushClip(*n, n->cyc[l.j[k]], f->c[l.j[k]]);
            else
                VU1NativeAccess::pushMacRaw(*n, n->cyc[l.j[k]], f->q[l.j[k]], l.mask[k], nullptr);
        }
    }
    // D/T halt after pair i: exit when enabled
    uint32_t hHalt(VU1NativeCtx *n, Frame *f, const Imm *k)
    {
        VU1State &s = *n->s;
        if (!(k->flagT ? s.tBitEnabled : s.dBitEnabled))
            return 0;
        pushList(n, f, k->fm, false, k->i);
        pushList(n, f, k->fc, true, k->i);
        if (k->flagT)
            s.stoppedByT = true;
        else
            s.stoppedByD = true;
        return kVu1nEnded | k->endPc;
    }
    uint32_t hTailQ(VU1NativeCtx *n, Frame *f, const Imm *k) { n->tail->q[k->k] = f->q[k->j]; return 0; }
    uint32_t hTailC(VU1NativeCtx *n, Frame *f, const Imm *k) { n->tail->c[k->k] = f->c[k->j]; return 0; }
    uint32_t hPushMacEnd(VU1NativeCtx *n, Frame *f, const Imm *k)
    {
        VU1NativeAccess::pushMacRaw(*n, n->cyc[k->j], f->q[k->j], k->m, k->hasTail ? n->tail : nullptr);
        return 0;
    }
    uint32_t hPushClipEnd(VU1NativeCtx *n, Frame *f, const Imm *k)
    {
        VU1NativeAccess::pushClipTail(*n, n->cyc[k->j], f->c[k->j], k->hasTail ? n->tail : nullptr);
        return 0;
    }
    uint32_t hNext(VU1NativeCtx *, Frame *f, const Imm *k) { return k->op ? (f->taken ? f->target : k->endPc) : k->endPc; }

    // ------------------------------------------------------------------------------------------------- translate
    struct Translator
    {
        Block &b;
        explicit Translator(Block &blk) : b(blk) {}
        Imm &add(HelperFn fn, InlineKind inl = IN_NONE, bool exitNz = false)
        {
            b.imms.emplace_back();
            b.stmts.push_back({fn, static_cast<uint32_t>(b.imms.size() - 1u), exitNz, inl});
            return b.imms.back();
        }
    };

    FlagSrc flagSrc(uint32_t i, const std::vector<uint32_t> &writers, bool clip)
    {
        FlagSrc f;
        f.i = static_cast<uint8_t>(i);
        f.isClip = clip;
        for (auto it = writers.rbegin(); it != writers.rend(); ++it)
        {
            const uint32_t j = *it;
            if (j >= i)
                continue;
            if (i - j < kFlat)
            {
                if (f.nNear < 3)
                    f.nearJ[f.nNear++] = static_cast<uint8_t>(j);
            }
            else
            {
                f.farJ = static_cast<int8_t>(j);
                break; // the newest far writer hides older ones
            }
        }
        return f;
    }

    // gen_block(): false = unsupported shape (the exact engine runs the block, as with vu1n_gen.py's None)
    // entry: VF lanes assumed to hold no Inf/NaN bits on entry (vu1n_gen.py's `entry`); the ones the code relies on become
    // b.lanes.req, checked by the runtime before every run of the block (runNative / chain)
    bool translate(uint32_t pc0, const uint32_t *words, uint32_t n, Block &b, L128 entry, uint32_t codeSize = 16384u,
                   bool trackMac = true, bool fastClip = false)
    {
        if (n == 0u || n > 64u)
            return false;
        b.codeSize = codeSize ? codeSize : 16384u;
        b.codeMask = b.codeSize - 1u;
        b.trackMac = trackMac;
        b.fastClip = fastClip;
        std::vector<uint32_t> L(n), U(n);
        for (uint32_t i = 0; i < n; ++i)
            L[i] = words[i * 2], U[i] = words[i * 2 + 1];
        std::vector<LowerInfo> infos(n);
        std::vector<UpperInfo> uinfo(n);
        for (uint32_t i = 0; i < n; ++i)
        {
            infos[i] = lowerInfo((U[i] >> 31) ? 0u : L[i]);
            uinfo[i] = upperInfo(U[i]);
        }
        for (uint32_t i = 0; i < n; ++i)
            if (isBranch(L[i], U[i]))
            {
                if (i != n - 2u)
                    return false;
                if (((U[i] >> 30) & 1u) || ((U[i] >> 28) & 1u) || ((U[i] >> 27) & 1u))
                    return false;
                if (isBranch(L[n - 1], U[n - 1]))
                    return false;
            }
        const bool lastIsBranchBlock = n >= 2u && isBranch(L[n - 2], U[n - 2]);
        if (isBranch(L[n - 1], U[n - 1]) && !lastIsBranchBlock)
            return false;
        std::vector<uint32_t> macW, clipW;
        for (uint32_t i = 0; i < n; ++i)
        {
            if (uinfo[i].writesMac)
                macW.push_back(i);
            const bool upClip = classify(U[i]).kind == K_CLIP;
            const bool fcset = !(U[i] >> 31) && (L[i] >> 25) == 0x11u;
            if (upClip && fcset)
                return false;
            if (upClip || fcset)
                clipW.push_back(i);
        }
        const auto isMacW = [&](uint32_t i) { return std::find(macW.begin(), macW.end(), i) != macW.end(); };
        const auto clipPrev = [&](uint32_t i) -> int8_t {
            int8_t p = -1;
            for (uint32_t j : clipW)
                if (j < i)
                    p = static_cast<int8_t>(j);
            return p;
        };
        const auto flushList = [&](uint32_t i, const std::vector<uint32_t> &writers, bool clip) {
            FlushList fl;
            std::vector<uint32_t> w;
            for (uint32_t j : writers)
                if (j <= i)
                    w.push_back(j);
            for (size_t k = 0; k < w.size(); ++k)
            {
                if (k + 1 == w.size())
                    fl.j[fl.n] = static_cast<uint8_t>(w[k]), fl.next[fl.n] = -1;
                else if (i - w[k + 1] < kFlat - 1u)
                    fl.j[fl.n] = static_cast<uint8_t>(w[k]), fl.next[fl.n] = static_cast<int8_t>(w[k + 1]);
                else
                    continue;
                fl.mask[fl.n] = static_cast<uint8_t>(kRev4[(U[w[k]] >> 21) & 0xFu]);
                ++fl.n;
            }
            (void)clip;
            return fl;
        };
        Translator t(b);
        L128 st = entry | L128::lanes(0); // VF lanes known clean (VF0_LANES always)
        L128 fromEntry = st;               // of those, the ones that come from the entry assumption
        L128 used;                         // entry lanes the code relies on (-> req)
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t l = L[i], u = U[i], pc = pc0 + 8u * i;
            const PairEffect eff = pairEffect(l, u);
            const L128 stI = st & ~eff.killLower;
            const LowerInfo &li = infos[i];
            const UpperInfo &ui = uinfo[i];
            const bool iBit = (u >> 31) != 0u;
            bool lowerFirst = false;
            if (!iBit)
            {
                const bool h1 = (ui.writes & li.vfr) != 0u;
                const bool h2 = (li.vfw & ui.reads) != 0u;
                const bool h3 = li.writesQ && ui.readsQ;
                if (h1 && (h2 || h3))
                    return false;
                lowerFirst = h1;
            }
            // VI backup for a branch in the next pair that reads the register this pair writes
            if (i + 1u < n && li.delay)
            {
                const uint32_t nl = L[i + 1], nu = U[i + 1];
                if (isBranch(nl, nu) && (lowerInfo(nl).viReads & (1u << li.delay)))
                {
                    Imm &k = t.add(hBackup, IN_BACKUP);
                    k.i = static_cast<uint8_t>(i + 1u);
                    k.fs = li.delay;
                }
            }
            // ---- upper (emit_upper)
            const auto emitUpper = [&](const L128 &s0) -> bool {
                const UpperOp k = classify(u);
                const uint32_t dest = (u >> 21) & 0xFu, ft = (u >> 16) & 31u, fs = (u >> 11) & 31u, fd = (u >> 6) & 31u;
                const uint32_t m = static_cast<uint32_t>(kRev4[dest]);
                if (k.kind == K_NOP)
                    return true;
                if (k.kind == K_CLIP)
                {
                    Imm &x = t.add(hClip, IN_CLIP);
                    x.i = static_cast<uint8_t>(i), x.fs = static_cast<uint8_t>(fs), x.ft = static_cast<uint8_t>(ft), x.prevClip = clipPrev(i);
                    return true;
                }
                if (dest == 0)
                    return true;
                if (k.kind == K_ITOF || k.kind == K_FTOI || k.kind == K_ABS)
                {
                    if (!ft)
                        return true;
                    Imm &x = t.add(k.kind == K_ITOF ? hItof : k.kind == K_FTOI ? hFtoi : hAbs,
                                   k.kind == K_ITOF ? IN_ITOF : k.kind == K_FTOI ? IN_FTOI : IN_ABS);
                    x.fs = static_cast<uint8_t>(fs), x.ft = static_cast<uint8_t>(ft), x.m = static_cast<uint8_t>(m), x.shift = k.shift;
                    return true;
                }
                if (k.kind == K_OPMSUB || k.kind == K_OPMULA || k.kind == K_OTHER)
                {
                    Imm &x = t.add(hCallUpper);
                    x.pc = pc, x.upper = u;
                    return true;
                }
                // ld (true: ldn) for operand r, of which the lanes `need` matter. Without the entry assumption (lanes clean
                // through this block's own writes) the choice is vu1n_gen.py's. A choice the entry assumption makes must give
                // the same results as ldn: the lanes read raw must be clean, all four for MADD / MSUB (madd's wide-evaluation
                // test looks at every lane) unless the operand is a broadcast.
                const auto norm = [&](uint32_t r, uint32_t need, bool allLanes) -> bool {
                    if (fastMode() || r == 0)
                        return false;
                    const L128 want = L128::lanes(r, need);
                    if (((s0 & ~fromEntry) & want) == want)
                        return false;
                    const L128 wantAll = allLanes ? L128::lanes(r, 0xF) : want;
                    if (!((s0 & wantAll) == wantAll))
                        return true;
                    used = used | (wantAll & fromEntry);
                    return false;
                };
                const bool wide = k.kind == K_MADD || k.kind == K_MSUB;
                Imm &x = t.add(hFmac, IN_FMAC);
                x.i = static_cast<uint8_t>(i), x.op = k.kind, x.src = k.src, x.bc = k.bc, x.toAcc = k.toAcc;
                x.fs = static_cast<uint8_t>(fs), x.ft = static_cast<uint8_t>(ft), x.fd = static_cast<uint8_t>(fd), x.m = static_cast<uint8_t>(m);
                x.aNorm = norm(fs, m, wide);
                x.bNorm = k.src == S_BC ? norm(ft, 1u << k.bc, false) : k.src == S_V ? norm(ft, m, wide) : 0;
                x.mac = isMacW(i) ? 1 : 0;
                x.clamp = (k.kind != K_MAX && k.kind != K_MINI) ? 1 : 0;
                x.store = (k.toAcc || fd) ? 1 : 0;
                return true;
            };
            // ---- lower (emit_lower)
            const auto emitLower = [&]() -> bool {
                const uint32_t op = l >> 25;
                const uint32_t dest = (l >> 21) & 0xFu, ft = (l >> 16) & 31u, fs = (l >> 11) & 31u, vid = (l >> 6) & 31u;
                const uint32_t m = static_cast<uint32_t>(kRev4[dest]);
                const int32_t imm11 = sx(l, 11);
                const int32_t imm15 = static_cast<int32_t>((l & 0x7FFu) | ((l >> 10) & 0x7800u));
                const uint8_t comp = static_cast<uint8_t>((dest & 8) ? 0 : (dest & 4) ? 1 : (dest & 2) ? 2 : 3);
                if (l == 0u || l == 0x8000033Cu)
                    return true;
                // vu1n_gen.py suppress_vf: the upper op of the pair writes this VF register too: as in the exact engine the
                // upper result wins, the lower op's VF write is dropped (its other effects stay)
                const bool sup = ft != 0u && (ui.writes & (1u << ft)) != 0u;
                const auto basic = [&](Imm &x) { x.i = static_cast<uint8_t>(i), x.fs = static_cast<uint8_t>(fs), x.ft = static_cast<uint8_t>(ft), x.fd = static_cast<uint8_t>(vid), x.m = static_cast<uint8_t>(m), x.dest = static_cast<uint8_t>(dest), x.comp = comp, x.pc = pc, x.lower = l, x.upper = u; };
                switch (op)
                {
                case 0x00: if (ft && !sup) { Imm &x = t.add(hLQ, IN_LQ); basic(x); x.imm = imm11; } return true;
                case 0x01: { Imm &x = t.add(hSQ, IN_SQ); basic(x); x.imm = imm11; return true; }
                case 0x04: if (ft) { Imm &x = t.add(hILW, IN_ILW); basic(x); x.imm = imm11; } return true;
                case 0x05: { Imm &x = t.add(hISW, IN_ISW); basic(x); x.imm = imm11; return true; }
                case 0x08: if (ft) { Imm &x = t.add(hIADDIU, IN_IADDIU); basic(x); x.imm = imm15; } return true;
                case 0x09: if (ft) { Imm &x = t.add(hISUBIU, IN_ISUBIU); basic(x); x.imm = imm15; } return true;
                case 0x10: case 0x12: case 0x13: case 0x1C:
                {
                    if (op == 0x1C && !ft)
                        return true;
                    Imm &x = t.add(hFlagOp, IN_FLAG); basic(x); x.op = static_cast<uint8_t>(op); x.imm = static_cast<int32_t>(l & 0xFFFFFFu);
                    x.flag = flagSrc(i, clipW, true);
                    if (x.flag.farJ < 0 && !fastClip) b.readsEntry = true;
                    return true;
                }
                case 0x11: { Imm &x = t.add(hFlagOp, IN_FLAG); basic(x); x.op = 0x11; x.imm = static_cast<int32_t>(l & 0xFFFFFFu); return true; }
                case 0x18: case 0x1A: case 0x1B:
                {
                    if (!ft)
                        return true;
                    Imm &x = t.add(hFlagOp, IN_FLAG); basic(x); x.op = static_cast<uint8_t>(op);
                    x.flag = flagSrc(i, macW, false);
                    if (x.flag.farJ < 0) b.readsEntry = true;
                    return true;
                }
                case 0x40:
                {
                    const uint32_t fn = l & 0x3Fu;
                    if (fn == 0x30 || fn == 0x31 || fn == 0x34 || fn == 0x35)
                    {
                        if (!vid)
                            return true;
                        Imm &x = t.add(fn == 0x30 ? hIADD : fn == 0x31 ? hISUB : fn == 0x34 ? hIAND : hIOR,
                                       fn == 0x30 ? IN_IADD : fn == 0x31 ? IN_ISUB : fn == 0x34 ? IN_IAND : IN_IOR);
                        basic(x);
                        return true;
                    }
                    if (fn == 0x32)
                    {
                        if (!ft)
                            return true;
                        Imm &x = t.add(hIADDI, IN_IADDI); basic(x); x.imm = sx((l >> 6) & 0x1Fu, 5);
                        return true;
                    }
                    // as vu1n_gen.py: the special code is taken whatever fn is (odd encodings included)
                    const uint32_t sp = lowerSpecial(l);
                    Imm *x = nullptr;
                    switch (sp)
                    {
                    case 0x30: case 0x31: case 0x3D: case 0x64: if (ft && !sup) x = &t.add(hSpecial, sp == 0x30 ? IN_MOVE : IN_SPECIAL); break;
                    case 0x34: case 0x36: if ((ft && !sup) || fs) x = &t.add(hSpecial, sp == 0x34 ? IN_LQI : IN_SPECIAL); break;
                    case 0x35: x = &t.add(hSpecial, IN_SQI); break;
                    case 0x37: x = &t.add(hSpecial, IN_SPECIAL); break;
                    case 0x38: case 0x39: case 0x3A: x = &t.add(hSpecial, IN_SPECIAL); break;
                    case 0x3B: break;
                    case 0x3C: case 0x3E: case 0x68: case 0x69: if (ft) x = &t.add(hSpecial, IN_SPECIAL); break;
                    case 0x3F: case 0x6C: x = &t.add(hSpecial, sp == 0x3F ? IN_SPECIAL : IN_NONE); break;
                    default:
                    {
                        Imm &c = t.add(hCallLower); basic(c);
                        return true;
                    }
                    }
                    if (x)
                    {
                        basic(*x);
                        if (sup && (sp == 0x34 || sp == 0x36))
                            x->ft = 0; // LQI / LQD: the VI step only
                        x->op = static_cast<uint8_t>(sp);
                        x->fsf = static_cast<uint8_t>((l >> 21) & 3u);
                        x->ftf = static_cast<uint8_t>((l >> 23) & 3u);
                    }
                    return true;
                }
                default:
                    break;
                }
                Imm &c = t.add(hCallLower);
                basic(c);
                return true;
            };
            if (isBranch(l, u))
            {
                const uint32_t op = l >> 25;
                const uint32_t ft = (l >> 16) & 31u, fs = (l >> 11) & 31u;
                Imm &x = t.add(hBranch, IN_BRANCH);
                x.i = static_cast<uint8_t>(i), x.op = static_cast<uint8_t>(op), x.fs = static_cast<uint8_t>(fs), x.ft = static_cast<uint8_t>(ft), x.pc = pc;
                x.imm = static_cast<int32_t>((pc + 8u + static_cast<uint32_t>(sx(l, 11) * 8)) & b.codeMask);
                x.endPc = (pc + 16u) & b.codeMask; // the block end (the branch is the second to last pair)
                x.useVibFs = i > 0 && infos[i - 1].delay == fs && fs != 0;
                x.useVibFt = i > 0 && infos[i - 1].delay == ft && ft != 0;
                if (!emitUpper(stI))
                    return false;
                st = applyPair(st, eff);
                fromEntry = fromEntry & ~(eff.killLower | eff.killUpper | eff.setUpper);
                continue;
            }
            if (iBit)
            {
                emitUpper(stI);
                Imm &x = t.add(hISet, IN_ISET);
                x.lower = l;
            }
            else if (lowerFirst)
            {
                emitLower();
                emitUpper(stI);
            }
            else
            {
                emitUpper(stI);
                emitLower();
            }
            st = applyPair(st, eff);
            fromEntry = fromEntry & ~(eff.killLower | eff.killUpper | eff.setUpper);
            for (int halt = 0; halt < 2; ++halt)
            {
                if (!((u >> (halt ? 27 : 28)) & 1u))
                    continue;
                Imm &x = t.add(hHalt, IN_HALT, true);
                x.i = static_cast<uint8_t>(i), x.flagT = static_cast<uint8_t>(halt), x.endPc = (pc + 8u) & b.codeMask;
                x.fm = flushList(i, macW, false);
                x.fc = flushList(i, clipW, true);
            }
        }
        // block end (flush_final)
        const uint32_t last = n - 1u;
        std::vector<uint32_t> olderM, olderC;
        for (int pass = 0; pass < 2; ++pass)
        {
            if (pass == 0 && !trackMac)
                continue;
            if (pass == 1 && fastClip)
                continue;
            const std::vector<uint32_t> &writers = pass ? clipW : macW;
            std::vector<uint32_t> w;
            for (uint32_t j : writers)
                if (j <= last)
                    w.push_back(j);
            std::vector<uint32_t> &older = pass ? olderC : olderM;
            for (size_t k = 0; k + 1 < w.size(); ++k)
                if (last - w[k + 1] < kFlat - 1u)
                    older.push_back(w[k]);
            for (size_t k = 0; k < older.size(); ++k)
            {
                Imm &x = t.add(pass ? hTailC : hTailQ, pass ? IN_TAILC : IN_TAILQ);
                x.k = static_cast<uint8_t>(k), x.j = static_cast<uint8_t>(older[k]);
            }
        }
        b.hasTail = !olderM.empty() || !olderC.empty();
        if (olderM.size() > 3u || olderC.size() > 3u)
            return false;
        if (trackMac && !macW.empty())
        {
            Imm &x = t.add(hPushMacEnd, IN_PUSHMAC);
            x.j = static_cast<uint8_t>(macW.back()), x.m = static_cast<uint8_t>(kRev4[(U[macW.back()] >> 21) & 0xFu]), x.hasTail = b.hasTail;
        }
        if (!clipW.empty())
        {
            Imm &x = t.add(hPushClipEnd, IN_PUSHCLIP);
            x.j = static_cast<uint8_t>(clipW.back()), x.hasTail = b.hasTail;
        }
        if (b.hasTail)
        {
            b.tail.macCount = static_cast<uint8_t>(olderM.size());
            b.tail.clipCount = static_cast<uint8_t>(olderC.size());
            for (size_t k = 0; k < 3; ++k)
            {
                b.tail.macPair[k] = k < olderM.size() ? static_cast<uint8_t>(olderM[k]) : 0;
                b.tail.macMask[k] = k < olderM.size() ? static_cast<uint8_t>(kRev4[(U[olderM[k]] >> 21) & 0xFu]) : 0;
                b.tail.clipPair[k] = k < olderC.size() ? static_cast<uint8_t>(olderC[k]) : 0;
            }
        }
        b.endPc = (pc0 + 8u * n) & b.codeMask;
        for (uint32_t i = 0; i < n; ++i)
            if ((U[i] >> 30) & 1u)
                b.ebit = true;
        if (!b.ebit)
        {
            Imm &x = t.add(hNext, IN_NEXT); // the next pc (chain): r13d
            x.op = lastIsBranchBlock ? 1 : 0, x.endPc = b.endPc;
        }
        // MAC values read by flag ops (FMEQ / FMAND / FMOR): the inline tier computes m{j} only for these writers, and
        // stores q{j} only for writers whose unclamped result is read later (macM, the pushes at the end or at a D/T exit,
        // the tail record)
        {
            std::vector<int> fmacOfPair(n, -1);
            for (const Stmt &stmt : b.stmts)
                if (stmt.inl == IN_FMAC)
                    fmacOfPair[b.imms[stmt.imm].i] = static_cast<int>(stmt.imm);
            const auto need = [&](int j, bool m) {
                if (j >= 0 && fmacOfPair[j] >= 0)
                {
                    b.imms[fmacOfPair[j]].qNeed = 1;
                    if (m)
                        b.imms[fmacOfPair[j]].macM = 1;
                }
            };
            for (const Stmt &stmt : b.stmts)
            {
                const Imm &x = b.imms[stmt.imm];
                if (stmt.fn == hPushMacEnd || stmt.fn == hTailQ)
                    need(x.j, false);
                else if (stmt.fn == hHalt)
                    for (uint32_t q = 0; q < x.fm.n; ++q)
                        need(x.fm.j[q], false);
                else if (stmt.fn == hFlagOp && (x.op == 0x18 || x.op == 0x1A || x.op == 0x1B))
                {
                    for (uint32_t q = 0; q < x.flag.nNear; ++q)
                        need(x.flag.nearJ[q], true);
                    need(x.flag.farJ, true);
                }
            }
        }
        // clean-operand summary (block_summary); req: the entry lanes relied on (vf00 aside)
        L128 top = L128::all(), bot;
        for (uint32_t i = 0; i < n; ++i)
        {
            const PairEffect e = pairEffect(L[i], U[i]);
            top = applyPair(top, e);
            bot = applyPair(bot, e);
        }
        const L128 keep = top & ~bot;
        const L128 req = used & ~L128::lanes(0);
        b.lanes = {{req.w[0], req.w[1]}, {bot.w[0], bot.w[1]}, {keep.w[0], keep.w[1]}};
        b.speculative = req.w[0] != 0u || req.w[1] != 0u;
        return true;
    }

    // ------------------------------------------------------------------------------------------------- x86-64 emitter
    enum Reg : int
    {
        RAX = 0, RCX = 1, RDX = 2, RBX = 3, RSP = 4, RBP = 5, RSI = 6, RDI = 7, R8 = 8, R9 = 9, R10 = 10, R11 = 11, R12 = 12,
        R13 = 13, R14 = 14, R15 = 15
    };
#if defined(_WIN32)
    constexpr int kArg0 = RCX, kArg1 = RDX, kArg2 = R8;
#else
    constexpr int kArg0 = RDI, kArg1 = RSI, kArg2 = RDX;
#endif
    struct Asm
    {
        std::vector<uint8_t> c;
        void b(uint8_t x) { c.push_back(x); }
        void d32(uint32_t v) { for (int i = 0; i < 4; ++i) b(static_cast<uint8_t>(v >> (i * 8))); }
        void q64(uint64_t v) { for (int i = 0; i < 8; ++i) b(static_cast<uint8_t>(v >> (i * 8))); }
        void rex(bool w, int reg, int rm, bool force = false)
        {
            const uint8_t v = static_cast<uint8_t>(0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0) | ((rm & 8) ? 1 : 0));
            if (v != 0x40 || force)
                b(v);
        }
        void modrm(int mod, int reg, int rm) { b(static_cast<uint8_t>((mod << 6) | ((reg & 7) << 3) | (rm & 7))); }
        // [base + disp32]
        void mem(int reg, int base, int32_t disp)
        {
            modrm(2, reg, base);
            if ((base & 7) == RSP)
                b(0x24); // SIB: base only
            d32(static_cast<uint32_t>(disp));
        }
        void push(int r) { if (r & 8) b(0x41); b(static_cast<uint8_t>(0x50 + (r & 7))); }
        void pop(int r) { if (r & 8) b(0x41); b(static_cast<uint8_t>(0x58 + (r & 7))); }
        void movRR(int dst, int src) { rex(true, src, dst); b(0x89); modrm(3, src, dst); }
        void movRR32(int dst, int src) { rex(false, src, dst); b(0x89); modrm(3, src, dst); }
        void movRI64(int r, uint64_t v) { rex(true, 0, r); b(static_cast<uint8_t>(0xB8 + (r & 7))); q64(v); }
        void movRM(int dst, int base, int32_t disp) { rex(true, dst, base); b(0x8B); mem(dst, base, disp); }
        void lea(int dst, int base, int32_t disp) { rex(true, dst, base); b(0x8D); mem(dst, base, disp); }
        void callR(int r) { if (r & 8) b(0x41); b(0xFF); modrm(3, 2, r); }
        void jmpR(int r) { if (r & 8) b(0x41); b(0xFF); modrm(3, 4, r); }
        void subRsp(uint32_t v) { b(0x48); b(0x81); modrm(3, 5, RSP); d32(v); }
        void addRsp(uint32_t v) { b(0x48); b(0x81); modrm(3, 0, RSP); d32(v); }
        void testEaxEax() { b(0x85); b(0xC0); }
        void testRaxRax() { b(0x48); b(0x85); b(0xC0); }
        void movEaxImm(uint32_t v) { b(0xB8); d32(v); }
        void orEaxImm(uint32_t v) { b(0x0D); d32(v); }
        // rel32 jumps: returns the position of the displacement to patch
        size_t jcc(uint8_t cc) { b(0x0F); b(static_cast<uint8_t>(0x80 | cc)); d32(0); return c.size() - 4; }
        size_t jmp() { b(0xE9); d32(0); return c.size() - 4; }
        void patch(size_t at, size_t target)
        {
            const int32_t rel = static_cast<int32_t>(static_cast<int64_t>(target) - static_cast<int64_t>(at + 4));
            std::memcpy(c.data() + at, &rel, 4);
        }
        void call(const void *fn)
        {
            movRI64(RAX, reinterpret_cast<uint64_t>(fn));
            callR(RAX);
        }
    };
    constexpr uint8_t CC_Z = 0x4, CC_NZ = 0x5;

    // executable memory, never freed: one reserved 1 GB address range committed read-write-execute 1 MB at a time, so a block
    // can tell with one range check that the next block's code is JIT code too (it then jumps past that block's prologue
    // and keeps its frame and registers, see emit). If the range cannot be reserved or is full, separate 1 MB chunks
    // outside it (those blocks are entered through their prologue).
    class CodeArena
    {
    public:
        static constexpr size_t kReserve = size_t(1) << 30;
        static constexpr size_t kStep = size_t(1) << 20;
        CodeArena()
        {
#if defined(_WIN32)
            m_base = static_cast<uint8_t *>(VirtualAlloc(nullptr, kReserve, MEM_RESERVE, PAGE_NOACCESS));
#else
            void *p = mmap(nullptr, kReserve, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            m_base = p == MAP_FAILED ? nullptr : static_cast<uint8_t *>(p);
#endif
            m_cur = m_committed = m_base;
        }
        void *put(const std::vector<uint8_t> &code)
        {
            const size_t size = (code.size() + 15u) & ~size_t(15);
            uint8_t *at = nullptr;
            if (m_base && static_cast<size_t>(m_committed - m_cur) < size)
            {
                const size_t grow = (std::max(size, kStep) + kStep - 1u) / kStep * kStep;
                if (static_cast<size_t>(m_base + kReserve - m_committed) >= grow && commit(m_committed, grow))
                {
                    m_committed += grow;
                    m_total += grow;
                }
            }
            if (m_base && static_cast<size_t>(m_committed - m_cur) >= size)
            {
                at = m_cur;
                m_cur += size;
            }
            else
            {
                if (!m_out || static_cast<size_t>(m_outEnd - m_out) < size)
                {
                    const size_t chunk = std::max(size, kStep);
#if defined(_WIN32)
                    void *p = VirtualAlloc(nullptr, chunk, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
                    void *p = mmap(nullptr, chunk, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                    if (p == MAP_FAILED)
                        p = nullptr;
#endif
                    if (!p)
                        return nullptr;
                    m_out = static_cast<uint8_t *>(p);
                    m_outEnd = m_out + chunk;
                    m_total += chunk;
                }
                at = m_out;
                m_out += size;
            }
            std::memcpy(at, code.data(), code.size());
#if defined(_WIN32)
            FlushInstructionCache(GetCurrentProcess(), at, code.size());
#endif
            return at;
        }
        size_t reserved() const { return m_total; }
        // the reserved range: code there is JIT code (fast chaining)
        uint64_t lo() const { return reinterpret_cast<uint64_t>(m_base); }
        uint32_t span() const { return m_base ? static_cast<uint32_t>(kReserve) : 0u; }

    private:
        static bool commit(uint8_t *at, size_t bytes)
        {
#if defined(_WIN32)
            return VirtualAlloc(at, bytes, MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr;
#else
            return mprotect(at, bytes, PROT_READ | PROT_WRITE | PROT_EXEC) == 0;
#endif
        }
        uint8_t *m_base = nullptr, *m_cur = nullptr, *m_committed = nullptr;
        uint8_t *m_out = nullptr, *m_outEnd = nullptr; // chunks outside the range
        size_t m_total = 0;
    };

    // ------------------------------------------------------------------------------------------------- inline tier
    // x86 SSE / integer code for the statements, instruction for instruction what their helper does (the helpers stay the
    // reference: GOW_VU1X_INLINE=0 runs them, tests/vu1_x64_fuzz_test.cpp compares both, docs/research/vu1-x64-jit.md has
    // the list). Statements without an inline form (EFU / XGKICK / exact-engine call-outs, flag reads that can reach the
    // flags of an earlier block, D/T exits that are enabled) call their helper. Registers in every block: rbx = ctx,
    // rbp = the constant table below, r12 = frame, r13 = next pc, r14 = VU1State, r15 = VU data; xmm0 = blend mask /
    // temporary, xmm1-xmm5 temporaries, eax / ecx / edx integer temporaries. Legacy SSE memory operands need 16-byte
    // alignment: the constant table and the frame are aligned, VU registers and VU memory are read with movups only.
    bool inlineEnabled()
    {
        static const bool on = [] { const char *v = std::getenv("GOW_VU1X_INLINE"); return !(v && v[0] == '0'); }();
        return on;
    }

    alignas(16) const uint32_t kConst[][4] = {
        {0x7F800000u, 0x7F800000u, 0x7F800000u, 0x7F800000u}, // C_EXP: exponent mask
        {0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u}, // C_SIGN
        {0x7F7FFFFFu, 0x7F7FFFFFu, 0x7F7FFFFFu, 0x7F7FFFFFu}, // C_FMAX: FLT_MAX bits
        {0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu, 0x7FFFFFFFu}, // C_ABS: abs mask, also INT_MAX (FTOI saturation)
        {0x7F7FFFFEu, 0x7F7FFFFEu, 0x7F7FFFFEu, 0x7F7FFFFEu}, // C_LIM: madd limit (below FLT_MAX)
        {0xFF7FFFFFu, 0xFF7FFFFFu, 0xFF7FFFFFu, 0xFF7FFFFFu}, // C_NFMAX: -FLT_MAX
        {0x4F000000u, 0x4F000000u, 0x4F000000u, 0x4F000000u}, // C_TWO31: 2^31 (FTOI saturation threshold)
        {0x3D800000u, 0x3D800000u, 0x3D800000u, 0x3D800000u}, // C_ITOF4: 1/16
        {0x39800000u, 0x39800000u, 0x39800000u, 0x39800000u}, // C_ITOF12: 1/4096
        {0x38000000u, 0x38000000u, 0x38000000u, 0x38000000u}, // C_ITOF15: 1/32768
        {0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u}, // C_FTOI0: 1
        {0x41800000u, 0x41800000u, 0x41800000u, 0x41800000u}, // C_FTOI4: 16
        {0x45800000u, 0x45800000u, 0x45800000u, 0x45800000u}, // C_FTOI12: 4096
        {0x47000000u, 0x47000000u, 0x47000000u, 0x47000000u}, // C_FTOI15: 32768
        {0x0C040800u, 0x0E060A02u, 0x0D050901u, 0x0F070B03u}, // C_REV4: kRev4 as bytes (SSE lane mask -> DEST order)
    };
    enum ConstIdx : int32_t
    {
        C_EXP = 0, C_SIGN = 16, C_FMAX = 32, C_ABS = 48, C_LIM = 64, C_NFMAX = 80, C_TWO31 = 96, C_ITOF4 = 112, C_ITOF12 = 128,
        C_ITOF15 = 144, C_FTOI0 = 160, C_FTOI4 = 176, C_FTOI12 = 192, C_FTOI15 = 208, C_REV4 = 224
    };
    static_assert(std::bit_cast<uint32_t>(1.0f / 16.0f) == 0x3D800000u && std::bit_cast<uint32_t>(1.0f / 4096.0f) == 0x39800000u &&
                  std::bit_cast<uint32_t>(1.0f / 32768.0f) == 0x38000000u && std::bit_cast<uint32_t>(16.0f) == 0x41800000u &&
                  std::bit_cast<uint32_t>(4096.0f) == 0x45800000u && std::bit_cast<uint32_t>(32768.0f) == 0x47000000u &&
                  std::bit_cast<uint32_t>(2147483648.0f) == 0x4F000000u, "vu1x constant table");
    constexpr int XMM0 = 0, XMM1 = 1, XMM2 = 2, XMM3 = 3, XMM4 = 4, XMM5 = 5, XMM14 = 14, XMM15 = 15;
    constexpr uint8_t CC_L = 0xC, CC_GE = 0xD, CC_LE = 0xE, CC_G = 0xF, CC_E = 0x4, CC_NE = 0x5, CC_P = 0xA;

    // a memory operand: [base + disp32] or [base + index * scale + disp32]
    struct Mem
    {
        int base;
        int32_t disp;
        int index = -1;
        int scale = 1;
    };
    // AVX (VEX.128 encodings, three-operand forms) when the CPU and OS support it; GOW_VU1X_AVX=0: legacy SSE only. Both
    // give the same bits (the same IEEE operations under the same MXCSR); tests compare them.
    bool avxEnabled()
    {
        static const bool on = [] {
            const char *v = std::getenv("GOW_VU1X_AVX");
            if (v && v[0] == '0')
                return false;
#if defined(_MSC_VER)
            int r[4];
            __cpuid(r, 1);
            return (r[2] & (1 << 28)) && (r[2] & (1 << 27)) && (_xgetbv(0) & 6u) == 6u;
#else
            return __builtin_cpu_supports("avx") != 0;
#endif
        }();
        return on;
    }

    bool fmaEnabled()
    {
        static const bool on = [] {
            if (!avxEnabled())
                return false;
            const char *v = std::getenv("GOW_VU1X_FMA");
            if (v && v[0] == '0')
                return false;
#if defined(_MSC_VER)
            int r[4];
            __cpuid(r, 1);
            return (r[2] & (1 << 12)) != 0;
#else
            return __builtin_cpu_supports("fma") != 0;
#endif
        }();
        return on;
    }

    // the encoder: [legacy prefix] [REX] opcode bytes, ModRM (+ SIB) and disp32 / a register operand. With AVX the SSE
    // methods emit the VEX form of the same instruction (two-operand semantics: the destination is also the first source);
    // the v* methods are the three-operand forms (AVX only).
    struct E
    {
        Asm &a;
        bool avx = false;
        void addr(int reg, const Mem &mm)
        {
            if (mm.index < 0)
                a.mem(reg, mm.base, mm.disp);
            else
            {
                const int sc = mm.scale == 8 ? 3 : mm.scale == 4 ? 2 : mm.scale == 2 ? 1 : 0;
                a.modrm(2, reg, 4);
                a.b(static_cast<uint8_t>((sc << 6) | ((mm.index & 7) << 3) | (mm.base & 7)));
                a.d32(static_cast<uint32_t>(mm.disp));
            }
        }
        void m(uint8_t pre, bool w, std::initializer_list<uint8_t> opc, int reg, const Mem &mm)
        {
            if (pre)
                a.b(pre);
            const uint8_t rex = static_cast<uint8_t>(0x40 | (w ? 8 : 0) | ((reg & 8) ? 4 : 0) | (mm.index >= 0 && (mm.index & 8) ? 2 : 0) |
                                                     ((mm.base & 8) ? 1 : 0));
            if (rex != 0x40)
                a.b(rex);
            for (const uint8_t o : opc)
                a.b(o);
            addr(reg, mm);
        }
        void r(uint8_t pre, bool w, std::initializer_list<uint8_t> opc, int reg, int rm)
        {
            if (pre)
                a.b(pre);
            a.rex(w, reg, rm);
            for (const uint8_t o : opc)
                a.b(o);
            a.modrm(3, reg, rm);
        }
        // VEX: 3-byte prefix C4 (R X B inverted, map), (W, vvvv inverted, L = 0, pp), then the opcode. opc as the legacy
        // form: {0x0F, op}, {0x0F, 0x38, op} or {0x0F, 0x3A, op}. vreg: the extra source (NDS), 0 when unused (1111).
        uint8_t vexPrefix(uint8_t pre, std::initializer_list<uint8_t> opc, int reg, int vreg, int index, int base)
        {
            const uint8_t *o = opc.begin();
            const int map = opc.size() == 3 ? (o[1] == 0x38 ? 2 : 3) : 1;
            const int pp = pre == 0x66 ? 1 : pre == 0xF3 ? 2 : pre == 0xF2 ? 3 : 0;
            a.b(0xC4);
            a.b(static_cast<uint8_t>(((reg & 8) ? 0 : 0x80) | ((index >= 0 && (index & 8)) ? 0 : 0x40) | ((base & 8) ? 0 : 0x20) | map));
            a.b(static_cast<uint8_t>(((~vreg & 15) << 3) | pp));
            return o[opc.size() - 1];
        }
        void vm(uint8_t pre, std::initializer_list<uint8_t> opc, int reg, int vreg, const Mem &mm)
        {
            a.b(vexPrefix(pre, opc, reg, vreg, mm.index, mm.base));
            addr(reg, mm);
        }
        void vr(uint8_t pre, std::initializer_list<uint8_t> opc, int reg, int vreg, int rm)
        {
            a.b(vexPrefix(pre, opc, reg, vreg, -1, rm));
            a.modrm(3, reg, rm);
        }
        // an SSE instruction: nds = the VEX form reads the destination as its first source
        void sr(uint8_t pre, std::initializer_list<uint8_t> opc, int d, int s, bool nds) { if (avx) vr(pre, opc, d, nds ? d : 0, s); else r(pre, false, opc, d, s); }
        void sm(uint8_t pre, std::initializer_list<uint8_t> opc, int d, const Mem &mm, bool nds) { if (avx) vm(pre, opc, d, nds ? d : 0, mm); else m(pre, false, opc, d, mm); }
        // SSE
        void movupsL(int x, const Mem &mm) { sm(0, {0x0F, 0x10}, x, mm, false); }
        void movupsS(const Mem &mm, int x) { sm(0, {0x0F, 0x11}, x, mm, false); }
        void movssL(int x, const Mem &mm) { sm(0xF3, {0x0F, 0x10}, x, mm, false); }
        void movssS(const Mem &mm, int x) { sm(0xF3, {0x0F, 0x11}, x, mm, false); }
        void movaps(int d, int s) { sr(0, {0x0F, 0x28}, d, s, false); }
        void ps(uint8_t op, int d, int s) { sr(0, {0x0F, op}, d, s, true); }               // 54 and 56 or 57 xor 58 add 59 mul 5C sub 5D min 5F max 14 unpcklps 15 unpckhps
        void psM(uint8_t op, int d, const Mem &mm) { sm(0, {0x0F, op}, d, mm, true); }
        void pd(uint8_t op, int d, int s) { sr(0x66, {0x0F, op}, d, s, true); }            // 76 pcmpeqd 66 pcmpgtd EB por EF pxor DB pand
        void pdM(uint8_t op, int d, const Mem &mm) { sm(0x66, {0x0F, op}, d, mm, true); }
        void pmaxsd(int d, int s) { sr(0x66, {0x0F, 0x38, 0x3D}, d, s, true); }
        void ptest(int d, int s) { sr(0x66, {0x0F, 0x38, 0x17}, d, s, false); }
        void cmpps(int d, int s, uint8_t pred) { sr(0, {0x0F, 0xC2}, d, s, true); a.b(pred); } // 1 lt, 2 le
        void shufps(int d, int s, uint8_t imm) { sr(0, {0x0F, 0xC6}, d, s, true); a.b(imm); }
        void blendps(int d, int s, uint8_t imm) { sr(0x66, {0x0F, 0x3A, 0x0C}, d, s, true); a.b(imm); }
        void blendvpsM(int d, const Mem &mm) // mask: xmm0
        {
            if (avx) { vm(0x66, {0x0F, 0x3A, 0x4A}, d, d, mm); a.b(0x00); }
            else m(0x66, false, {0x0F, 0x38, 0x14}, d, mm);
        }
        void pblendvb(int d, int s) // mask: xmm0
        {
            if (avx) { vr(0x66, {0x0F, 0x3A, 0x4C}, d, d, s); a.b(0x00); }
            else r(0x66, false, {0x0F, 0x38, 0x10}, d, s);
        }
        void cvtdq2ps(int d, int s) { sr(0, {0x0F, 0x5B}, d, s, false); }
        void cvttps2dq(int d, int s) { sr(0xF3, {0x0F, 0x5B}, d, s, false); }
        void ss(uint8_t op, int d, int s) { sr(0xF3, {0x0F, op}, d, s, true); }            // 5E divss 51 sqrtss
        void ucomiss(int d, int s) { sr(0, {0x0F, 0x2E}, d, s, false); }
        void movmskps(int gp, int x) { sr(0, {0x0F, 0x50}, gp, x, false); }
        void pmovmskb(int gp, int x) { sr(0x66, {0x0F, 0xD7}, gp, x, false); }
        void movdToX(int x, int gp) { sr(0x66, {0x0F, 0x6E}, x, gp, false); }
        // AVX three-operand forms: d = s1 op s2
        void v3(uint8_t pre, uint8_t op, int d, int s1, int s2) { vr(pre, {0x0F, op}, d, s1, s2); }
        void v3M(uint8_t pre, uint8_t op, int d, int s1, const Mem &mm) { vm(pre, {0x0F, op}, d, s1, mm); }
        void vblendvps(int d, int s1, const Mem &mm, int mask) { vm(0x66, {0x0F, 0x3A, 0x4A}, d, s1, mm); a.b(static_cast<uint8_t>(mask << 4)); }
        void vpblendvb(int d, int s1, int s2, int mask) { vr(0x66, {0x0F, 0x3A, 0x4C}, d, s1, s2); a.b(static_cast<uint8_t>(mask << 4)); }
        void vblendpsM(int d, int s1, const Mem &mm, uint8_t imm) { vm(0x66, {0x0F, 0x3A, 0x0C}, d, s1, mm); a.b(imm); }
        void vcmppsM(int d, int s1, const Mem &mm, uint8_t pred) { vm(0, {0x0F, 0xC2}, d, s1, mm); a.b(pred); }
        void vbroadcastssM(int x, const Mem &mm) { vm(0x66, {0x0F, 0x38, 0x18}, x, 0, mm); }
        void vshufps(int d, int s1, int s2, uint8_t imm) { vr(0, {0x0F, 0xC6}, d, s1, s2); a.b(imm); }
        // FMA3 (VEX.128.66.0F38.W0): d = s1 * s2 + d (0xB8) / d = d - s1 * s2 (0xBC)
        void vfmadd231ps(int d, int s1, int s2) { vr(0x66, {0x0F, 0x38, 0xB8}, d, s1, s2); }
        void vfnmadd231ps(int d, int s1, int s2) { vr(0x66, {0x0F, 0x38, 0xBC}, d, s1, s2); }
        // integer
        void ld32(int reg, const Mem &mm) { m(0, false, {0x8B}, reg, mm); }
        void st32(const Mem &mm, int reg) { m(0, false, {0x89}, reg, mm); }
        void ld64(int reg, const Mem &mm) { m(0, true, {0x8B}, reg, mm); }
        void st64(const Mem &mm, int reg) { m(0, true, {0x89}, reg, mm); }
        void st32i(const Mem &mm, uint32_t v) { m(0, false, {0xC7}, 0, mm); a.d32(v); }
        void movzx8(int reg, const Mem &mm) { m(0, false, {0x0F, 0xB6}, reg, mm); }
        void movzx16(int reg, const Mem &mm) { m(0, false, {0x0F, 0xB7}, reg, mm); }
        void movsx16(int reg, const Mem &mm) { m(0, false, {0x0F, 0xBF}, reg, mm); }
        void movsx16R(int d, int s) { r(0, false, {0x0F, 0xBF}, d, s); }
        void movzx8R(int d, int s) { r(0, false, {0x0F, 0xB6}, d, s); } // s: al / cl / dl
        void alu32i(int digit, int reg, int32_t v) { r(0, false, {0x81}, digit, reg); a.d32(static_cast<uint32_t>(v)); } // 0 add 1 or 4 and 5 sub 7 cmp
        void alu32(uint8_t op, int rm, int reg) { r(0, false, {op}, reg, rm); }           // op rm, reg: 01 add 09 or 21 and 29 sub 31 xor 39 cmp 85 test
        void alu64(uint8_t op, int rm, int reg) { r(0, true, {op}, reg, rm); }
        void alu32M(uint8_t op, int reg, const Mem &mm) { m(0, false, {op}, reg, mm); }   // op reg, [m]: 03 add 0B or 23 and 2B sub
        void alu64M(uint8_t op, int reg, const Mem &mm) { m(0, true, {op}, reg, mm); }
        void testi(int reg, uint32_t v) { r(0, false, {0xF7}, 0, reg); a.d32(v); }
        void shl32(int reg, uint8_t n) { r(0, false, {0xC1}, 4, reg); a.b(n); }
        // gow-native-pc (patch 88): the encodings the inlined chain edge needs on top of the statement emitter's
        void shr32(int reg, uint8_t n) { r(0, false, {0xC1}, 5, reg); a.b(n); }
        void not64(int reg) { r(0, true, {0xF7}, 2, reg); }
        void testAlAl() { a.b(0x84); a.b(0xC0); }
        void imul64i(int dst, int src, int32_t v) { r(0, true, {0x69}, dst, src); a.d32(static_cast<uint32_t>(v)); }
        void inc64(const Mem &mm) { m(0, true, {0xFF}, 0, mm); }
        void inc32(const Mem &mm) { m(0, false, {0xFF}, 0, mm); }
        void add64i(int reg, int32_t v) // 83 /0 imm8 (sign-extended)
        {
            a.rex(true, 0, reg);
            a.b(0x83);
            a.modrm(3, 0, reg);
            a.b(static_cast<uint8_t>(v));
        }
        void setcc(uint8_t cc, int reg8) { r(0, false, {0x0F, static_cast<uint8_t>(0x90 | cc)}, 0, reg8); }
        void cmov(uint8_t cc, int d, int s) { r(0, false, {0x0F, static_cast<uint8_t>(0x40 | cc)}, d, s); }
        void movi32(int reg, uint32_t v) { if (reg & 8) a.b(0x41); a.b(static_cast<uint8_t>(0xB8 + (reg & 7))); a.d32(v); }
    };

    int32_t vfOff(uint32_t r) { return static_cast<int32_t>(offsetof(VU1State, vf) + r * 16u); }
    int32_t viOff(uint32_t r) { return static_cast<int32_t>(offsetof(VU1State, vi) + r * 4u); }
    Mem vfM(uint32_t r, uint32_t lane = 0) { return {R14, vfOff(r) + static_cast<int32_t>(lane * 4u)}; }
    Mem viM(uint32_t r) { return {R14, viOff(r)}; }
    Mem stM(size_t off) { return {R14, static_cast<int32_t>(off)}; }
    Mem ctxM(size_t off) { return {RBX, static_cast<int32_t>(off)}; }
    Mem frM(size_t off) { return {R12, static_cast<int32_t>(off)}; }
    Mem cM(int32_t c) { return {RBP, c}; }
    Mem frQ(uint32_t j) { return frM(offsetof(Frame, q) + j * 16u); }
    Mem frMac(uint32_t j) { return frM(offsetof(Frame, m) + j * 4u); }
    Mem frClip(uint32_t j) { return frM(offsetof(Frame, c) + j * 4u); }
    Mem frVib(uint32_t j) { return frM(offsetof(Frame, vib) + j * 4u); }

    // R = nrm(R) (vu1n::nrm): lanes with exponent 255 become +-FLT_MAX. Uses xmm0, xmm3.
    void emitNrm(E &e, int r)
    {
        if (e.avx)
        {
            e.v3M(0x66, 0xDB, XMM0, r, cM(C_EXP));      // vpand
            e.v3M(0x66, 0x76, XMM0, XMM0, cM(C_EXP));   // vpcmpeqd: exponent == 255
            e.v3M(0x66, 0xDB, XMM3, r, cM(C_SIGN));
            e.v3M(0x66, 0xEB, XMM3, XMM3, cM(C_FMAX));  // sign | 0x7F7FFFFF
            e.vpblendvb(r, r, XMM3, XMM0);
            return;
        }
        e.movaps(XMM0, r);
        e.psM(0x54, XMM0, cM(C_EXP));
        e.pdM(0x76, XMM0, cM(C_EXP));          // exponent == 255
        e.movaps(XMM3, r);
        e.psM(0x54, XMM3, cM(C_SIGN));
        e.psM(0x56, XMM3, cM(C_FMAX));         // sign | 0x7F7FFFFF
        e.pblendvb(r, XMM3);
    }
    // R = qnorm(R) per lane (vu1n::qnorm / qfinish): exponent 0 -> signed zero, exponent 255 -> +-FLT_MAX. Uses xmm0, xmm3.
    void emitQnorm(E &e, int r)
    {
        if (e.avx)
        {
            e.v3M(0x66, 0xDB, XMM0, r, cM(C_EXP));
            e.v3(0x66, 0xEF, XMM3, XMM3, XMM3);
            e.v3(0x66, 0x76, XMM0, XMM0, XMM3);         // exponent == 0
            e.v3M(0x66, 0xDB, XMM3, r, cM(C_SIGN));
            e.vpblendvb(r, r, XMM3, XMM0);
            emitNrm(e, r);
            return;
        }
        e.movaps(XMM0, r);
        e.psM(0x54, XMM0, cM(C_EXP));
        e.pd(0xEF, XMM3, XMM3);
        e.pd(0x76, XMM0, XMM3);                // exponent == 0
        e.movaps(XMM3, r);
        e.psM(0x54, XMM3, cM(C_SIGN));
        e.pblendvb(r, XMM3);
        emitNrm(e, r);
    }
    // stf<M>: lanes of M (SSE order) of xmm r into the operand; M = 0 stores nothing. Uses xmm4.
    void emitStf(E &e, const Mem &mm, int r, uint32_t mask)
    {
        if (mask == 15u)
            e.movupsS(mm, r);
        else if (mask != 0u && e.avx) // the lanes outside the mask from memory
        {
            e.vblendpsM(XMM4, r, mm, static_cast<uint8_t>(~mask & 15u));
            e.movupsS(mm, XMM4);
        }
        else if (mask != 0u)
        {
            e.movupsL(XMM4, mm);
            e.blendps(XMM4, r, static_cast<uint8_t>(mask));
            e.movupsS(mm, XMM4);
        }
    }
    // stf<M> into a resident register instead of memory (patch 78, ACC in xmm15): the lanes outside the mask keep their
    // value, the masked ones come from r (vu1n::accw<M> in the generator).
    void emitStfReg(E &e, int d, int r, uint32_t mask)
    {
        if (mask == 15u)
            e.movaps(d, r);
        else if (mask != 0u)
            e.blendps(d, r, static_cast<uint8_t>(mask));
    }
    // rax = VU data address of quadword eax: r15 + ((eax * 16) & n.mask)
    void emitQaddr(E &e)
    {
        e.shl32(RAX, 4);
        e.alu32M(0x23, RAX, ctxM(offsetof(VU1NativeCtx, mask)));
        e.alu64(0x01, RAX, R15);
    }
    // vi[reg] = sx16(vi[reg] + delta)
    void emitViStep(E &e, uint32_t reg, int32_t delta)
    {
        e.ld32(RAX, viM(reg));
        e.alu32i(0, RAX, delta);
        e.movsx16R(RAX, RAX);
        e.st32(viM(reg), RAX);
    }
    void emitCallHelper(Asm &a, HelperFn fn, const Imm &k)
    {
        a.movRR(kArg0, RBX);
        a.movRR(kArg1, R12);
        a.movRI64(kArg2, reinterpret_cast<uint64_t>(&k));
        a.call(reinterpret_cast<const void *>(fn));
    }

    // Code out of the straight line (rare paths), emitted after the block's return: a jump from `from` lands there, the
    // helper runs the whole statement, and the code continues at `resume`.
    struct Cold
    {
        size_t from, resume;
        HelperFn fn;
        const Imm *k;
    };
    // per statement: VF registers it reads normalised (ldn) and VF registers it may write (all: a helper)
    struct Use
    {
        uint32_t ldn = 0, writes = 0;
    };
    struct Ctx
    {
        Asm &a;
        E e;
        std::vector<Cold> cold;
        uint32_t workingClipOff;
        uint32_t codeMask = 0x3FFFu;
        const std::vector<Use> *use = nullptr;
        size_t idx = 0;      // the statement being emitted
        uint32_t cached = 0; // VF registers whose nrm() value is in frame.nv
        int32_t fwd = -1;    // patch 79: the VF register whose last written value is still in xmm14
        bool trackMac = true;
        bool fastClip = false;
    };
    // patch 79: reads of the forwarded register come from xmm14 instead of the memory the store just wrote.
    void emitVfRead(Ctx &cx, int x, uint32_t r)
    {
        if (vfFwd() && cx.fwd == static_cast<int32_t>(r))
            cx.e.movaps(x, XMM14);
        else
            cx.e.movupsL(x, vfM(r));
    }
    // patch 79: a VF store that also maintains the forwarding register (whole-register writes only; any other write
    // to the register drops the cached value, whatever the mask).
    void emitVfStore(Ctx &cx, const Mem &m, int src, uint32_t mask, uint32_t r)
    {
        emitStf(cx.e, m, src, mask);
        if (!vfFwd())
            return;
        if (cx.fwd == static_cast<int32_t>(r))
            cx.fwd = -1;
        if (mask == 15u)
        {
            cx.e.movaps(XMM14, src);
            cx.fwd = static_cast<int32_t>(r);
        }
    }
    // x = ldn(vf[r]) (vu1n::ldn), from frame.nv when an earlier statement left it there; stored there when a later
    // statement reads the register normalised again before anything writes it. Uses xmm0, xmm3.
    void loadNorm(Ctx &cx, int x, uint32_t r)
    {
        const uint32_t bit = 1u << r;
        const Mem nv = frM(offsetof(Frame, nv) + r * 16u);
        if (cx.cached & bit)
        {
            cx.e.movupsL(x, nv);
            return;
        }
        cx.e.movupsL(x, vfM(r));
        emitNrm(cx.e, x);
        const std::vector<Use> &use = *cx.use;
        if (use[cx.idx].writes & bit)
            return;
        for (size_t t = cx.idx + 1; t < use.size(); ++t)
        {
            if (use[t].ldn & bit)
            {
                cx.e.movupsS(nv, x);
                cx.cached |= bit;
                return;
            }
            if (use[t].writes & bit)
                return;
        }
    }

    // Operand load for a statement: ldn (normalised, cached in frame.nv) normally, a raw vf read in fast mode.
    void emitLoad(Ctx &cx, int x, uint32_t r)
    {
        if (fastMode())
        {
            emitVfRead(cx, x, r);
            return;
        }
        loadNorm(cx, x, r);
    }

    // m{i} = macValRt(q{i}, m) (vu1n::macValRt) from the frame. Uses xmm1-xmm3, eax, ecx, edx.
    void emitMacVal(E &e, const Imm &k)
    {
        const int32_t m = k.m;
        e.movupsL(XMM1, frQ(k.i));
        if (e.avx)
            e.v3M(0, 0x54, XMM2, XMM1, cM(C_ABS));
        else
        {
            e.movaps(XMM2, XMM1);
            e.psM(0x54, XMM2, cM(C_ABS));     // |b|
        }
        e.pd(0xEF, XMM3, XMM3);
        e.pd(0x76, XMM3, XMM2);                // |b| == 0
        e.movmskps(RAX, XMM3);
        e.alu32i(4, RAX, m);                   // z
        e.movmskps(RCX, XMM1);
        e.alu32i(4, RCX, m);                   // sign
        if (e.avx)
            e.v3M(0, 0x54, XMM3, XMM1, cM(C_EXP));
        else
        {
            e.movaps(XMM3, XMM1);
            e.psM(0x54, XMM3, cM(C_EXP));
        }
        e.pdM(0x76, XMM3, cM(C_EXP));          // exponent 255
        e.pdM(0x76, XMM2, cM(C_FMAX));         // |b| == FLT_MAX (round-toward-zero overflow)
        e.pd(0xEB, XMM3, XMM2);
        e.movmskps(RDX, XMM3);
        e.alu32i(4, RDX, m);                   // overflow
        e.movzx8(RAX, {RBP, C_REV4, RAX, 1});
        e.movzx8(RCX, {RBP, C_REV4, RCX, 1});
        e.movzx8(RDX, {RBP, C_REV4, RDX, 1});
        e.shl32(RCX, 4);
        e.shl32(RDX, 12);
        e.alu32(0x09, RAX, RCX);
        e.alu32(0x09, RAX, RDX);
        e.st32(frMac(k.i), RAX);
    }

    bool emitFmac(Ctx &cx, const Imm &k)
    {
        E &e = cx.e;
        Asm &a = cx.a;
        if (k.aNorm)                            // a = ld / ldn (vf[fs])
            emitLoad(cx, XMM1, k.fs);
        else
            emitVfRead(cx, XMM1, k.fs);
        switch (k.src)
        {
        case S_BC:
            if (!k.bNorm && e.avx)
            {
                if (vfFwd() && cx.fwd == static_cast<int32_t>(k.ft))
                    e.vshufps(XMM2, XMM14, XMM14, static_cast<uint8_t>(k.bc * 0x55u));
                else
                    e.vbroadcastssM(XMM2, vfM(k.ft, k.bc));
            }
            else
            {
                if (k.bNorm)
                    emitLoad(cx, XMM2, k.ft);
                else
                    emitVfRead(cx, XMM2, k.ft);
                e.shufps(XMM2, XMM2, static_cast<uint8_t>(k.bc * 0x55u));
            }
            break;
        case S_Q:
        case S_I:
            if (e.avx)
                e.vbroadcastssM(XMM2, stM(k.src == S_Q ? offsetof(VU1State, q) : offsetof(VU1State, i)));
            else
            {
                e.movssL(XMM2, stM(k.src == S_Q ? offsetof(VU1State, q) : offsetof(VU1State, i)));
                e.shufps(XMM2, XMM2, 0x00);
            }
            break;
        default:
            if (k.bNorm)
                emitLoad(cx, XMM2, k.ft);
            else
                emitVfRead(cx, XMM2, k.ft);
            break;
        }
        static const bool s_forceClamp = []()
        {
            const char *v = std::getenv("BASARA_VU1_FMAC_CLAMP");
            return v && v[0] == '1';
        }();
        const bool doClamp = k.clamp && (!fastMode() || s_forceClamp);
        const bool directAcc = fastMode() && k.store && k.toAcc && accReg() && k.m == 15u &&
                               !doClamp && !(k.mac && (k.qNeed || k.macM));
        bool slow = false;
        size_t slowAt = 0;
        switch (k.op)
        {
        case K_ADD:
            if (directAcc && e.avx) { e.v3(0, 0x58, XMM15, XMM1, XMM2); return true; }
            e.ps(0x58, XMM1, XMM2);
            break;
        case K_SUB:
            if (directAcc && e.avx) { e.v3(0, 0x5C, XMM15, XMM1, XMM2); return true; }
            e.ps(0x5C, XMM1, XMM2);
            break;
        case K_MUL:
            if (directAcc && e.avx) { e.v3(0, 0x59, XMM15, XMM1, XMM2); return true; }
            e.ps(0x59, XMM1, XMM2);
            break;
        case K_MAX:
            if (directAcc && e.avx) { e.v3(0, 0x5F, XMM15, XMM1, XMM2); return true; }
            e.ps(0x5F, XMM1, XMM2);
            break;
        case K_MINI:
            if (directAcc && e.avx) { e.v3(0, 0x5D, XMM15, XMM1, XMM2); return true; }
            e.ps(0x5D, XMM1, XMM2);
            break;
        case K_MADD:
        case K_MSUB:
            if (fastMode()) // patch 60 + Pass 6: plain a * b +/- acc, FMA3 in-place when available
            {
                if (fmaEnabled())
                {
                    if (directAcc)
                    {
                        if (k.op == K_MADD) e.vfmadd231ps(XMM15, XMM1, XMM2);
                        else e.vfnmadd231ps(XMM15, XMM1, XMM2);
                        return true;
                    }
                    if (accReg())
                        e.movaps(XMM5, XMM15);
                    else
                        e.movupsL(XMM5, stM(offsetof(VU1State, acc)));
                    if (k.op == K_MADD) e.vfmadd231ps(XMM5, XMM1, XMM2);
                    else e.vfnmadd231ps(XMM5, XMM1, XMM2);
                    e.movaps(XMM1, XMM5);
                    break;
                }
                e.ps(0x59, XMM1, XMM2);                               // p = a * b
                if (accReg())                                         // patch 78: resident accumulator
                    e.movaps(XMM5, XMM15);
                else
                    e.movupsL(XMM5, stM(offsetof(VU1State, acc)));
                e.ps(k.op == K_MADD ? 0x58 : 0x5C, XMM5, XMM1);       // r = acc +/- p
                e.movaps(XMM1, XMM5);
                break;
            }
            // vu1n::madd: p = a * b; r = acc +/- p; any lane of p or r beyond 0x7F7FFFFE -> the helper (wide evaluation)
            e.ps(0x59, XMM1, XMM2);                                   // xmm1 = p
            if (accReg())
                e.movaps(XMM5, XMM15);
            else
                e.movupsL(XMM5, stM(offsetof(VU1State, acc)));
            e.ps(k.op == K_MADD ? 0x58 : 0x5C, XMM5, XMM1);           // xmm5 = r
            // hot lanes: max(|p|, |r|) > limit (signed compare of non-negative bit patterns: the same lanes as the helper's
            // (|p| > limit) | (|r| > limit))
            if (e.avx)
            {
                e.v3M(0, 0x54, XMM0, XMM1, cM(C_ABS));
                e.v3M(0, 0x54, XMM3, XMM5, cM(C_ABS));
            }
            else
            {
                e.movaps(XMM0, XMM1);
                e.psM(0x54, XMM0, cM(C_ABS));
                e.movaps(XMM3, XMM5);
                e.psM(0x54, XMM3, cM(C_ABS));
            }
            e.pmaxsd(XMM0, XMM3);
            e.pdM(0x66, XMM0, cM(C_LIM));                             // pcmpgtd
            e.ptest(XMM0, XMM0);
            slowAt = a.jcc(CC_NZ);
            slow = true;
            e.movaps(XMM1, XMM5);
            break;
        default:
            return false;
        }
        if (k.mac && k.qNeed)
            e.movupsS(frQ(k.i), XMM1);                                // q{i}: unclamped
        if (doClamp)
        {
            e.psM(0x5F, XMM1, cM(C_NFMAX));
            e.psM(0x5D, XMM1, cM(C_FMAX));
        }
        if (k.store)
        {
            if (k.toAcc && accReg()) // patch 78: ACC destination merges into the resident value
                emitStfReg(e, XMM15, XMM1, k.m);
            else if (k.toAcc)
                emitStf(e, stM(offsetof(VU1State, acc)), XMM1, k.m);
            else
                emitVfStore(cx, vfM(k.fd), XMM1, k.m, k.fd); // patch 79: keeps the result for the following reads
        }
        if (slow)
        {
            cx.cold.push_back({slowAt, a.c.size(), hFmac, &k}); // the whole statement from the unchanged state
            cx.fwd = -1; // the slow path runs the helper, which may write any VF register
        }
        if (k.mac && k.macM)
            emitMacVal(e, k);
        return true;
    }

    // ITOF / FTOI / ABS (vu1n::itof / ftoi / absOp)
    void emitConvert(Ctx &cx, const Imm &k, InlineKind kind)
    {
        E &e = cx.e;
        if (kind == IN_ITOF)
        {
            e.movupsL(XMM1, vfM(k.fs));
            e.cvtdq2ps(XMM1, XMM1);
            if (k.shift)
                e.psM(0x59, XMM1, cM(k.shift == 4 ? C_ITOF4 : k.shift == 12 ? C_ITOF12 : C_ITOF15));
            emitVfStore(cx, vfM(k.ft), XMM1, k.m, k.ft);
            return;
        }
        emitLoad(cx, XMM1, k.fs);
        if (kind == IN_ABS)
        {
            e.psM(0x54, XMM1, cM(C_ABS));
            emitVfStore(cx, vfM(k.ft), XMM1, k.m, k.ft);
            return;
        }
        e.psM(0x5F, XMM1, cM(C_NFMAX));                               // clampv
        e.psM(0x5D, XMM1, cM(C_FMAX));
        e.psM(0x59, XMM1, cM(k.shift == 0 ? C_FTOI0 : k.shift == 4 ? C_FTOI4 : k.shift == 12 ? C_FTOI12 : C_FTOI15));
        if (e.avx)
            e.vcmppsM(XMM0, XMM1, cM(C_TWO31), 0x0D);                 // v >= 2^31 (GE_OS; no NaN here)
        else
        {
            e.movupsL(XMM0, cM(C_TWO31));
            e.cmpps(XMM0, XMM1, 2);                                   // 2^31 <= v
        }
        e.cvttps2dq(XMM2, XMM1);
        e.blendvpsM(XMM2, cM(C_ABS));                                 // -> INT_MAX
        emitVfStore(cx, vfM(k.ft), XMM2, k.m, k.ft);
    }

    // c{i} = clipVal(s, fs, ft, prev) (vu1n::clipVal)
    void emitClip(Ctx &cx, const Imm &k)
    {
        E &e = cx.e;
        emitLoad(cx, XMM1, k.fs);                                     // v
        emitLoad(cx, XMM2, k.ft);
        e.shufps(XMM2, XMM2, 0xFF);
        e.psM(0x54, XMM2, cM(C_ABS));                                 // w = |t.w|
        if (e.avx)
        {
            e.v3M(0, 0x57, XMM3, XMM2, cM(C_SIGN));                   // -w
            e.vr(0, {0x0F, 0xC2}, XMM4, XMM2, XMM1);                  // w < v
            e.a.b(1);
            e.cmpps(XMM1, XMM3, 1);                                   // v < -w
            e.v3(0, 0x14, XMM0, XMM4, XMM1);                          // [gt.x lt.x gt.y lt.y]
        }
        else
        {
            e.movaps(XMM3, XMM2);
            e.psM(0x57, XMM3, cM(C_SIGN));                            // -w
            e.movaps(XMM4, XMM2);
            e.cmpps(XMM4, XMM1, 1);                                   // w < v
            e.cmpps(XMM1, XMM3, 1);                                   // v < -w
            e.movaps(XMM0, XMM4);
            e.ps(0x14, XMM0, XMM1);                                   // [gt.x lt.x gt.y lt.y]
        }
        e.movmskps(RAX, XMM0);
        e.ps(0x15, XMM4, XMM1);                                       // [gt.z lt.z gt.w lt.w]
        e.movmskps(RCX, XMM4);
        e.alu32i(4, RCX, 3);
        e.shl32(RCX, 4);
        e.alu32(0x09, RAX, RCX);
        if (k.prevClip >= 0)
            e.ld32(RCX, frClip(static_cast<uint32_t>(k.prevClip)));
        else
        {
            e.ld64(RCX, ctxM(offsetof(VU1NativeCtx, vu)));
            e.ld32(RCX, {RCX, static_cast<int32_t>(cx.workingClipOff)}); // VU1NativeAccess::clipChain
        }
        e.shl32(RCX, 6);
        e.alu32(0x09, RAX, RCX);
        e.alu32i(4, RAX, 0xFFFFFF);
        e.st32(frClip(k.i), RAX);
    }

    // flag ops (hFlagOp). False when the source can be a flag of an earlier block (the helper reads the flag rings).
    bool emitFlag(Ctx &cx, const Imm &k)
    {
        E &e = cx.e;
        Asm &a = cx.a;
        const uint32_t imm24 = static_cast<uint32_t>(k.imm) & 0xFFFFFFu;
        if (k.op == 0x11) // FCSET
        {
            e.st32i(frClip(k.i), imm24);
            return true;
        }
        if (k.flag.farJ < 0 && !(cx.fastClip && k.flag.isClip))
            return false;
        // eax = flagValue(): the newest near writer whose latency has passed at this pair's issue cycle, else the far one
        const auto src = [&](uint32_t j) { return k.flag.isClip ? frClip(j) : frMac(j); };
        std::vector<size_t> done;
        if (k.flag.nNear)
            e.ld64(RDX, ctxM(offsetof(VU1NativeCtx, cyc)));
        for (uint32_t q = 0; q < k.flag.nNear; ++q)
        {
            const uint32_t j = k.flag.nearJ[q];
            e.movzx8(RAX, {RDX, static_cast<int32_t>(k.flag.i)});
            e.movzx8(RCX, {RDX, static_cast<int32_t>(j)});
            e.alu32(0x29, RAX, RCX);
            e.alu32i(7, RAX, static_cast<int32_t>(kFlat));
            const size_t notYet = a.jcc(CC_L);
            e.ld32(RAX, src(j));
            done.push_back(a.jmp());
            a.patch(notYet, a.c.size());
        }
        if (k.flag.farJ >= 0)
            e.ld32(RAX, src(static_cast<uint32_t>(k.flag.farJ)));
        else
        {
            e.ld64(RCX, ctxM(offsetof(VU1NativeCtx, vu)));
            e.ld32(RAX, {RCX, static_cast<int32_t>(cx.workingClipOff)});
        }
        for (const size_t at : done)
            a.patch(at, a.c.size());
        const auto setVi = [&](uint32_t reg, uint8_t cc) {
            e.setcc(cc, RAX);
            e.movzx8R(RAX, RAX);
            e.st32(viM(reg), RAX);
        };
        switch (k.op)
        {
        case 0x10: e.alu32i(4, RAX, 0xFFFFFF); e.alu32i(7, RAX, static_cast<int32_t>(imm24)); setVi(1, CC_E); break;   // FCEQ
        case 0x12: e.testi(RAX, imm24); setVi(1, CC_NE); break;                                                        // FCAND
        case 0x13: e.alu32i(1, RAX, static_cast<int32_t>(imm24)); e.alu32i(7, RAX, 0xFFFFFF); setVi(1, CC_E); break;  // FCOR
        case 0x18: // FMEQ
            e.alu32i(4, RAX, 0xFFFF);
            e.movzx16(RCX, viM(k.fs));
            e.alu32(0x39, RAX, RCX);
            setVi(k.ft, CC_E);
            break;
        case 0x1A: case 0x1B: // FMAND / FMOR
            e.movzx16(RCX, viM(k.fs));
            e.alu32(k.op == 0x1A ? 0x21 : 0x09, RAX, RCX);
            e.st32(viM(k.ft), RAX);
            break;
        case 0x1C: e.alu32i(4, RAX, 0xFFF); e.st32(viM(k.ft), RAX); break;                                             // FCGET
        default: return false;
        }
        return true;
    }

    // Q unit (vu1n::divOp / sqrtOp / rsqrtOp): xmm1 = numerator, xmm2 = denominator, both qnorm'ed
    void emitQOp(Ctx &cx, const Imm &k)
    {
        E &e = cx.e;
        Asm &a = cx.a;
        if (k.op == 0x39) // SQRT: q = qfinish(sqrt(|qnorm(ft.ftf)|))
        {
            e.movssL(XMM1, vfM(k.ft, k.ftf));
            emitQnorm(e, XMM1);
            e.psM(0x54, XMM1, cM(C_ABS));
            e.ss(0x51, XMM1, XMM1);
            emitQnorm(e, XMM1);
            e.movssS(stM(offsetof(VU1State, q)), XMM1);
            return;
        }
        e.movssL(XMM1, vfM(k.fs, k.fsf));
        emitQnorm(e, XMM1);
        e.movssL(XMM2, vfM(k.ft, k.ftf));
        emitQnorm(e, XMM2);
        if (k.op == 0x3A) // RSQRT: den = sqrt(|den|)
        {
            e.psM(0x54, XMM2, cM(C_ABS));
            e.ss(0x51, XMM2, XMM2);
        }
        e.pd(0xEF, XMM3, XMM3);
        e.ucomiss(XMM2, XMM3);
        const size_t ne = a.jcc(CC_NE);
        const size_t nan = a.jcc(CC_P);
        // den == 0: DIV -> sign(num) != sign(den) ? -FLT_MAX : FLT_MAX; RSQRT (den = sqrt >= 0) -> sign(num) ? -FLT_MAX : FLT_MAX
        if (k.op == 0x38)
            e.ps(0x57, XMM1, XMM2);
        e.psM(0x54, XMM1, cM(C_SIGN));
        e.psM(0x56, XMM1, cM(C_FMAX));
        const size_t fin = a.jmp();
        a.patch(ne, a.c.size());
        a.patch(nan, a.c.size());
        e.ss(0x5E, XMM1, XMM2);
        a.patch(fin, a.c.size());
        emitQnorm(e, XMM1);
        e.movssS(stM(offsetof(VU1State, q)), XMM1);
    }

    // the 0x40 special group (hSpecial); false: no inline form (XGKICK)
    bool emitSpecial(Ctx &cx, const Imm &k)
    {
        E &e = cx.e;
        switch (k.op)
        {
        case 0x31: // MR32
            e.movupsL(XMM1, vfM(k.fs));
            e.shufps(XMM1, XMM1, 0x39);
            emitVfStore(cx, vfM(k.ft), XMM1, k.m, k.ft);
            return true;
        case 0x36: // LQD
            if (k.fs)
                emitViStep(e, k.fs, -1);
            if (k.ft)
            {
                e.movzx16(RAX, viM(k.fs));
                emitQaddr(e);
                e.movupsL(XMM1, {RAX, 0});
                emitVfStore(cx, vfM(k.ft), XMM1, k.m, k.ft);
            }
            return true;
        case 0x37: // SQD
            if (k.ft)
                emitViStep(e, k.ft, -1);
            e.movzx16(RAX, viM(k.ft));
            emitQaddr(e);
            e.movupsL(XMM1, vfM(k.fs));
            emitStf(e, {RAX, 0}, XMM1, k.m);
            return true;
        case 0x38: case 0x39: case 0x3A:
            emitQOp(cx, k);
            return true;
        case 0x3C: // MTIR: vi[ft] = sx16(bits of vf[fs].fsf)
            e.movsx16(RAX, vfM(k.fs, k.fsf));
            e.st32(viM(k.ft), RAX);
            return true;
        case 0x3D: // MFIR: vf[ft] (m) = sx16(vi[fs]) as raw bits
            e.movsx16(RAX, viM(k.fs));
            e.movdToX(XMM1, RAX);
            e.shufps(XMM1, XMM1, 0x00);
            emitVfStore(cx, vfM(k.ft), XMM1, k.m, k.ft);
            return true;
        case 0x3E: // ILWR
            e.movzx16(RAX, viM(k.fs));
            emitQaddr(e);
            e.movsx16(RAX, {RAX, static_cast<int32_t>(k.comp * 4u)});
            e.st32(viM(k.ft), RAX);
            return true;
        case 0x3F: // ISWR
            e.movzx16(RAX, viM(k.fs));
            emitQaddr(e);
            e.movzx16(RCX, viM(k.ft));
            for (int c = 0; c < 4; ++c)
                if (k.dest & (8 >> c))
                    e.st32({RAX, c * 4}, RCX);
            return true;
        case 0x64: // MFP
            e.movssL(XMM1, stM(offsetof(VU1State, p)));
            e.shufps(XMM1, XMM1, 0x00);
            emitVfStore(cx, vfM(k.ft), XMM1, k.m, k.ft);
            return true;
        case 0x68: case 0x69: // XTOP / XITOP
            e.ld32(RAX, stM(k.op == 0x68 ? offsetof(VU1State, top) : offsetof(VU1State, itop)));
            e.alu32i(4, RAX, 0x3FF);
            e.st32(viM(k.ft), RAX);
            return true;
        default:
            return false;
        }
    }

    // branch pair: r13d = the next pc (hBranch + hNext), the link register written as hBranch does
    void emitBranch(Ctx &cx, const Imm &k)
    {
        E &e = cx.e;
        const uint32_t link = (k.pc + 16u) / 8u;
        const uint32_t target = static_cast<uint32_t>(k.imm);
        switch (k.op)
        {
        case 0x20: e.movi32(R13, target); return;
        case 0x21:
            if (k.ft)
                e.st32i(viM(k.ft), link);
            e.movi32(R13, target);
            return;
        case 0x24: case 0x25:
            e.movzx16(RAX, viM(k.fs));
            e.shl32(RAX, 3);
            e.alu32i(4, RAX, static_cast<int32_t>(cx.codeMask));
            e.r(0, false, {0x89}, RAX, R13); // mov r13d, eax
            if (k.op == 0x25 && k.ft)
                e.st32i(viM(k.ft), link);
            return;
        default:
            break;
        }
        e.movsx16(RAX, k.useVibFs ? frVib(k.i) : viM(k.fs));
        uint8_t cc;
        if (k.op == 0x28 || k.op == 0x29)
        {
            e.movsx16(RCX, k.useVibFt ? frVib(k.i) : viM(k.ft));
            e.alu32(0x39, RAX, RCX);
            cc = k.op == 0x28 ? CC_E : CC_NE;
        }
        else
        {
            e.alu32(0x85, RAX, RAX);
            cc = k.op == 0x2C ? CC_L : k.op == 0x2D ? CC_G : k.op == 0x2E ? CC_LE : CC_GE;
        }
        e.movi32(R13, k.endPc);
        e.movi32(RDX, target);
        e.cmov(cc, R13, RDX);
    }

    // flag ring push at the block end (VU1NativeAccess::pushMacRaw / pushClipTail), ring in rdx, its next slot in eax
    void emitRingPush(Ctx &cx, const Imm &k, bool clip)
    {
        E &e = cx.e;
        if (clip) // m_workingClip = c{j}
        {
            e.ld32(RAX, frClip(k.j));
            e.ld64(RCX, ctxM(offsetof(VU1NativeCtx, vu)));
            e.st32({RCX, static_cast<int32_t>(cx.workingClipOff)}, RAX);
            if (cx.fastClip)
                return;
        }
        e.ld64(RDX, ctxM(clip ? offsetof(VU1NativeCtx, clipRing) : offsetof(VU1NativeCtx, macRing)));
        e.ld32(RAX, {RDX, static_cast<int32_t>(offsetof(VU1FlagRing, next))});
        // evict: slot 4 = slot next
        e.r(0, false, {0x89}, RAX, RCX); // mov ecx, eax
        e.shl32(RCX, 4);
        const int32_t raw = static_cast<int32_t>(offsetof(VU1FlagRing, raw)), value = static_cast<int32_t>(offsetof(VU1FlagRing, value));
        const int32_t mask = static_cast<int32_t>(offsetof(VU1FlagRing, mask)), tail = static_cast<int32_t>(offsetof(VU1FlagRing, tail));
        const int32_t issue = static_cast<int32_t>(offsetof(VU1FlagRing, issue));
        e.movupsL(XMM0, {RDX, raw, RCX, 1});
        e.movupsS({RDX, raw + 64}, XMM0);
        e.ld32(RCX, {RDX, value, RAX, 4});
        e.st32({RDX, value + 16}, RCX);
        e.ld32(RCX, {RDX, mask, RAX, 4});
        e.st32({RDX, mask + 16}, RCX);
        e.ld64(RCX, {RDX, tail, RAX, 8});
        e.st64({RDX, tail + 32}, RCX);
        // issue = n.start + cyc[j]
        e.ld64(RCX, ctxM(offsetof(VU1NativeCtx, cyc)));
        e.movzx8(RCX, {RCX, static_cast<int32_t>(k.j)});
        e.alu64M(0x03, RCX, ctxM(offsetof(VU1NativeCtx, start)));
        e.st64({RDX, issue, RAX, 8}, RCX);
        if (clip)
        {
            e.ld32(RCX, frClip(k.j));
            e.st32({RDX, value, RAX, 4}, RCX);
            e.st32i({RDX, mask, RAX, 4}, 0u);
        }
        else
        {
            e.movupsL(XMM0, frQ(k.j));
            e.r(0, false, {0x89}, RAX, RCX);
            e.shl32(RCX, 4);
            e.movupsS({RDX, raw, RCX, 1}, XMM0);
            e.st32i({RDX, mask, RAX, 4}, k.m);
        }
        if (k.hasTail)
            e.ld64(RCX, ctxM(offsetof(VU1NativeCtx, tail)));
        else
            e.alu32(0x31, RCX, RCX);
        e.st64({RDX, tail, RAX, 8}, RCX);
        e.alu32i(0, RAX, 1);
        e.alu32i(4, RAX, 3);
        e.st32({RDX, static_cast<int32_t>(offsetof(VU1FlagRing, next))}, RAX);
    }

    bool emitInline(Ctx &cx, const Imm &k, InlineKind kind)
    {
        E &e = cx.e;
        switch (kind)
        {
        case IN_FMAC:
            return emitFmac(cx, k);
        case IN_MOVE: // stf<m>(vf[ft], ld(vf[fs]))
            e.movupsL(XMM1, vfM(k.fs));
            emitVfStore(cx, vfM(k.ft), XMM1, k.m, k.ft);
            return true;
        case IN_LQ: // vf[ft] <- data[(vi[fs] + imm) * 16 & mask]
            e.ld32(RAX, viM(k.fs));
            e.alu32i(0, RAX, k.imm);
            emitQaddr(e);
            e.movupsL(XMM1, {RAX, 0});
            emitVfStore(cx, vfM(k.ft), XMM1, k.m, k.ft);
            return true;
        case IN_SQ: // data[(vi[ft] + imm) * 16 & mask] <- vf[fs]
            e.ld32(RAX, viM(k.ft));
            e.alu32i(0, RAX, k.imm);
            emitQaddr(e);
            e.movupsL(XMM1, vfM(k.fs));
            emitStf(e, {RAX, 0}, XMM1, k.m);
            return true;
        case IN_LQI: // if ft: vf[ft] <- data[(u16)vi[fs]]; if fs: vi[fs] = sx16(vi[fs] + 1)
            if (k.ft)
            {
                e.movzx16(RAX, viM(k.fs));
                emitQaddr(e);
                e.movupsL(XMM1, {RAX, 0});
                emitVfStore(cx, vfM(k.ft), XMM1, k.m, k.ft);
            }
            if (k.fs)
                emitViStep(e, k.fs, 1);
            return true;
        case IN_SQI: // data[(u16)vi[ft]] <- vf[fs]; if ft: vi[ft] = sx16(vi[ft] + 1)
            e.movzx16(RAX, viM(k.ft));
            emitQaddr(e);
            e.movupsL(XMM1, vfM(k.fs));
            emitStf(e, {RAX, 0}, XMM1, k.m);
            if (k.ft)
                emitViStep(e, k.ft, 1);
            return true;
        case IN_ILW: // vi[ft] = ldWord(qaddr(vi[fs] + imm), comp)
            e.ld32(RAX, viM(k.fs));
            e.alu32i(0, RAX, k.imm);
            emitQaddr(e);
            e.movsx16(RAX, {RAX, static_cast<int32_t>(k.comp * 4u)});
            e.st32(viM(k.ft), RAX);
            return true;
        case IN_ISW: // stWords(qaddr(vi[fs] + imm), vi[ft], dest)
            e.ld32(RAX, viM(k.fs));
            e.alu32i(0, RAX, k.imm);
            emitQaddr(e);
            e.movzx16(RCX, viM(k.ft));
            for (int c = 0; c < 4; ++c)
                if (k.dest & (8 >> c))
                    e.st32({RAX, c * 4}, RCX);
            return true;
        case IN_IADDIU: case IN_ISUBIU: case IN_IADDI: // vi[ft] = sx16(vi[fs] +/- imm)
            e.ld32(RAX, viM(k.fs));
            e.alu32i(0, RAX, kind == IN_ISUBIU ? -k.imm : k.imm);
            e.movsx16R(RAX, RAX);
            e.st32(viM(k.ft), RAX);
            return true;
        case IN_IADD: case IN_ISUB: case IN_IAND: case IN_IOR: // vi[fd] = vi[fs] op vi[ft] (sx16 for add / sub)
            e.ld32(RAX, viM(k.fs));
            e.alu32M(kind == IN_IADD ? 0x03 : kind == IN_ISUB ? 0x2B : kind == IN_IAND ? 0x23 : 0x0B, RAX, viM(k.ft));
            if (kind == IN_IADD || kind == IN_ISUB)
                e.movsx16R(RAX, RAX);
            e.st32(viM(k.fd), RAX);
            return true;
        case IN_ISET: // s.i = qnorm(immediate), folded now
        {
            float imm;
            std::memcpy(&imm, &k.lower, 4);
            e.st32i(stM(offsetof(VU1State, i)), std::bit_cast<uint32_t>(qnorm(imm)));
            return true;
        }
        case IN_ITOF: case IN_FTOI: case IN_ABS:
            emitConvert(cx, k, kind);
            return true;
        case IN_CLIP:
            emitClip(cx, k);
            return true;
        case IN_FLAG:
            return emitFlag(cx, k);
        case IN_SPECIAL:
            return emitSpecial(cx, k);
        case IN_BACKUP: // vib{i} = vi[fs]
            e.ld32(RAX, viM(k.fs));
            e.st32(frVib(k.i), RAX);
            return true;
        case IN_BRANCH:
            emitBranch(cx, k);
            return true;
        case IN_TAILQ: // n.tail->q[k] = q{j}
            e.ld64(RAX, ctxM(offsetof(VU1NativeCtx, tail)));
            e.movupsL(XMM0, frQ(k.j));
            e.movupsS({RAX, static_cast<int32_t>(offsetof(VU1FlagTail, q) + k.k * 16u)}, XMM0);
            return true;
        case IN_TAILC: // n.tail->c[k] = c{j}
            e.ld64(RAX, ctxM(offsetof(VU1NativeCtx, tail)));
            e.ld32(RCX, frClip(k.j));
            e.st32({RAX, static_cast<int32_t>(offsetof(VU1FlagTail, c) + k.k * 4u)}, RCX);
            return true;
        case IN_PUSHMAC:
            emitRingPush(cx, k, false);
            return true;
        case IN_PUSHCLIP:
            emitRingPush(cx, k, true);
            return true;
        default:
            return false;
        }
    }

    constexpr uint32_t kFrameOffset = 32; // Windows shadow space below the frame (unused on System V, same layout)
    constexpr uint32_t kStackBytes = (kFrameOffset + sizeof(Frame) + 15u) & ~15u;
    static_assert(kStackBytes + 8u < 4096, "a larger frame needs stack probes on Windows");

    // prologue: 6 pushes + 8 bytes keep rsp 16-byte aligned (entry rsp = 8 mod 16); the same bytes in every block
    void emitPrologue(Asm &a)
    {
        a.push(RBX); a.push(RBP); a.push(R12); a.push(R13); a.push(R14); a.push(R15);
        a.subRsp(kStackBytes + 8u);
        a.movRR(RBX, kArg0);
        a.lea(R12, RSP, static_cast<int32_t>(kFrameOffset));
        a.movRM(R14, RBX, static_cast<int32_t>(offsetof(VU1NativeCtx, s)));
        a.movRM(R15, RBX, static_cast<int32_t>(offsetof(VU1NativeCtx, data)));
        a.movRI64(RBP, reinterpret_cast<uint64_t>(&kConst[0][0]));
        if (accReg()) // patch 78: park the caller's xmm15, then load the accumulator into it
        {
            E e{a, avxEnabled()};
            e.movupsS(frM(offsetof(Frame, accSave)), XMM15);
            e.movupsL(XMM15, stM(offsetof(VU1State, acc)));
        }
        if (vfFwd()) // patch 79: park the caller's xmm14 (the forwarding register)
        {
            E e{a, avxEnabled()};
            e.movupsS(frM(offsetof(Frame, fwdSave)), XMM14);
        }
    }
    uint32_t prologueSize()
    {
        static const uint32_t size = [] { Asm a; emitPrologue(a); return static_cast<uint32_t>(a.c.size()); }();
        return size;
    }

    // gow-native-pc (patch 88): GOW_VU1_BLOCKCODE=1 inlines the exit/entry bookkeeping of VU1NativeAccess::chain into the
    // block that ends here, for the successor it is about to take, instead of calling chainFn: one C++ call, one slot
    // lookup (ns.slots[pc >> 3], two cache lines) and a second indirect jump less per transition. The emitted code does
    // the same stores with the same values, and checks all of chain()'s conditions first, so a failed check can fall
    // back to chainFn with the state untouched (chainFn then runs exactly as without this switch). Emitted with r13d =
    // next pc; on success control continues in the successor's body (the frame the chain already shares), on failure at
    // the returned label (the caller's chainFn sequence).
    //
    // Left to chainFn: entry-flag readers (they need prepareBlockTiming), blocks that start an FDIV/EFU operation
    // (scalarStart), self loops (chain()'s own fastSelf path), non-JIT successors (they need a normal call) and the
    // diagnostic modes (per-op statistics).
    size_t emitBlockCodeEdge(Ctx &cx, uint64_t arenaLo, uint32_t arenaSpan, size_t bodyStart, bool allowFastSelf)
    {
        static const bool s_exactEnv = []()
        {
            const char *v = std::getenv("BASARA_VU1_EXACT");
            return v && v[0] == '1';
        }();
        const bool fastEdge = fastMode() && !s_exactEnv && !cx.trackMac && cx.fastClip;
        const VU1NativeEdgeOffsets &o = VU1NativeAccess::edgeOffsets();
        Asm &a = cx.a;
        E &e = cx.e;
        const auto m = [](int base, uint32_t off) { return Mem{base, static_cast<int32_t>(off)}; };
        // Only the scratch registers of both ABIs (rax, rcx, rdx, r8-r11): rdi / rsi are callee-saved on Windows x64 and
        // the caller (runNative / chainFn) keeps its state in them, so a block must not touch them. r9 = the successor's
        // slot, r10 = vu, r11 = ns; the pc / node values are recomputed from r13 after the two call-outs.
        std::vector<size_t> slow; // jumps to the fallback entry (the ordinary chainFn sequence)
        const auto bail = [&](uint8_t cc) { slow.push_back(a.jcc(cc)); };
        const int32_t codeMaskImm = static_cast<int32_t>(cx.codeMask);
        const int32_t pcMaskImm = static_cast<int32_t>(cx.codeMask & ~7u);
        const int32_t slotMaskImm = static_cast<int32_t>((cx.codeMask & ~7u) << 4);
        // ---- checks: nothing is written before the last of them --------------------------------------------------
        if (fastEdge)
        {
            e.ld64(R10, m(RBX, o.ctxVu));                                                      // R10 = vu
            e.movzx8(RAX, m(RBX, o.ctxChain)); a.testEaxEax(); bail(CC_E);                     // n.chain
            e.ld32(RAX, m(RBX, o.ctxDepth)); e.alu32i(7, RAX, static_cast<int32_t>(o.maxDepth)); bail(0x3);
            e.movzx8(RAX, m(R10, o.vuStop)); a.testEaxEax(); bail(CC_NE);                      // stop requested
            e.ld64(RCX, m(RBX, o.ctxSlot));                                                    // RCX = curSlot
            e.ld64(RDX, m(RBX, o.ctxStart));                                                   // RDX = start
            e.movzx16(RAX, m(RCX, o.slIdleEnd));
            e.alu64(0x01, RDX, RAX);                                                           // RDX = end = start + idleEnd
            e.ld64(RAX, m(RBX, o.ctxContext));                                                 // RAX = stepCtx
            e.alu64M(0x3B, RDX, m(RAX, o.scBudgetEnd)); bail(0x3);                             // end >= budgetEnd
            a.movRR32(R8, R13); e.alu32i(4, R8, pcMaskImm);                                    // R8 = pc = next & pcMask
            e.alu32M(0x3B, R8, m(RBX, o.ctxPc));
            if (allowFastSelf)
            {
                const size_t notSelf = a.jcc(CC_NE);
                e.st64(m(R10, o.vuCycle), RDX);
                e.st64(m(RBX, o.ctxStart), RDX);
                e.movzx16(R8, m(RCX, o.slPairs));
                e.ld64(RAX, m(RBX, o.ctxPairs)); e.alu64(0x01, RAX, R8); e.st64(m(RBX, o.ctxPairs), RAX);
                e.inc64(m(RBX, o.ctxBlocks));
                e.inc32(m(RBX, o.ctxDepth));
                a.movRR32(RAX, R13); e.alu32i(4, RAX, codeMaskImm); e.st32(m(R14, o.statePc), RAX);
                a.patch(a.jmp(), bodyStart);
                a.patch(notSelf, a.c.size());
            }
            else
            {
                bail(CC_E);
            }
            a.movRR32(R9, R8); e.alu32i(0, R9, 8);                                             // R9 = pc + 8
            e.alu32M(0x3B, R9, m(RAX, o.scCodeSize)); bail(0x7);                               // pc + 8 > codeSize
            e.ld64(R11, m(R10, o.vuNative));                                                   // R11 = ns
            a.lea(R9, R11, static_cast<int32_t>(o.nsSlots));
            a.movRR32(RAX, R8); e.shl32(RAX, 4); e.alu32i(4, RAX, slotMaskImm);
            e.alu64(0x01, R9, RAX);                                                            // R9 = &ns.slots[pc >> 3]
            e.ld64(RAX, m(R9, o.slFn)); a.testRaxRax(); bail(CC_E);                            // sl.fn == nullptr (covers !sl.known)
            a.movRR(R11, RAX); a.movRI64(R8, arenaLo); e.alu64(0x29, R11, R8);                 // fn - arenaLo
            e.movi32(R8, arenaSpan); e.alu64(0x39, R11, R8); bail(0x3);                        // JIT code only
            e.ld64(R11, m(R9, o.slTail)); e.alu64(0x85, R11, R11); bail(CC_NE);                // sl.tail != nullptr -> slow path
            // ---- commit bookkeeping and tail-jump directly to successor body ----
            e.st64(m(R10, o.vuCycle), RDX);
            e.movzx16(R8, m(RCX, o.slPairs));
            e.ld64(R11, m(RBX, o.ctxPairs)); e.alu64(0x01, R11, R8); e.st64(m(RBX, o.ctxPairs), R11);
            e.inc64(m(RBX, o.ctxBlocks));
            e.inc32(m(RBX, o.ctxDepth));
            a.movRR32(R8, R13); e.alu32i(4, R8, codeMaskImm); e.st32(m(R14, o.statePc), R8);
            e.ld64(R11, m(R9, o.slIdle)); e.st64(m(RBX, o.ctxCyc), R11);
            e.st64(m(RBX, o.ctxStart), RDX);
            e.st64(m(RBX, o.ctxSlot), R9);
            a.movRR32(R8, R13); e.alu32i(4, R8, pcMaskImm); e.st32(m(RBX, o.ctxPc), R8);
            e.add64i(RAX, static_cast<int32_t>(prologueSize()));
            a.jmpR(RAX);
            const size_t slowAt = a.c.size();
            for (size_t at : slow)
                a.patch(at, slowAt);
            return slowAt;
        }
        e.ld64(R10, m(RBX, o.ctxVu));                                                          // vu
        e.movzx8(RAX, m(RBX, o.ctxChain)); a.testEaxEax(); bail(CC_E);         // n.chain
        e.ld32(RAX, m(RBX, o.ctxDepth)); e.alu32i(7, RAX, static_cast<int32_t>(o.maxDepth));   // n.depth >= max
        bail(0x3);
        e.movzx8(RAX, m(R10, o.vuStop)); a.testEaxEax(); bail(CC_NE);          // stop requested
        a.movRR32(R8, R13); e.alu32i(4, R8, pcMaskImm);                                        // pc = next & pcMask
        e.alu32M(0x3B, R8, m(RBX, o.ctxPc));
        if (allowFastSelf && fastEdge)
        {
            const size_t notSelf = a.jcc(CC_NE);
            e.ld64(RAX, m(RBX, o.ctxSlot));
            e.ld64(RDX, m(RBX, o.ctxStart));
            e.movzx16(RCX, m(RAX, o.slIdleEnd));
            e.alu64(0x01, RDX, RCX);                                                           // end = start + idleEnd
            e.ld64(RCX, m(RBX, o.ctxContext));
            e.alu64M(0x3B, RDX, m(RCX, o.scBudgetEnd)); bail(0x3);                             // end >= budgetEnd
            e.st64(m(R10, o.vuCycle), RDX);
            e.st64(m(RBX, o.ctxStart), RDX);
            e.movzx16(R8, m(RAX, o.slPairs));
            e.ld64(RCX, m(RBX, o.ctxPairs)); e.alu64(0x01, RCX, R8); e.st64(m(RBX, o.ctxPairs), RCX);
            e.inc64(m(RBX, o.ctxBlocks));
            e.inc32(m(RBX, o.ctxDepth));
            a.movRR32(RAX, R13); e.alu32i(4, RAX, codeMaskImm); e.st32(m(R14, o.statePc), RAX);
            a.patch(a.jmp(), bodyStart);
            a.patch(notSelf, a.c.size());
        }
        else
        {
            bail(CC_E);                                                                        // same pc: fastSelf
        }
        e.ld64(RAX, m(RBX, o.ctxContext));
        a.movRR32(RDX, R8); e.alu32i(0, RDX, 8);                                               // pc + 8
        e.alu32M(0x3B, RDX, m(RAX, o.scCodeSize)); bail(0x7);                  // past the micro memory
        // the successor slot and its entry preconditions
        e.ld64(R11, m(R10, o.vuNative));                                                        // ns
        a.lea(R9, R11, static_cast<int32_t>(o.nsSlots));
        a.movRR32(RCX, R8); e.shl32(RCX, 4); e.alu32i(4, RCX, slotMaskImm);
        e.alu64(0x01, R9, RCX);                                                                // &ns.slots[pc >> 3]
        e.movzx8(RAX, m(R9, o.slKnown)); a.testEaxEax(); bail(CC_E);
        e.ld64(RAX, m(R9, o.slFn)); a.testEaxEax(); bail(CC_E);
        e.movzx8(RAX, m(R9, o.slReadsEntryFlags)); a.testEaxEax(); bail(CC_NE);
        e.ld64(RAX, m(R9, o.slFn)); a.movRI64(RCX, arenaLo); e.alu64(0x29, RAX, RCX);           // fn - arena lo
        e.movi32(RCX, arenaSpan); e.alu64(0x39, RAX, RCX); bail(0x3);          // JIT code only
        // clean lanes: the exact check only when some requested lane is not known clean
        e.ld64(RAX, m(R9, o.slLaneReq));
        e.ld64(RDX, m(RBX, o.ctxKnown0)); e.not64(RDX); e.alu64(0x23, RAX, RDX);                // need0
        e.ld64(RCX, m(R9, o.slLaneReq + 8u));
        e.ld64(RDX, m(RBX, o.ctxKnown1)); e.not64(RDX); e.alu64(0x23, RCX, RDX);                // need1
        a.movRR(RDX, RAX); e.alu64(0x09, RDX, RCX);
        const size_t noLanes = a.jcc(CC_E);
        // argument order: kArg0 is RCX on Windows, which holds need1 here, so it is loaded last
        a.movRR(kArg1, RAX); a.movRR(kArg2, RCX); a.movRR(kArg0, R14);
        a.call(reinterpret_cast<const void *>(&vu1n::lanesClean));
        a.b(0x84); a.b(0xC0);                                                                  // test al, al
        bail(CC_E);
        // the call clobbered every scratch register: rebuild what the rest reads, and count the check like chain()
        e.ld64(R10, m(RBX, o.ctxVu));
        e.ld64(R11, m(R10, o.vuNative));
        a.movRR32(R8, R13); e.alu32i(4, R8, pcMaskImm);
        a.lea(R9, R11, static_cast<int32_t>(o.nsSlots));
        a.movRR32(RCX, R8); e.shl32(RCX, 4); e.alu32i(4, RCX, slotMaskImm);
        e.alu64(0x01, R9, RCX);
        e.ld32(RAX, m(R11, o.nsLaneChecks)); e.alu32i(0, RAX, 1); e.st32(m(R11, o.nsLaneChecks), RAX);
        a.patch(noLanes, a.c.size());
        // the ending block's own exit facts: its idle timing and no FDIV/EFU start (finishBlockTiming then is one add)
        e.ld64(RAX, m(RBX, o.ctxSlot));
        e.ld64(RDX, m(RBX, o.ctxCyc));
        e.alu64M(0x3B, RDX, m(RAX, o.slIdle)); bail(CC_NE);
        e.movzx8(RCX, m(RAX, o.slScalarCount)); e.alu32(0x85, RCX, RCX); bail(CC_NE);
        e.ld64(RDX, m(RBX, o.ctxStart));
        e.movzx16(RCX, m(RAX, o.slIdleEnd));
        e.alu64(0x01, RDX, RCX);                                                               // end = start + idleEnd
        e.ld64(RAX, m(RBX, o.ctxContext));
        e.alu64M(0x3B, RDX, m(RAX, o.scBudgetEnd)); bail(0x3);                 // end >= budgetEnd
        // ---- the history entry finishBlockTiming writes, then m_cycle --------------------------------------------
        if (fastEdge)
        {
            e.st64(m(R10, o.vuCycle), RDX);
        }
        else
        {
            e.ld32(RAX, m(R11, o.nsHistNext));
            e.imul64i(RAX, RAX, static_cast<int32_t>(o.histSize));
            a.lea(RCX, R11, static_cast<int32_t>(o.nsHist));
            e.alu64(0x01, RAX, RCX);                                                               // &hist[histNext]
            e.ld64(RCX, m(RBX, o.ctxSlot));
            e.ld64(R8, m(RCX, o.slBt)); e.st64(m(RAX, o.hBt), R8);
            e.ld64(R8, m(RBX, o.ctxCyc)); e.st64(m(RAX, o.hCyc), R8);
            e.ld32(R8, m(RBX, o.ctxCycId)); e.st32(m(RAX, o.hCycId), R8);
            e.ld64(R8, m(RBX, o.ctxStart)); e.st64(m(RAX, o.hStart), R8);
            e.st64(m(RAX, o.hEnd), RDX);
            e.ld32(RAX, m(R11, o.nsHistNext)); e.alu32i(0, RAX, 1); e.alu32i(4, RAX, static_cast<int32_t>(o.histMask));
            e.st32(m(R11, o.nsHistNext), RAX);
            e.ld32(RAX, m(R11, o.nsHistCount)); e.alu32i(0, RAX, 1); e.st32(m(R11, o.nsHistCount), RAX);
            e.st64(m(R10, o.vuCycle), RDX);
            e.ld64(RAX, m(R11, o.vuNextCommit));
            e.alu64(0x39, RDX, RAX);
            const size_t noCommit = a.jcc(0x2);                                                    // jb: end < nextCommit
            a.movRR(kArg0, R10);                                                                   // commitDue(VU1Interpreter &)
            a.call(reinterpret_cast<const void *>(&VU1NativeAccess::commitDue));
            e.ld64(R10, m(RBX, o.ctxVu));
            e.ld64(R11, m(R10, o.vuNative));
            a.movRR32(R8, R13); e.alu32i(4, R8, pcMaskImm);
            a.lea(R9, R11, static_cast<int32_t>(o.nsSlots));
            a.movRR32(RCX, R8); e.shl32(RCX, 4); e.alu32i(4, RCX, slotMaskImm);
            e.alu64(0x01, R9, RCX);
            e.ld64(RCX, m(RBX, o.ctxSlot));
            e.ld64(RDX, m(RBX, o.ctxStart)); e.movzx16(R8, m(RCX, o.slIdleEnd)); e.alu64(0x01, RDX, R8);
            a.patch(noCommit, a.c.size());
        }
        // ---- counters and the successor's ctx, in chain()'s order -------------------------------------------------
        e.ld64(RCX, m(RBX, o.ctxSlot));
        e.movzx16(R8, m(RCX, o.slPairs));
        e.ld64(RAX, m(RBX, o.ctxPairs)); e.alu64(0x01, RAX, R8); e.st64(m(RBX, o.ctxPairs), RAX);
        e.inc64(m(RBX, o.ctxBlocks));
        e.inc32(m(RBX, o.ctxDepth)); // uint32: inc64 would also bump the bool/known0 that follow it
        a.movRR32(RAX, R13); e.alu32i(4, RAX, codeMaskImm); e.st32(m(R14, o.statePc), RAX);
        // known lanes: chain's "known |= need" then keep / gen; known | need is known | laneReq
        e.ld64(RAX, m(RBX, o.ctxKnown0));
        e.alu64M(0x0B, RAX, m(R9, o.slLaneReq)); e.alu64M(0x23, RAX, m(R9, o.slLaneKeep));
        e.alu64M(0x0B, RAX, m(R9, o.slLaneGen)); e.alu32i(1, RAX, 0xF);
        e.st64(m(RBX, o.ctxKnown0), RAX);
        e.ld64(RAX, m(RBX, o.ctxKnown1));
        e.alu64M(0x0B, RAX, m(R9, o.slLaneReq + 8u)); e.alu64M(0x23, RAX, m(R9, o.slLaneKeep + 8u));
        e.alu64M(0x0B, RAX, m(R9, o.slLaneGen + 8u));
        e.st64(m(RBX, o.ctxKnown1), RAX);
        e.ld64(RAX, m(R9, o.slIdle)); e.st64(m(RBX, o.ctxCyc), RAX);
        e.st32i(m(RBX, o.ctxCycId), 0u);
        e.st64(m(RBX, o.ctxStart), RDX);
        e.st64(m(RBX, o.ctxSlot), R9);
        a.movRR32(RAX, R13); e.alu32i(4, RAX, pcMaskImm); e.st32(m(RBX, o.ctxPc), RAX);
        // the flag tail chain() allocates at entry, when the successor has one
        e.ld64(RAX, m(R9, o.slTail));
        a.testRaxRax();
        const size_t noTail = a.jcc(CC_E);
        e.ld32(RCX, m(R11, o.nsHistNext));
        if (fastEdge)
        {
            a.movRR32(R8, RCX); e.alu32i(0, R8, 1); e.alu32i(4, R8, static_cast<int32_t>(o.histMask));
            e.st32(m(R11, o.nsHistNext), R8);
        }
        e.imul64i(RCX, RCX, static_cast<int32_t>(o.histSize));
        a.lea(R8, R11, static_cast<int32_t>(o.nsHist)); e.alu64(0x01, RCX, R8);
        a.lea(RCX, RCX, static_cast<int32_t>(o.hTail));
        e.st64(m(RCX, o.tDesc), RAX);
        e.ld64(R8, m(R9, o.slIdle)); e.st64(m(RCX, o.tCyc), R8);
        e.st64(m(RCX, o.tStart), RDX);
        e.st64(m(RBX, o.ctxTail), RCX);
        a.patch(noTail, a.c.size());
        // ---- into the successor's body, past its prologue ---------------------------------------------------------
        e.ld64(RAX, m(R9, o.slFn));
        e.add64i(RAX, static_cast<int32_t>(prologueSize()));
        a.jmpR(RAX);
        const size_t slowAt = a.c.size();
        for (size_t at : slow)
            a.patch(at, slowAt);
        return slowAt;
    }

    // arena: the reserved code range (lo, span) for the JIT -> JIT jump past the prologue
    std::vector<uint8_t> emit(const Block &blk, uint32_t workingClipOff, uint64_t arenaLo, uint32_t arenaSpan)
    {
        Asm a;
        // Avoid repeated byte-vector reallocations while emitting a new block.
        a.c.reserve(256u + blk.stmts.size() * 160u);
        Ctx cx{a, E{a, avxEnabled()}, {}, workingClipOff, blk.codeMask};
        cx.trackMac = blk.trackMac;
        cx.fastClip = blk.fastClip;
        const bool inl = inlineEnabled();
        emitPrologue(a);
        const size_t bodyStart = a.c.size();
        std::vector<size_t> toRet;
        bool branchInline = false;
        const size_t count = blk.stmts.size();
        // VF registers each statement reads normalised / may write (for the frame.nv cache, see loadNorm)
        std::vector<Use> use(count);
        for (size_t idx = 0; idx < count; ++idx)
        {
            const Stmt &st = blk.stmts[idx];
            const Imm &k = blk.imms[st.imm];
            Use &u = use[idx];
            const uint32_t ft = 1u << k.ft;
            switch (st.inl)
            {
            case IN_FMAC:
                u.ldn = (k.aNorm ? 1u << k.fs : 0u) | (k.bNorm ? ft : 0u);
                u.writes = k.store && !k.toAcc ? 1u << k.fd : 0u;
                break;
            case IN_CLIP: u.ldn = (1u << k.fs) | ft; break;
            case IN_FTOI: case IN_ABS: u.ldn = 1u << k.fs; u.writes = ft; break;
            case IN_ITOF: case IN_MOVE: case IN_LQ: case IN_LQI: u.writes = ft; break;
            case IN_SPECIAL: u.writes = (k.op == 0x31 || k.op == 0x36 || k.op == 0x3D || k.op == 0x64) ? ft : 0u; break;
            case IN_SQ: case IN_SQI: case IN_ILW: case IN_ISW: case IN_IADDIU: case IN_ISUBIU: case IN_IADDI: case IN_IADD:
            case IN_ISUB: case IN_IAND: case IN_IOR: case IN_ISET: case IN_FLAG: case IN_BACKUP: case IN_BRANCH: case IN_HALT:
            case IN_TAILQ: case IN_TAILC: case IN_PUSHMAC: case IN_PUSHCLIP: case IN_NEXT:
                break;
            default: u.writes = ~0u; break; // a helper: anything
            }
        }
        cx.use = &use;
        for (size_t idx = 0; idx < count; ++idx)
        {
            const Stmt &st = blk.stmts[idx];
            const Imm &k = blk.imms[st.imm];
            cx.idx = idx;
            if (inl)
            {
                if (st.inl == IN_NEXT) // r13d = next pc: set by the branch, else the block end
                {
                    if (!branchInline)
                        cx.e.movi32(R13, k.endPc);
                    continue;
                }
                if (st.inl == IN_HALT) // D/T exit: only when enabled, through the helper (flushes the flags, returns the end)
                {
                    cx.e.movzx8(RAX, stM(k.flagT ? offsetof(VU1State, tBitEnabled) : offsetof(VU1State, dBitEnabled)));
                    a.testEaxEax();
                    const size_t skip = a.jcc(CC_Z);
                    if (accReg()) // patch 78: the helper sees / updates state.acc
                        cx.e.movupsS(stM(offsetof(VU1State, acc)), XMM15);
                    emitCallHelper(a, st.fn, k);
                    if (accReg())
                        cx.e.movupsL(XMM15, stM(offsetof(VU1State, acc)));
                    cx.fwd = -1; // patch 79: the helper may write any VF register
                    toRet.push_back(a.jmp());
                    a.patch(skip, a.c.size());
                    continue;
                }
                if (st.inl != IN_NONE && emitInline(cx, k, st.inl))
                {
                    branchInline |= st.inl == IN_BRANCH;
                    cx.cached &= ~use[idx].writes;
                    continue;
                }
            }
            cx.cached = 0u; // a helper may write any VF register
            cx.fwd = -1;    // patch 79: and the forwarding register
            if (accReg())   // patch 78: exact-engine call-outs (and XGKICK) see / may update state.acc
                cx.e.movupsS(stM(offsetof(VU1State, acc)), XMM15);
            emitCallHelper(a, st.fn, k);
            if (accReg())
                cx.e.movupsL(XMM15, stM(offsetof(VU1State, acc)));
            if (st.exitIfNonZero)
            {
                a.testEaxEax();
                toRet.push_back(a.jcc(CC_NZ));
            }
            if (st.inl == IN_NEXT)
                a.movRR32(R13, RAX); // hNext's result
        }
        const auto epilogue = [&] {
            if (accReg()) // patch 78: the chain ends here: make state.acc authoritative and give the caller its xmm15 back
            {
                cx.e.movupsS(stM(offsetof(VU1State, acc)), XMM15);
                cx.e.movupsL(XMM15, frM(offsetof(Frame, accSave)));
            }
            if (vfFwd()) // patch 79: give the caller its xmm14 back
                cx.e.movupsL(XMM14, frM(offsetof(Frame, fwdSave)));
            a.addRsp(kStackBytes + 8u);
            a.pop(R15); a.pop(R14); a.pop(R13); a.pop(R12); a.pop(RBP); a.pop(RBX);
        };
        if (blk.ebit)
            a.movEaxImm(kVu1nEnded | blk.endPc);
        else
        {
            // r13d = next pc; the next block's code when chain() allows it, as a tail jump
            // gow-native-pc (patch 88): with GOW_VU1_BLOCKCODE=1 the common transition is emitted here; its failed checks
            // fall through to the chainFn sequence right below, which is the unmodified path.
            if (blockCode() && arenaSpan != 0u && !vu1op::enabled())
                emitBlockCodeEdge(cx, arenaLo, arenaSpan, bodyStart, !blk.readsEntry && !blk.hasTail);
            a.movRR(kArg0, RBX);
            a.movRR32(kArg1, R13);
            a.call(reinterpret_cast<const void *>(&VU1NativeAccess::chainFn));
            a.testRaxRax();
            const size_t noChain = a.jcc(CC_Z);
            // Same block: chainFn has completed exit/entry bookkeeping once. Reuse the frame and jump to its body.
            // lea rdx, [rip + block start] works before the code arena address is assigned.
            a.b(0x48); a.b(0x8D); a.b(0x15);
            a.d32(static_cast<uint32_t>(-static_cast<int32_t>(a.c.size() + 4u)));
            a.b(0x48); a.b(0x39); a.b(0xD0); // cmp rax, rdx
            const size_t otherBlock = a.jcc(CC_NZ);
            a.patch(a.jmp(), bodyStart);
            a.patch(otherBlock, a.c.size());
            if (arenaSpan)
            {
                // JIT code (in the reserved range): the same frame, ctx, VU state, data and constants; skip its prologue
                a.movRR(RCX, RAX);
                a.movRI64(RDX, arenaLo);
                a.b(0x48); a.b(0x29); a.b(0xD1);                                  // sub rcx, rdx
                a.b(0x48); a.b(0x81); a.modrm(3, 7, RCX); a.d32(arenaSpan);       // cmp rcx, span
                const size_t other = a.jcc(0x3);                                  // jae: not JIT code
                a.b(0x48); a.b(0x05); a.d32(prologueSize());                      // add rax, prologue
                a.jmpR(RAX);
                a.patch(other, a.c.size());
            }
            a.movRR(kArg0, RBX);
            epilogue();
            a.jmpR(RAX);
            a.patch(noChain, a.c.size());
            a.movRR32(RAX, R13);
            a.orEaxImm(kVu1nDone);
        }
        const size_t ret = a.c.size();
        for (size_t at : toRet)
            a.patch(at, ret);
        epilogue();
        a.b(0xC3);
        for (const Cold &c : cx.cold)
        {
            a.patch(c.from, a.c.size());
            if (accReg()) // patch 78: the statement restarts from state: make acc authoritative first, reload the result after
                cx.e.movupsS(stM(offsetof(VU1State, acc)), XMM15);
            emitCallHelper(a, c.fn, *c.k);
            if (accReg())
                cx.e.movupsL(XMM15, stM(offsetof(VU1State, acc)));
            a.patch(a.jmp(), c.resume);
        }
        return a.c;
    }

    // ------------------------------------------------------------------------------------------------- compile + register
    struct State
    {
        std::mutex mutex;
        CodeArena arena;
        std::vector<std::unique_ptr<Block>> blocks;
        std::unordered_set<uint64_t> failed;
        std::unordered_map<const void *, Block *> byFn; // block code -> its block (despeculate)
        uint32_t workingClipOff = 0;
        unsigned long long compiled = 0, unsupported = 0, codeBytes = 0, nanos = 0, despeculated = 0;
    };
    State &state()
    {
        static State s;
        return s;
    }
    // GOW_VU1X_SPECULATE=0: compile every block for vf00-only entry lanes (as vu1n_gen.py with no entry analysis)
    bool speculateEnabled()
    {
        static const bool on = [] { const char *v = std::getenv("GOW_VU1X_SPECULATE"); return !(v && v[0] == '0'); }();
        return on;
    }
    bool enabled()
    {
        static const bool on = [] {
            const char *bv = std::getenv("BASARA_VU1_X64");
            const char *gv = std::getenv("GOW_VU1N_X64");
            const bool e = bv ? (bv[0] && bv[0] != '0') : !(gv && gv[0] == '0');
            if (e)
                std::fprintf(stderr, "[vu1x] x86-64 JIT on (inline tier %s, %s%s, speculation %s, fast %s)\n", inlineEnabled() ? "on" : "off",
                             avxEnabled() ? "AVX" : "SSE4.1", fmaEnabled() ? "+FMA3" : "", speculateEnabled() ? "on" : "off", fastMode() ? "on" : "off");
            return e;
        }();
        return on;
    }
    // the VF lanes of a state that hold no Inf/NaN bits (exponent != 255), bit r*4 + lane
    L128 cleanLanes(const VU1State &st)
    {
        L128 out;
        for (uint32_t r = 0; r < 32; ++r)
            for (uint32_t c = 0; c < 4; ++c)
            {
                uint32_t bits;
                std::memcpy(&bits, &st.vf[r][c], 4);
                if ((bits & 0x7F800000u) != 0x7F800000u)
                    out = out | L128::lanes(r, 1u << c);
            }
        return out;
    }

    // translate + emit + register under `key`; the caller holds g.mutex
    bool build(State &g, uint32_t pc, const uint32_t *words, uint32_t count, uint64_t key, L128 entry, uint32_t codeSize = 16384u,
               bool trackMac = true, bool fastClip = false)
    {
        const auto t0 = std::chrono::steady_clock::now();
        auto blk = std::make_unique<Block>();
        blk->imms.reserve(8u * count + 16u);
        blk->stmts.reserve(8u * count + 16u);
        if (!translate(pc, words, count, *blk, entry, codeSize, trackMac, fastClip))
        {
            g.failed.insert(key);
            ++g.unsupported;
            return false;
        }
        const std::vector<uint8_t> code = emit(*blk, g.workingClipOff, g.arena.lo(), g.arena.span());
        void *fn = g.arena.put(code);
        if (!fn)
        {
            g.failed.insert(key);
            return false;
        }
        // GOW_VU1X_DUMP=<dir>: each block's x86 code as <dir>/<pc>_<key>.bin (objdump -D -b binary -mi386:x86-64 to read it)
        static const char *dumpDir = std::getenv("GOW_VU1X_DUMP");
        if (dumpDir && *dumpDir)
        {
            char name[64];
            std::snprintf(name, sizeof(name), "/%04x_%016llx%s.bin", pc, static_cast<unsigned long long>(key), blk->speculative ? "_s" : "");
            if (FILE *f = std::fopen((std::string(dumpDir) + name).c_str(), "wb"))
            {
                std::fwrite(code.data(), 1, code.size(), f);
                std::fclose(f);
            }
        }
        blk->pc = pc, blk->count = count, blk->key = key;
        if (blk->speculative)
            blk->words.assign(words, words + count * 2u);
        vu1nRegisterBlock(key, reinterpret_cast<VU1NativeFn>(fn), count | (blk->readsEntry ? 0x10000u : 0u),
                          blk->hasTail ? &blk->tail : nullptr, &blk->lanes);
        g.byFn[fn] = blk.get();
        g.blocks.push_back(std::move(blk));
        ++g.compiled;
        g.codeBytes += code.size();
        g.nanos += static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        return true;
    }

    // A block without native code: translate, emit, register (key = vu1n::blockKey). False: unsupported (the exact engine
    // keeps it; remembered so the translation is not tried again). entryState: the VU state the block is about to run
    // with; its clean VF lanes are the entry assumption (speculation: the code skips nrm() on them, the runtime checks
    // them on every entry and despeculate() replaces the block when a check fails).
    bool compile(uint32_t pc, const uint32_t *words, uint32_t count, uint64_t key, uint32_t workingClipOff,
                 const VU1State *entryState, uint32_t codeSize = 16384u, bool trackMac = true, bool fastClip = false)
    {
        State &g = state();
        std::lock_guard<std::mutex> lock(g.mutex);
        if (g.failed.count(key))
            return false;
        g.workingClipOff = workingClipOff;
        const L128 entryLanes = (!fastMode() && entryState && speculateEnabled()) ? cleanLanes(*entryState) : L128{};
        return build(g, pc, words, count, key, entryLanes, codeSize, trackMac, fastClip);
    }

    // An entry lane check failed for the block whose code is fn: when it is a speculative JIT block, compile it again for
    // vf00-only entry lanes (req = 0, never checked) under the same key. True: re-registered (set the slot up again).
    bool despeculate(const void *fn)
    {
        State &g = state();
        std::lock_guard<std::mutex> lock(g.mutex);
        const auto it = g.byFn.find(fn);
        if (it == g.byFn.end() || !it->second->speculative)
            return false;
        if (it->second->replaced) // already recompiled (for another interpreter's slot): the registry has the new code
            return true;
        Block &old = *it->second;
        old.replaced = true;
        ++g.despeculated;
        const std::vector<uint32_t> words = old.words;
        return build(g, old.pc, words.data(), old.count, old.key, L128{}, old.codeSize, old.trackMac, old.fastClip);
    }
}

VU1NativeFn VU1NativeAccess::chainFn(VU1NativeCtx &n, uint32_t next)
{
    static_assert(VU1Interpreter::kFmacLatency == vu1x::kFlat, "vu1x::kFlat must follow the flag latency");
    VU1Interpreter::NativeState::Slot *sl = chain(n, next);
    return sl ? sl->fn : nullptr;
}

// gow-native-pc (patch 88): the state layout VU1NativeAccess::chain touches, for the x64 JIT's inlined edge. Computed
// here because VU1Interpreter::NativeState and its fields are private (VU1NativeAccess is a friend).
const VU1NativeEdgeOffsets &VU1NativeAccess::edgeOffsets()
{
    using NS = VU1Interpreter::NativeState;
    static const VU1NativeEdgeOffsets o = [] {
        VU1NativeEdgeOffsets r{};
        r.ctxVu = static_cast<uint32_t>(offsetof(VU1NativeCtx, vu));
        r.ctxChain = static_cast<uint32_t>(offsetof(VU1NativeCtx, chain));
        r.ctxContext = static_cast<uint32_t>(offsetof(VU1NativeCtx, context));
        r.ctxDepth = static_cast<uint32_t>(offsetof(VU1NativeCtx, depth));
        r.ctxKnown0 = static_cast<uint32_t>(offsetof(VU1NativeCtx, known0));
        r.ctxKnown1 = static_cast<uint32_t>(offsetof(VU1NativeCtx, known1));
        r.ctxSlot = static_cast<uint32_t>(offsetof(VU1NativeCtx, slot));
        r.ctxCyc = static_cast<uint32_t>(offsetof(VU1NativeCtx, cyc));
        r.ctxCycId = static_cast<uint32_t>(offsetof(VU1NativeCtx, cycId));
        r.ctxStart = static_cast<uint32_t>(offsetof(VU1NativeCtx, start));
        r.ctxPc = static_cast<uint32_t>(offsetof(VU1NativeCtx, pc));
        r.ctxBlocks = static_cast<uint32_t>(offsetof(VU1NativeCtx, blocks));
        r.ctxPairs = static_cast<uint32_t>(offsetof(VU1NativeCtx, pairs));
        r.ctxTail = static_cast<uint32_t>(offsetof(VU1NativeCtx, tail));
        r.vuCycle = static_cast<uint32_t>(offsetof(VU1Interpreter, m_cycle));
        r.vuNextCommit = static_cast<uint32_t>(offsetof(NS, nextCommitCycle));
        r.vuStop = static_cast<uint32_t>(offsetof(VU1Interpreter, m_stopRequested));
        r.vuNative = static_cast<uint32_t>(offsetof(VU1Interpreter, m_native));
        r.statePc = static_cast<uint32_t>(offsetof(VU1State, pc));
        r.scBudgetEnd = static_cast<uint32_t>(offsetof(VU1StepContext, budgetEnd));
        r.scCodeSize = static_cast<uint32_t>(offsetof(VU1StepContext, codeSize));
        r.nsSlots = static_cast<uint32_t>(offsetof(NS, slots));
        r.nsHist = static_cast<uint32_t>(offsetof(NS, hist));
        r.nsHistNext = static_cast<uint32_t>(offsetof(NS, histNext));
        r.nsHistCount = static_cast<uint32_t>(offsetof(NS, histCount));
        r.nsLaneChecks = static_cast<uint32_t>(offsetof(NS, laneChecks));
        r.slFn = static_cast<uint32_t>(offsetof(NS::Slot, fn));
        r.slIdle = static_cast<uint32_t>(offsetof(NS::Slot, idle));
        r.slBt = static_cast<uint32_t>(offsetof(NS::Slot, bt));
        r.slTail = static_cast<uint32_t>(offsetof(NS::Slot, tail));
        r.slLaneReq = static_cast<uint32_t>(offsetof(NS::Slot, laneReq));
        r.slLaneGen = static_cast<uint32_t>(offsetof(NS::Slot, laneGen));
        r.slLaneKeep = static_cast<uint32_t>(offsetof(NS::Slot, laneKeep));
        r.slPairs = static_cast<uint32_t>(offsetof(NS::Slot, pairs));
        r.slIdleEnd = static_cast<uint32_t>(offsetof(NS::Slot, idleEnd));
        r.slKnown = static_cast<uint32_t>(offsetof(NS::Slot, known));
        r.slReadsEntryFlags = static_cast<uint32_t>(offsetof(NS::Slot, readsEntryFlags));
        r.slScalarCount = static_cast<uint32_t>(offsetof(NS::Slot, scalarCount));
        r.histSize = static_cast<uint32_t>(sizeof(NS::Hist));
        r.histMask = static_cast<uint32_t>(NS::kHist - 1u);
        r.hBt = static_cast<uint32_t>(offsetof(NS::Hist, bt));
        r.hCyc = static_cast<uint32_t>(offsetof(NS::Hist, cyc));
        r.hCycId = static_cast<uint32_t>(offsetof(NS::Hist, cycId));
        r.hStart = static_cast<uint32_t>(offsetof(NS::Hist, start));
        r.hEnd = static_cast<uint32_t>(offsetof(NS::Hist, end));
        r.hTail = static_cast<uint32_t>(offsetof(NS::Hist, tail));
        r.tDesc = static_cast<uint32_t>(offsetof(VU1FlagTail, desc));
        r.tCyc = static_cast<uint32_t>(offsetof(VU1FlagTail, cyc));
        r.tStart = static_cast<uint32_t>(offsetof(VU1FlagTail, start));
        r.maxDepth = kNativeMaxDepth;
        return r;
    }();
    return o;
}

// tests / diagnostics: blocks the x64 JIT compiled, could not translate, and recompiled after a failed entry lane check
unsigned long long vu1xDespeculated()
{
    vu1x::State &g = vu1x::state();
    std::lock_guard<std::mutex> lock(g.mutex);
    return g.despeculated;
}
// tests / diagnostics: blocks the x64 JIT compiled and could not translate
void vu1xStats(unsigned long long &compiled, unsigned long long &unsupported, unsigned long long &codeBytes, unsigned long long &nanos)
{
    vu1x::State &g = vu1x::state();
    std::lock_guard<std::mutex> lock(g.mutex);
    compiled = g.compiled, unsupported = g.unsupported, codeBytes = g.codeBytes, nanos = g.nanos;
}
#endif
