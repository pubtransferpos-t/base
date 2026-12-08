#pragma once
// Minimal x86-64 instruction length decoder + prologue relocator used by the inline hook backend.
// Pure C++ (no Windows APIs) so it can be unit-tested off-target against objdump.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace hydra { namespace x64 {

struct Insn {
    std::uint8_t length{};
    std::uint8_t opcodeOffset{};     // offset of the first opcode byte (after prefixes/REX)
    std::uint8_t relKind{};          // 0 none, 1 rel8, 2 rel32
    std::uint8_t relOffset{};        // offset of the rel field
    bool twoByteJcc{};               // 0F 8x
    bool shortJcc{};                 // 70-7F
    bool shortJmp{};                 // EB
    bool call{};                     // E8
    bool jmp32{};                    // E9
    bool unsupportedBranch{};        // LOOP/JRCXZ (E0-E3)
    bool ripRel{};
    std::uint8_t ripDispOffset{};
    bool terminator{};               // ret / jmp / int3 / ud2 / hlt
    std::uint8_t op{};               // primary opcode byte (second byte for 0F xx)
};

// Decodes one instruction. Returns false for anything it does not positively understand.
inline bool Decode(const std::uint8_t* p, std::size_t avail, Insn& o) {
    o = Insn{};
    std::size_t i = 0;
    bool opsz16 = false, addr32 = false;
    while (i < avail) {
        const std::uint8_t b = p[i];
        if (b == 0x66) opsz16 = true;
        else if (b == 0x67) addr32 = true;
        else if (b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x2E || b == 0x36 || b == 0x3E ||
                 b == 0x26 || b == 0x64 || b == 0x65) {}
        else break;
        if (++i > 14) return false;
    }
    if (i >= avail) return false;
    std::uint8_t rex = 0;
    if ((p[i] & 0xF0) == 0x40) { rex = p[i++]; if (i >= avail) return false; }
    const bool rexW = (rex & 8) != 0;
    o.opcodeOffset = static_cast<std::uint8_t>(i);
    std::uint8_t op = p[i++];
    bool modrm = false;
    std::size_t imm = 0;
    bool grpF6F7 = false;
    int immzSize = opsz16 ? 2 : 4;

    if (op == 0x0F) {
        if (i >= avail) return false;
        const std::uint8_t op2 = p[i++];
        o.op = op2;
        if (op2 == 0x38) { if (i >= avail) return false; ++i; modrm = true; }
        else if (op2 == 0x3A) { if (i >= avail) return false; ++i; modrm = true; imm = 1; }
        else if (op2 >= 0x80 && op2 <= 0x8F) { o.twoByteJcc = true; o.relKind = 2; o.relOffset = static_cast<std::uint8_t>(i); imm = 4; }
        else {
            switch (op2) {
            case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0B: case 0x77:
            case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x37:
            case 0xA0: case 0xA1: case 0xA2: case 0xA8: case 0xA9: case 0xAA:
                modrm = false; break;
            case 0x0F: case 0x24: case 0x25: case 0x26: case 0x27: case 0x36: case 0x39: case 0x3B:
            case 0x3C: case 0x3D: case 0x3E: case 0x3F: case 0x0A: case 0x0C: case 0x0E:
                return false;
            default:
                if (op2 >= 0xC8 && op2 <= 0xCF) modrm = false; else modrm = true; break;
            }
            switch (op2) {
            case 0x70: case 0x71: case 0x72: case 0x73: case 0xA4: case 0xAC: case 0xBA:
            case 0xC2: case 0xC4: case 0xC5: case 0xC6: imm = 1; break;
            default: break;
            }
            if (op2 == 0x0B || op2 == 0x05 || op2 == 0x07) o.terminator = (op2 == 0x0B);
        }
    } else if (op == 0xC5 || op == 0xC4) {
        std::uint8_t map = 1;
        if (op == 0xC5) { if (i >= avail) return false; ++i; }
        else { if (i + 1 >= avail) return false; map = p[i] & 0x1F; i += 2; }
        if (i >= avail) return false;
        const std::uint8_t vop = p[i++];
        modrm = true;
        if (map == 3) imm = 1;
        else if (map == 1 && (vop == 0x70 || vop == 0x71 || vop == 0x72 || vop == 0x73 ||
                              vop == 0xC2 || vop == 0xC4 || vop == 0xC5 || vop == 0xC6)) imm = 1;
        o.op = vop;
        if (map == 1 && vop == 0x77) modrm = false;     // vzeroupper / vzeroall
    } else {
        o.op = op;
        if (op < 0x40) {
            const std::uint8_t lo = op & 7;
            if (lo <= 3) modrm = true;
            else if (lo == 4) imm = 1;
            else if (lo == 5) imm = static_cast<std::size_t>(immzSize);
            else return false;                 // 06/07/0E/16/17/1E/1F/27/2F/37/3F invalid in 64-bit (prefixes handled)
            if (op == 0x0F) return false;
        } else if (op >= 0x50 && op <= 0x5F) { /* push/pop */ }
        else if (op == 0x63) modrm = true;
        else if (op == 0x68) imm = static_cast<std::size_t>(immzSize);
        else if (op == 0x69) { modrm = true; imm = static_cast<std::size_t>(immzSize); }
        else if (op == 0x6A) imm = 1;
        else if (op == 0x6B) { modrm = true; imm = 1; }
        else if (op >= 0x6C && op <= 0x6F) { /* ins/outs */ }
        else if (op >= 0x70 && op <= 0x7F) { o.shortJcc = true; o.relKind = 1; o.relOffset = static_cast<std::uint8_t>(i); imm = 1; }
        else if (op == 0x80) { modrm = true; imm = 1; }
        else if (op == 0x82) return false;
        else if (op == 0x81) { modrm = true; imm = static_cast<std::size_t>(immzSize); }
        else if (op == 0x83) { modrm = true; imm = 1; }
        else if (op >= 0x84 && op <= 0x8F) modrm = true;
        else if (op >= 0x90 && op <= 0x99) { }
        else if (op >= 0x9B && op <= 0x9F) { }
        else if (op >= 0xA0 && op <= 0xA3) imm = addr32 ? 4 : 8;
        else if (op >= 0xA4 && op <= 0xA7) { }
        else if (op == 0xA8) imm = 1;
        else if (op == 0xA9) imm = static_cast<std::size_t>(immzSize);
        else if (op >= 0xAA && op <= 0xAF) { }
        else if (op >= 0xB0 && op <= 0xB7) imm = 1;
        else if (op >= 0xB8 && op <= 0xBF) imm = rexW ? 8 : static_cast<std::size_t>(immzSize);
        else if (op == 0xC0 || op == 0xC1) { modrm = true; imm = 1; }
        else if (op == 0xC2 || op == 0xCA) { imm = 2; o.terminator = true; }
        else if (op == 0xC3 || op == 0xCB) o.terminator = true;
        else if (op == 0xC6) { modrm = true; imm = 1; }
        else if (op == 0xC7) { modrm = true; imm = static_cast<std::size_t>(immzSize); }
        else if (op == 0xC8) imm = 3;
        else if (op == 0xC9) { }
        else if (op == 0xCC) o.terminator = true;
        else if (op == 0xCD) imm = 1;
        else if (op == 0xCF) o.terminator = true;
        else if (op >= 0xD0 && op <= 0xD3) modrm = true;
        else if (op == 0xD7) { }
        else if (op >= 0xD8 && op <= 0xDF) modrm = true;
        else if (op >= 0xE0 && op <= 0xE3) { o.unsupportedBranch = true; o.relKind = 1; o.relOffset = static_cast<std::uint8_t>(i); imm = 1; }
        else if (op >= 0xE4 && op <= 0xE7) imm = 1;
        else if (op == 0xE8) { o.call = true; o.relKind = 2; o.relOffset = static_cast<std::uint8_t>(i); imm = 4; }
        else if (op == 0xE9) { o.jmp32 = true; o.relKind = 2; o.relOffset = static_cast<std::uint8_t>(i); imm = 4; o.terminator = true; }
        else if (op == 0xEB) { o.shortJmp = true; o.relKind = 1; o.relOffset = static_cast<std::uint8_t>(i); imm = 1; o.terminator = true; }
        else if (op >= 0xEC && op <= 0xEF) { }
        else if (op == 0xF1) { }
        else if (op == 0xF4) o.terminator = true;
        else if (op == 0xF5 || (op >= 0xF8 && op <= 0xFD)) { }
        else if (op == 0xF6 || op == 0xF7) { modrm = true; grpF6F7 = true; }
        else if (op == 0xFE || op == 0xFF) modrm = true;
        else return false;
    }
    if (modrm) {
        if (i >= avail) return false;
        const std::uint8_t m = p[i++];
        const std::uint8_t mod = m >> 6, reg = (m >> 3) & 7, rm = m & 7;
        if (grpF6F7 && reg <= 1) imm = (op == 0xF6) ? 1 : static_cast<std::size_t>(immzSize);
        if (op == 0xFF && (reg == 4 || reg == 5)) o.terminator = true;
        if (mod != 3) {
            if (rm == 4) {
                if (i >= avail) return false;
                const std::uint8_t sib = p[i++];
                if (mod == 0 && (sib & 7) == 5) i += 4;
            } else if (mod == 0 && rm == 5) {
                if (addr32) return false;
                o.ripRel = true; o.ripDispOffset = static_cast<std::uint8_t>(i); i += 4;
            }
            if (mod == 1) i += 1;
            else if (mod == 2) i += 4;
        }
    }
    i += imm;
    if (i > avail || i > 15) return false;
    o.length = static_cast<std::uint8_t>(i);
    return true;
}

