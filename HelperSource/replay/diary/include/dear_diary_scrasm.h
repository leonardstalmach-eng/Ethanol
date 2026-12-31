// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary — minimal assembler for the RAGE 9 script VM bytecode (build 1794606036).
//
// Used to revive the native "Replay mission" pipeline: a few
// functions are written over dead bytecode of the story hub 17CA1D94 and one call of the main
// 5B5EEFFE is retargeted. The program code stays encoded in RAM: the interpreter
// (game_executable.exe 0x03DE2560..) decodes every instruction on the fly:
//   opcode   = (u16 at pc) * 0x3315          (low 16 bits)
//   operand  = ((byte[i] ^ key[i]) * 0x6D)   (low 8 bits), key[i] = ((8 + i) & 15) << 4 | ((5 ^ i) & 15),
//              i = index of the byte inside the operand block of the instruction.
// Opcode numbers and operand layouts match openrage-plugins gta6-decompiler src/opcodes.rs.
// Relative jumps (j = 1 byte, J = 4 bytes) are relative to the first operand byte (pc + 2).
//
// Header-only and free of Windows dependencies so the encoder can be checked natively.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace deardiary_scrasm {

// Opcode numbers (decoded values) of the instructions the replay patch needs.
enum Op : uint16_t {
    kOpNop = 0,
    kOpArgGet0 = 2, kOpArgGet1 = 3, kOpArgGet2 = 4, kOpArgGetWide = 8,   // arg_get_wide bb (first, count)
    kOpLocalGet0 = 13, kOpLocalGet1 = 14, kOpLocalGet3 = 16, kOpLocalGetWide = 21, kOpLocalAddr = 22, kOpLocalSet0 = 24,
    kOpLocalSet2 = 26, kOpObjAddr = 65, kOpOp138 = 138, kOpJnz = 163,
    kOpPush0 = 33, kOpPush1 = 34, kOpPush4 = 37, kOpPush6 = 39, kOpPushU8 = 45, kOpPushI32 = 46, kOpPushBit = 51, kOpDup = 53,
    kOpObjGetI32 = 60, kOpObjGetI64 = 62, kOpThisGetI64 = 63, kOpPtrGetI32 = 84,
    kOpThisRawGetI64 = 87,
    kOpObjSetRef = 103, kOpObjSetN = 104, kOpPtrSetI32 = 115,
    kOpMakeDelegate = 126,       // op_126 xxxxx: {0, off lo, off mid, off hi, script index}
    kOpDrop = 128,
    kOpEnter = 131,              // enter n: high nibble = args, low nibble = extra locals (4 always given)
    kOpCall = 133,               // call so: script index (import slot, 0 = self), 32-bit code offset
    kOpCallMethod = 136,         // call_method bwb: argc incl. receiver, interface entry id, slot
    kOpCallNative = 139,         // call_native hbb: handler RVA (image base + h), argc, retc
    kOpCast = 141,
    kOpRet = 144, kOpRetValue = 145,
    kOpOp147 = 147,              // op_147 x
    kOpNew = 151,                // new db: entry id, k (two copies of the object go under the top k-1 values)
    kOpJmp = 157, kOpJzI64 = 161,
    kOpJz = 160,                 // jz j
    kOpJneI32 = 169,             // jne_i32 J
    kOpOp367 = 367, kOpOp368 = 368,
};

inline uint8_t operandKey(size_t i) {
    return static_cast<uint8_t>((((8 + i) & 15) << 4) | ((5 ^ i) & 15));
}

// Decoded value of the encoded operand byte at index i of an instruction (what the interpreter reads).
inline uint8_t decodeOperandByte(uint8_t encoded, size_t i) {
    return static_cast<uint8_t>(uint8_t(encoded ^ operandKey(i)) * 0x6Du);
}

class Assembler {
public:
    explicit Assembler(uint32_t origin) : origin_(origin) {}

    uint32_t here() const { return origin_ + static_cast<uint32_t>(code_.size()); }
    const std::vector<uint8_t>& code() const { return code_; }
    bool ok() const { return ok_; }

    // Raw operand bytes (little endian, already in their final width).
    void emit(Op op, const std::vector<uint8_t>& operands = {}) {
        // inverse of 0x3315 modulo 2^16
        const uint16_t enc = static_cast<uint16_t>(uint32_t(op) * kInvOpMul);
        code_.push_back(static_cast<uint8_t>(enc));
        code_.push_back(static_cast<uint8_t>(enc >> 8));
        for (size_t i = 0; i < operands.size(); ++i) {
            code_.push_back(static_cast<uint8_t>(uint8_t(operands[i] * kInvOperandMul) ^ operandKey(i)));
        }
    }
    void op(Op o) { emit(o); }
    void op8(Op o, uint8_t a) { emit(o, {a}); }
    void op88(Op o, uint8_t a, uint8_t b) { emit(o, {a, b}); }
    void op32(Op o, uint32_t v) { emit(o, le32(v)); }
    void enter(uint8_t args, uint8_t extraLocals) { op8(kOpEnter, uint8_t((args << 4) | (extraLocals & 15))); }
    void pushI32(uint32_t v) { op32(kOpPushI32, v); }
    void call(uint8_t script, uint32_t offset) {
        std::vector<uint8_t> o{script};
        const auto v = le32(offset);
        o.insert(o.end(), v.begin(), v.end());
        emit(kOpCall, o);
    }
    void callNative(uint32_t handlerRva, uint8_t argc, uint8_t retc) {
        auto o = le32(handlerRva);
        o.push_back(argc);
        o.push_back(retc);
        emit(kOpCallNative, o);
    }
    void callMethod(uint8_t argc, uint16_t iface, uint8_t slot) {
        emit(kOpCallMethod, {argc, uint8_t(iface), uint8_t(iface >> 8), slot});
    }
    void newObj(uint32_t entry, uint8_t k) {
        auto o = le32(entry);
        o.push_back(k);
        emit(kOpNew, o);
    }
    void makeDelegate(uint32_t offset, uint8_t script) {
        emit(kOpMakeDelegate, {0, uint8_t(offset), uint8_t(offset >> 8), uint8_t(offset >> 16), script});
    }
    // Forward jumps: jz / jneI32 return a fixup id, resolved by bind() at the target.
    size_t jz() { return jump(kOpJz, 1); }
    size_t jzI64() { return jump(kOpJzI64, 4); }
    size_t jmp() { return jump(kOpJmp, 1); }
    size_t jnz() { return jump(kOpJnz, 1); }
    size_t jneI32() { return jump(kOpJneI32, 4); }
    void bind(size_t fixup) {
        if (fixup >= fixups_.size()) {
            ok_ = false;
            return;
        }
        const Fixup& f = fixups_[fixup];
        const int64_t rel = int64_t(code_.size()) - int64_t(f.operandAt);
        if ((f.width == 1 && (rel < -128 || rel > 127)) || rel < INT32_MIN || rel > INT32_MAX) {
            ok_ = false;
            return;
        }
        const auto v = le32(static_cast<uint32_t>(rel));
        for (size_t i = 0; i < f.width; ++i) {
            code_[f.operandAt + i] = static_cast<uint8_t>(uint8_t(v[i] * kInvOperandMul) ^ operandKey(i));
        }
    }

private:
    static constexpr uint32_t kInvOpMul = 0x843Du;     // 0x3315 * 0x843D == 1 (mod 2^16)
    static constexpr uint8_t kInvOperandMul = 0x65u;   // 0x6D * 0x65 == 1 (mod 2^8)
    static_assert(((0x3315u * kInvOpMul) & 0xFFFFu) == 1u, "opcode multiplier inverse");
    static_assert(((0x6Du * kInvOperandMul) & 0xFFu) == 1u, "operand multiplier inverse");