inline bool FitsInt32(std::int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; }

// Copies whole instructions covering at least `minBytes` from `src` (located at srcAddr) into `out`
// (which will execute at trampAddr), fixes RIP-relative operands and relative branches, and appends an
// absolute jump back to srcAddr + stolen. Returns false with `err` set if the prologue cannot be moved.
inline bool BuildTrampoline(const std::uint8_t* src, std::uintptr_t srcAddr, std::uintptr_t trampAddr,
                            std::size_t minBytes, std::uint8_t* out, std::size_t outCap,
                            std::size_t& stolen, std::size_t& outLen, const char*& err) {
    constexpr std::size_t kMax = 8;
    Insn ins[kMax]; std::size_t n = 0, off = 0;
    while (off < minBytes) {
        if (n == kMax) { err = "prologue has too many instructions"; return false; }
        if (!Decode(src + off, 32, ins[n])) { err = "unsupported or undecodable instruction in prologue"; return false; }
        if (ins[n].unsupportedBranch) { err = "LOOP/JRCXZ in prologue"; return false; }
        off += ins[n].length;
        if (off < minBytes && ins[n].terminator) { err = "function is shorter than the 5-byte patch"; return false; }
        ++n;
    }
    stolen = off;
    std::size_t w = 0; off = 0;
    for (std::size_t k = 0; k < n; ++k) {
        const Insn& in = ins[k];
        const std::uintptr_t insAddr = srcAddr + off;
        if (w + 16 + 14 > outCap) { err = "trampoline buffer too small"; return false; }
        if (in.relKind) {
            std::int64_t rel = in.relKind == 1 ? static_cast<std::int8_t>(src[off + in.relOffset])
                                               : static_cast<std::int32_t>(
                                                     static_cast<std::uint32_t>(src[off + in.relOffset]) |
                                                     static_cast<std::uint32_t>(src[off + in.relOffset + 1]) << 8 |
                                                     static_cast<std::uint32_t>(src[off + in.relOffset + 2]) << 16 |
                                                     static_cast<std::uint32_t>(src[off + in.relOffset + 3]) << 24);
            const std::uintptr_t target = insAddr + in.length + static_cast<std::intptr_t>(rel);
            if (target >= srcAddr && target < srcAddr + stolen) { err = "branch targets the bytes being replaced"; return false; }
            std::size_t headLen;
            if (in.shortJcc) { out[w] = 0x0F; out[w + 1] = static_cast<std::uint8_t>(0x80 | (in.op & 0x0F)); headLen = 2; }
            else if (in.shortJmp) { out[w] = 0xE9; headLen = 1; }
            else if (in.twoByteJcc) { out[w] = 0x0F; out[w + 1] = in.op; headLen = 2; }
            else { out[w] = in.op; headLen = 1; }          // E8 / E9
            const std::int64_t nrel = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(trampAddr + w + headLen + 4);
            if (!FitsInt32(nrel)) { err = "branch target out of rel32 range of trampoline"; return false; }
            const std::uint32_t u = static_cast<std::uint32_t>(static_cast<std::int32_t>(nrel));
            std::memcpy(out + w + headLen, &u, 4);
            w += headLen + 4;
        } else {
            std::memcpy(out + w, src + off, in.length);
            if (in.ripRel) {
                std::int32_t old; std::memcpy(&old, src + off + in.ripDispOffset, 4);
                const std::int64_t target = static_cast<std::int64_t>(insAddr + in.length) + old;
                const std::int64_t nd = target - static_cast<std::int64_t>(trampAddr + w + in.length);
                if (!FitsInt32(nd)) { err = "RIP-relative operand out of range of trampoline"; return false; }
                const std::int32_t nd32 = static_cast<std::int32_t>(nd);
                std::memcpy(out + w + in.ripDispOffset, &nd32, 4);
            }
            w += in.length;
        }
        off += in.length;
    }
    // jmp qword ptr [rip+0] ; absolute return address
    const std::uint8_t jmpAbs[6] = {0xFF, 0x25, 0, 0, 0, 0};
    std::memcpy(out + w, jmpAbs, 6); w += 6;
    const std::uint64_t back = static_cast<std::uint64_t>(srcAddr + stolen);
    std::memcpy(out + w, &back, 8); w += 8;
    outLen = w;
    return true;
}

}} // namespace hydra::x64