    struct Fixup {
        size_t operandAt;
        size_t width;
    };
    static std::vector<uint8_t> le32(uint32_t v) {
        return {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    }
    size_t jump(Op o, size_t width) {
        emit(o, std::vector<uint8_t>(width, 0));
        fixups_.push_back({code_.size() - width, width});
        return fixups_.size() - 1;
    }

    uint32_t origin_;
    std::vector<uint8_t> code_;
    std::vector<Fixup> fixups_;
    bool ok_ = true;
};

// ---- Mission Replay revival --------------------------------
//
// Hub 17CA1D94 layout used by the patch:
//   0x049C6A..0x049DE8  func_049c6a, the "Replay the mission?" dialog: called only by func_1d78fd, the
//                       receiver of class 1182. Its body is replaced by T2, T3 and T1 below.
//   0x1D7991            op_126 in func_1d798a (class 1182 Start): the receiver delegate -> T3.
//   0x2DD995            func_2dce66, activity handle registration (both modes) -> register.
//   0x2341AB / 0x23421A readiness predicate -> ready; 0x2E6FFA event 6 -> suspend; 0x2414CD intro skip.
// Main 5B5EEFFE:
//   0x051530            call 08D17348::func_5707a6(holder, container, replaySvc) inside the main init
//                       func_04bc06 (registers the replay service 08D17348::4861) -> call 17CA1D94::T1.
struct ReplaySite {
    uint32_t offset;
    std::vector<uint8_t> original, replacement;
};

struct ReplayPatchCode {
    std::vector<ReplaySite> activitySites;
    std::vector<uint8_t> hubBlob;      // written at kHubBlobOffset (T2, T3, T1)
    std::vector<uint8_t> mainCall;     // 7 bytes written at the main call site
    std::vector<uint8_t> hubDelegate;  // 7 bytes written at the class 1182 Start delegate
    uint32_t t2 = 0, t3 = 0, t1 = 0, reg = 0;
    bool ok = false;
};

constexpr uint32_t kHubBlobOffset = 0x049C6A;      // func_049c6a (dead dialog body)
constexpr uint32_t kHubBlobLimit = 0x049DE8;       // func_049de8 starts here (must stay intact)
constexpr uint32_t kHubDelegateOffset = 0x1D7991;  // op_126 -> func_1d78fd inside func_1d798a
constexpr uint32_t kMainCallOffset = 0x051530;     // call s:1 o:5707a6 inside 5B5EEFFE::func_04bc06
// 17CA1D94::func_2dce66 @2DD995 (13 B, the design notes §2.4 P3): push_bit 4 ; push_0 ;
// call_native 0x04A91170 2 0 (VEHICLE 0xB4856771BA4C94BC). Common to Replay and Story Resume.
// (Until v3.0 the activity was registered at 2DDB10, on the replay branch only: that site is no longer patched.)
constexpr uint32_t kActivityRegisterOffset = 0x2DD995;
constexpr uint32_t kPreflightSiteOffset = 0x231C3A;   // func_231b10: preflight result check (53 B)
constexpr uint32_t kAdoptSiteOffset = 0x1D4171;       // func_1d4110: "activity already open" refusal (35 B)
constexpr uint32_t kActivityFlagsNativeRva = 0x04A91170;
inline const std::vector<uint8_t> kActivityRegisterOriginal = {0x27, 0x58, 0x11, 0xDD, 0x0B, 0x1F, 0xCD,
                                                               0xB5, 0x21, 0x0A, 0x22, 0x0B, 0xD0};

// Bridge log codes passed by the bytecode to the native log stub (arg 1).
enum BridgeCode : uint32_t {
    kBridgeRequestSeen = 1,   // T3: value = id read from the UI message (+8)
    kBridgeLookup = 2,        // T3: value = func_049a45 result (content database hit)
    kBridgeClassCreated = 3,  // T1: value = class 1182 instance
    kBridgeConfirm = 4,       // T2: value = class 1182 instance, replay request about to start
    kBridgeRunner = 5,        // T2: value = E435BF6C::func_0dff76 result
    kBridgeActivity = 6,     // 17CA1D94::func_2dce66 @2DD995: activity handle, both modes (Replay and Story Resume)
    kBridgeReady = 7,        // returns true only for the pending replay activity (never in Story Resume)
    kBridgeMission = 8,      // checks the mission hash at list construction
    kBridgePreflight = 9,    // 17CA1D94::func_231b10: launch preflight result (returned unchanged)
    kBridgeAdopt = 10,       // 17CA1D94::func_1d4110: activity of the definition already open (returns the handle to use)
};

// Offset, inside hubBlob, of the 4-byte handler RVA operand of the first call_native of T2
// (enter 1,0 = 3 B; arg_get0 = 2 B; push_i32 = 6 B; call_native opcode = 2 B). Lets a new instance of the
// addon (Kerosene hot reload) recognise the patch a previous instance left in RAM and find its bridge stub.
constexpr size_t kHubBlobBridgeOperandOffset = 13;

// Bridge native RVA encoded in a (possibly foreign) hub blob. Only a hint: the caller must rebuild the
// patch with it and compare every byte before trusting it.
inline bool bridgeRvaFromHubBlob(const uint8_t* blob, size_t n, uint32_t& rva) {
    if (!blob || n < kHubBlobBridgeOperandOffset + 4) return false;
    rva = 0;
    for (size_t i = 0; i < 4; ++i) {
        rva |= uint32_t(decodeOperandByte(blob[kHubBlobBridgeOperandOffset + i], i)) << (8 * i);
    }
    return true;
}

inline ReplayPatchCode buildReplayPatch(uint32_t logHandlerRva) {
    ReplayPatchCode p;
    // T2(this): what the dialog tick (func_1d79b6 / func_1d7a84) does on "Confirm":
    //   E435BF6C::func_0dff76(this.f8 /*runner*/, delegate func_049e46(this))
    // func_049e46 starts 08D17348::func_7a9c68 (replay request: dictionary with 0xECF98670 = true, RPC
    // 0x779E251B to the hub, context save, reload of the most recent save in mode f64 = 4).
    Assembler a(kHubBlobOffset);
    p.t2 = a.here();
    a.enter(1, 0);
    a.op(kOpArgGet0); a.pushI32(kBridgeConfirm); a.callNative(logHandlerRva, 2, 0);
    a.op8(kOpThisGetI64, 8);
    a.op(kOpArgGet0);
    a.makeDelegate(0x049E46, 0);
    a.op88(kOpOp367, 0, 2);
    a.call(4, 0x0DFF76);                                   // import 4 = E435BF6C
    a.pushI32(kBridgeRunner); a.callNative(logHandlerRva, 2, 0);
    a.op(kOpRet);

    // T3(this, msg): func_1d78fd (receiver of channel 0x14B6FFAA) plus two bridge logs; calls T2
    // instead of the dialog.
    p.t3 = a.here();
    a.enter(2, 0);
    a.op(kOpArgGet1); a.op8(kOpPtrGetI32, 0); a.pushI32(0xB841988Cu);
    const size_t notAccepted = a.jneI32();
    a.op(kOpArgGet1); a.op8(kOpPtrGetI32, 8); a.pushI32(kBridgeRequestSeen); a.callNative(logHandlerRva, 2, 0);
    a.op88(kOpArgGetWide, 0, 2); a.op8(kOpPtrGetI32, 8); a.op88(kOpOp368, 1, 2); a.op8(kOpPtrSetI32, 0);
    a.op8(kOpLocalAddr, 0);
    a.call(0, 0x049A45);                                   // content database lookup -> local 0..1
    a.op(kOpDup); a.pushI32(kBridgeLookup); a.callNative(logHandlerRva, 2, 0);
    const size_t notFound = a.jz();
    a.op(kOpArgGet0); a.op88(kOpLocalGetWide, 0, 2); a.op88(kOpObjSetN, 0x18, 0x10);   // this.f24 = record
    a.op(kOpArgGet0); a.call(0, p.t2);
    a.bind(notAccepted);
    a.bind(notFound);
    a.op(kOpPush0); a.op(kOpRetValue);

    // T1(holder, container, svc): the original registration of the replay service, then the factory
    // Rockstar removed: new 17CA1D94::049E (class 1182) {f0 = svc, f8 = runner E435BF6C::00A0 {f16 =
    // E435BF6C::04BC}}, added to the holder's component list (E435BF6C::0187 slot 0x0D, as the
    // factories of its sibling classes 1901 / 2267 / 5906 do). The component manager then runs its
    // Start (func_1d798a: subscribes channel 0x14B6FFAA) and ticks.
    p.t1 = a.here();
    a.enter(3, 0);
    a.op(kOpArgGet0); a.op(kOpArgGet1); a.op(kOpArgGet2);
    a.call(1, 0x5707A6);                                   // import 1 = 08D17348
    a.newObj(0x049E, 1); a.op(kOpLocalSet0);
    a.op(kOpArgGet2); a.op8(kOpObjSetRef, 0x00);
    a.op(kOpLocalGet0);
    a.newObj(0xC63F, 1); a.newObj(0xCA5B, 1); a.op(kOpPush0); a.op8(kOpOp147, 0x2E);
    a.op8(kOpObjSetRef, 0x00); a.op8(kOpObjSetRef, 0x10); a.op8(kOpObjSetRef, 0x08);
    a.op8(kOpThisGetI64, 0); a.op8(kOpObjGetI64, 0); a.op(kOpLocalGet0); a.callMethod(2, 0xC726, 0x0D);
    a.op(kOpLocalGet0); a.pushI32(kBridgeClassCreated); a.callNative(logHandlerRva, 2, 0);
    a.op(kOpRet);

    // register(bits, f64): func_2dce66 reaches 2DD995 in both
    // modes, once the activity handle (f64.f16) exists and before it reads 0xECF98670 (2DD9AB). The old
    // site 2DDB10 sits on the replay branch only: Story Resume (0xECF98670 = false) never got there.
    // Runs the original VEHICLE 0xB4856771BA4C94BC(bits, 0), then reports the handle (the plugin decides
    // whether it belongs to the pending request). The flow of func_2dce66 is untouched.
    p.reg = a.here();
    a.enter(2, 0);
    a.op(kOpArgGet0); a.op(kOpPush0); a.callNative(kActivityFlagsNativeRva, 2, 0);
    a.op(kOpArgGet1); a.op8(kOpObjGetI32, 16);
    a.op8(kOpPushU8, kBridgeActivity); a.callNative(logHandlerRva, 2, 0);
    a.op(kOpRet);

    // Activity state 3 enters state 5 on readiness. State 6 checks the same
    // predicate again before it accepts the resolved script list.
    const uint32_t ready = a.here();
    a.enter(1, 0);
    a.op(kOpArgGet0); a.op8(kOpObjGetI32, 72);
    a.callNative(0x04A83660, 1, 1);
    const size_t pending = a.jz();
    a.op(kOpPush1); a.op(kOpRetValue);
    a.bind(pending);
    a.op(kOpArgGet0); a.op8(kOpObjGetI32, 72);
    a.op8(kOpPushU8, kBridgeReady); a.callNative(logHandlerRva, 2, 1);
    a.op(kOpRetValue);

    // 2DD995 (13 B): push_bit 4 ; push_0 ; call_native 04A91170 2 0
    //            -> push_bit 4 ; this_raw_get_i64 0x40 ; call s:0 o:register
    {
        const std::vector<uint8_t> original = kActivityRegisterOriginal;
        Assembler tail(kActivityRegisterOffset + 3), check(kActivityRegisterOffset + 3);
        check.op(kOpPush0); check.callNative(kActivityFlagsNativeRva, 2, 0);
        tail.op8(kOpThisRawGetI64, 0x40); tail.call(0, p.reg);
        if (original.size() != 13 || check.code() != std::vector<uint8_t>(original.begin() + 3, original.end())) return p;
        std::vector<uint8_t> replacement(original.begin(), original.begin() + 3);
        replacement.insert(replacement.end(), tail.code().begin(), tail.code().end());
        if (replacement.size() != original.size()) return p;
        p.activitySites.push_back({kActivityRegisterOffset, original, replacement});
    }
    for (uint32_t site : {0x2341ABu, 0x23421Au}) {
        Assembler old(site), replacement(site);
        old.op(kOpArgGet1);
        replacement.op(kOpArgGet1);
        old.op8(kOpObjGetI32, 72);
        old.callNative(0x04A83660, 1, 1);
        replacement.call(0, ready);
        replacement.op(kOpNop); replacement.op(kOpNop);
        if (old.code().size() != replacement.code().size()) return p;
        p.activitySites.push_back({site, old.code(), replacement.code()});
    }

    // State 6 receives event 6 while the ordinary activity predicate is false.
    // Keep the replay active instead of closing and re-resolving its launcher.
    const uint32_t suspend = a.here();
    a.enter(3, 0);
    a.op(kOpArgGet1); a.op8(kOpObjGetI32, 72);
    a.op8(kOpPushU8, kBridgeReady); a.callNative(logHandlerRva, 2, 1);
    const size_t other = a.jz();
    a.op(kOpPush0); a.op(kOpRetValue);
    a.bind(other);
    a.op88(kOpArgGetWide, 0, 3); a.call(0, 0x2E73E7); a.op(kOpRetValue);
    Assembler event(0x2E6FFA), forward(0x2E6FFA);
    event.call(0, 0x2E73E7); forward.call(0, suspend);
    p.activitySites.push_back({0x2E6FFA, event.code(), forward.code()});

    // func_2412d3 reads the optional intro before it appends the mission.
    // For the target only, take its existing null-intro branch at 241509.
    Assembler list(0x2414CD);
    list.op8(kOpThisRawGetI64, 72); list.op8(kOpObjGetI32, 0);
    list.op8(kOpPushU8, kBridgeMission); list.callNative(logHandlerRva, 2, 1);
    const auto normal = list.jz();
    list.op(kOpPush0);
    const auto skip = list.jmp();
    list.bind(normal);
    list.op8(kOpThisRawGetI64, 24); list.newObj(0x9EBA, 1); list.op(kOpDrop);
    list.callMethod(2, 0xC39E, 4);
    list.op(kOpDup);
    const auto absent = list.jzI64();
    list.emit(kOpCast, {0x59, 0xC3, 0, 0, 0});
    list.op(kOpNop);
    list.bind(absent); list.bind(skip);
    const std::vector<uint8_t> original = {
        0xBB, 0xF0, 0xFD, 0xFB, 0xFF, 0xE7, 0xC2, 0xA7, 0xB6, 0xA4, 0x80, 0x1E,
        0x7B, 0xE1, 0x4A, 0x7B, 0xE1, 0xEF, 0x01, 0xD9, 0xEF, 0x5E, 0x68, 0x40,
        0x4F, 0xC2, 0x48, 0x22, 0xA0, 0x87, 0xB1, 0x14, 0xB7, 0x30, 0x94, 0xA7,
        0xB6, 0x3E, 0x5D, 0x1C, 0xDD, 0x0B, 0x18, 0x1B, 0xDC, 0x32, 0x1C, 0x69,
        0x19, 0xD2, 0xDC, 0x32, 0xB1, 0x99, 0xD5, 0x98, 0x7B, 0xA7, 0xB6, 0xC1};
    if (!list.ok() || list.here() != 0x241509 || list.code().size() != original.size()) return p;
    p.activitySites.push_back({0x2414CD, original, list.code()});

    // func_231b10 (the preflight func_2dce66 runs before it registers the activity, modes 1 and 2) closes the
    // request with func_12e818 when the preflight result is false. Same flow, but the result goes through the
    // bridge, which returns it unchanged: it tells Dear Diary that func_2dce66 is launching the pending request
    //. The cancelled-token branch is unchanged.
    //   231C3A: local_get_1 ; obj_addr 38 ; op_138 0 3B ; jnz abort ; local_get_3 ; push_u8 9 ;
    //           call_native bridge 2 1 ; jnz ok ; abort: local_get_1 ; call 12E818 ; push_0 ; local_set_2 ;
    //           jmp end ; ok: push_1 ; local_set_2 ; nop ; jmp +0 ; end: 231C6F (local2 -> func_00df26)
    {
        const std::vector<uint8_t> original = {
            0x56, 0x3B, 0x7D, 0x93, 0x9D, 0xE2, 0x48, 0x85, 0xD3, 0x20, 0xA6, 0x30, 0x56, 0x3B, 0xB1, 0xB3, 0x85, 0xEC,
            0x2F, 0xAC, 0xC1, 0xDD, 0x0B, 0x32, 0x6E, 0x69, 0x19, 0xC7, 0xD0, 0x43, 0xD7, 0x32, 0x30, 0x56, 0x3B, 0xB1,
            0xB3, 0x85, 0xEC, 0x2F, 0xAC, 0xC1, 0xDD, 0x0B, 0x32, 0x6E, 0x69, 0x19, 0x7C, 0x1A, 0x90, 0x32, 0x6E};
        Assembler r(kPreflightSiteOffset);
        r.op(kOpLocalGet1); r.op8(kOpObjAddr, 0x38); r.op88(kOpOp138, 0x00, 0x3B);
        const size_t cancelled = r.jnz();
        r.op(kOpLocalGet3); r.op8(kOpPushU8, kBridgePreflight); r.callNative(logHandlerRva, 2, 1);
        const size_t passed = r.jnz();
        r.bind(cancelled);
        r.op(kOpLocalGet1); r.call(0, 0x12E818); r.op(kOpPush0); r.op(kOpLocalSet2);
        const size_t end = r.jmp();
        r.bind(passed);
        r.op(kOpPush1); r.op(kOpLocalSet2);
        r.op(kOpNop);
        const size_t pad = r.jmp();
        r.bind(pad);
        r.bind(end);
        if (!r.ok() || r.here() != kPreflightSiteOffset + original.size() || r.code().size() != original.size()) return p;
        p.activitySites.push_back({kPreflightSiteOffset, original, r.code()});
    }

    // func_1d4110 (monitor class 0x427, the only creator of activities: func_17a886 -> 0x03029916C19AE4B1)
    // returns a null handle when an activity of the same definition GUID is already open
    // (0x21B255C247FD2A6A). In the live story the mission activity is already open (the story's own
    // instance), so the launch of a Story Resume request is refused, func_2dce66 closes it with status 3 and
    // the main reloads the latest save. The existing handle now goes
    // through the bridge, which hands it back only for the pending Story Resume request; everyone else still
    // gets the null handle. The dead store `local9 = this.f72` is dropped to make room.
    //   1D4171: arg_get_wide 2 2 ; local_addr 10 ; call_native 21B255C2 3 1 ; jz create ;
    //           local_get_wide 10 1 ; push_u8 10 ; call_native bridge 2 1 ; ret_value ; create: 1D4194
    {
        const std::vector<uint8_t> original = {
            0x03, 0x8B, 0xED, 0x7B, 0xE1, 0x08, 0xE8, 0x21, 0x4F, 0x5E, 0x3E, 0x5D, 0x77, 0x1F, 0xCD, 0xC5, 0x9C, 0x0A,
            0x22, 0xEE, 0xB5, 0x20, 0xA6, 0x39, 0x3E, 0x5D, 0x4F, 0xD5, 0xBD, 0x11, 0x94, 0x93, 0xBF, 0x8D, 0xE6};
        Assembler r(kAdoptSiteOffset);
        r.op88(kOpArgGetWide, 2, 2); r.op8(kOpLocalAddr, 10); r.callNative(0x04A96840, 3, 1);
        const size_t create = r.jz();
        r.op88(kOpLocalGetWide, 10, 1); r.op8(kOpPushU8, kBridgeAdopt); r.callNative(logHandlerRva, 2, 1);
        r.op(kOpRetValue);
        r.bind(create);
        if (!r.ok() || r.here() != kAdoptSiteOffset + original.size() || r.code().size() != original.size()) return p;
        p.activitySites.push_back({kAdoptSiteOffset, original, r.code()});
    }

    p.hubBlob = a.code();
    p.ok = a.ok() && kHubBlobOffset + p.hubBlob.size() <= kHubBlobLimit;

    Assembler m(kMainCallOffset);
    m.call(3, p.t1);                                       // import 3 of 5B5EEFFE = 17CA1D94
    p.mainCall = m.code();
    Assembler d(kHubDelegateOffset);
    d.makeDelegate(p.t3, 0);
    p.hubDelegate = d.code();
    return p;
}

// ---- Story Resume and starting character ------------------
//
// Per-request byte patches, written only while a request of Dear Diary needs them and put back right after.
// A site is described by its original bytes, the replacement, and encoded bytes around it (context) that
// must be there too: the patcher writes only when the site holds `original` (or already `replacement`)
// and the context matches, so a different build is refused instead of corrupted.

// Encoded bytes of an instruction without operands (what the program holds in RAM).
inline std::vector<uint8_t> encodedOp(Op o) {
    Assembler a(0);
    a.op(o);
    return a.code();
}
// Encoded operand bytes of push_i32 v (the 4 bytes after the opcode).
inline std::vector<uint8_t> encodedI32Operand(uint32_t v) {
    Assembler a(0);
    a.pushI32(v);
    return std::vector<uint8_t>(a.code().begin() + 2, a.code().end());
}

struct FlagSite {
    uint32_t offset;
    std::vector<uint8_t> before;    // encoded bytes right before the site
    std::vector<uint8_t> original;  // vanilla bytes at offset
    std::vector<uint8_t> after;     // encoded bytes right after the site
};

// 08D17348::func_68153e, the only builder of the replay request dictionary (one caller: the replay runner
// revived by the hub patch). push_1 -> push_0 at both sites = Story Resume: 0xECF98670 = false (the hub
// launches with func_2dce66 in the live session, no reload) and 0x248B4050 = false (the real save service).
// Each push is followed by op_149 x:11 (box bool) and preceded by ptr_set_i32 b:0: same length, no jumps move.
inline const FlagSite kBuilderReplayFlag{0x68198A, {0x67, 0x67, 0x85}, {0x1A, 0x90}, {0x81, 0xF7, 0x30}};   // 0xECF98670
inline const FlagSite kBuilderSandboxFlag{0x681920, {0x67, 0x67, 0x85}, {0x1A, 0x90}, {0x81, 0xF7, 0x30}};  // 0x248B4050

// 5B5EEFFE::func_04bc06 (main init) @04BD27: `if (main.f64 == 1) start = player_lucia else start =
// func_0336cd()` (character of the loaded save, else a random one). Comparing with 4 instead (the Replay
// reload mode) and changing the constant forces the starting character of a Replay. Written at the main
// launch that follows a Replay request with a forced character, put back once the main init has run
// (a new game, f64 == 1, must start with Lucia again).
inline const FlagSite kMainStartModeCmp{0x04BD2C, {0x4C, 0xFE, 0xC5}, {0x1A, 0x90},   // obj_get_i32 b:40 ; push_1
                                        {0x51, 0x3B, 0x30, 0x94, 0xA7, 0xB6}};          // jeq_i32 J:11
inline const FlagSite kMainStartCharOperand{0x04BD43, {0xF6, 0xC2}, {0x3E, 0x71, 0x1F, 0xA6},  // push_i32 d058819f
                                            {0xB1, 0xB3, 0x11, 0x9E, 0xD7, 0x7C, 0xC1}};       // call s:4 o:2B042

// 08D17348::func_703f7d, the step of the launch sequence that registers the mission's goal context. When the context
// is already there it answers 1 = failed; the story session always has it, since the mission's activity is open
//. The failed sequence starts the main's recovery (func_919d26: reload of the
// most recent save) and keeps the transition queue busy, so the hub's last launch stage and the retry after a death
// wait forever. During a Story Resume request
// "already there" is a success: @703FB6 push_1 -> push_0.
inline const FlagSite kGoalContextPresent{0x703FB6, {0x20, 0xA6, 0xD2}, {0x1A, 0x90}, {0x32, 0x6E, 0x2C, 0x95, 0xC2}};

// 17CA1D94::func_2c9944, the hub's "start" of an activity: func_2e73e7(activity, 1). An activity the story already
// started refuses event 1 and the launch would wait forever. For a Story Resume request that takes one over, @2C99FF:
// push_1 -> push_6 when it is in state 6 (ready, with the mission's lead-in waiting for the player): the hub resolves the
// script list again, which for the requested mission skips the lead-in. One whose activation rule said no is refused.
inline const FlagSite kActivityStartEvent{0x2C99FF, {0x01, 0xD9, 0x77, 0x5E}, {0x1A, 0x90},
                                          {0xB1, 0xB3, 0x85, 0xB7, 0xF8, 0x90, 0xC1}};   // call s:0 o:2E73E7

// Replacement bytes of the sites above.
inline std::vector<uint8_t> activityStartEventBytes(int event) {
    return encodedOp(event == 6 ? kOpPush6 : kOpPush1);
}
inline std::vector<uint8_t> builderFlagBytes(bool storyResume) {
    return encodedOp(storyResume ? kOpPush0 : kOpPush1);
}
inline std::vector<uint8_t> goalContextPresentBytes(bool success) {
    return encodedOp(success ? kOpPush0 : kOpPush1);
}
inline std::vector<uint8_t> mainStartModeBytes(bool forceOnReplay) {
    return encodedOp(forceOnReplay ? kOpPush4 : kOpPush1);
}
// character: joaat("player_lucia") 0xD058819F (vanilla) or joaat("player_jason") 0x072B3FF4.
inline std::vector<uint8_t> mainStartCharBytes(uint32_t character) {
    return encodedI32Operand(character);
}

}  // namespace deardiary_scrasm
