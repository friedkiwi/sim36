#include "Processors/Microcode/CspInstructionSet.h"

#include <cstdio>

namespace sim36::processors::microcode {

namespace {

using Op = CspOperation;

bool isBranchExtended(uint16_t word) { return word == 0x2F80 || word == 0x2FC0; }
// IOBOC is `B m D 0` and a target word (I-03, I-25).
bool isIoBranch(uint16_t word) { return (word & 0xF0FF) == 0xB0D0; }

Op decodeOp4(const CspInstruction& in)
{
    const uint8_t f = in.function();
    const bool x = in.x();
    const bool c = in.y();   // bit 12 is the step bit in op 4 (I-08)
    switch (f) {
    case 0x8: return Op::LoadMain;
    case 0x9: return c ? Op::LoadMain : Op::ReadMspRegister;
    case 0xA: return x ? Op::LoadControlByte : Op::LoadControl;
    case 0xB:
        if (c) return x ? Op::LoadControlByte : Op::LoadControl;
        return x ? Op::LoadMainHalfword : Op::ReadMspRegisterPair;
    case 0xC: return Op::StoreMain;
    case 0xD: return c ? Op::StoreMain : Op::WriteMspRegister;
    case 0xE: return x ? Op::StoreControlByte : Op::StoreControl;
    case 0xF:
        if (c) return x ? Op::StoreControlByte : Op::StoreControl;
        return x ? Op::StoreMainHalfword : Op::WriteMspRegisterPair;
    default: break;
    }
    // Functions 0-7.  f = 3 / 7 with X = 0 and C = 0 are the storage
    // control register, not I/O storage (I-31).
    if ((f == 0x3 || f == 0x7) && !x && !c) return f == 0x3 ? Op::ReadStorageControl : Op::WriteStorageControl;
    return Op::IoStorage;
}

Op decodeOpF(const CspInstruction& in)
{
    const uint16_t w = in.word;
    const uint8_t lo4 = in.low4();
    if (lo4 == 0) return Op::HexBranchNumeric;
    if (lo4 == 1) return Op::HexBranchZone;
    if (lo4 == 8 && in.function() == 0) return Op::ShiftRight;
    if (lo4 == 8 && in.function() == 2) return Op::ShiftRightDouble;
    // Move zone: F X R1 0 1 Z Y 1 R2 (I-59).
    if ((w & 0x00C8) == 0x0048) return (w & 0x0020) ? Op::MoveZoneToZone : Op::MoveZoneToNumeric;
    return Op::Undefined;   // I-61
}

Op decodeOpB(const CspInstruction& in)
{
    if (in.word == CspInstructionSet::kProcessorCheckHalt) return Op::ProcessorCheckHalt;
    switch (in.function()) {
    case 0x0: return Op::IoLoad;
    case 0x4: return Op::IoSense;
    case 0x5: return Op::SenseInterruptLevel;
    case 0x6: return Op::ProcessorSense;
    case 0x8: return Op::IoControlLoad;
    case 0xA: return Op::ProcessorLoad;
    case 0xC: return Op::IoControlSense;
    case 0xD: return in.low4() == 0 ? Op::IoBranch : Op::Undefined;
    default: return Op::Undefined;   // I-69
    }
}

Op decodeOperation(const CspInstruction& in, uint16_t next, uint16_t previous)
{
    const uint16_t w = in.word;
    if (in.prefixed && !CspInstructionSet::prefixable(w)) return Op::Undefined;   // I-43
    switch (in.op) {
    case 0x0: return Op::Branch;
    case 0x1: return Op::BranchAndLink;
    case 0x2: {
        const uint8_t c = in.nibble1();
        if (c == 0xF) {
            if (w == 0x2F00) return Op::Return;
            if (w == 0x2F80) return Op::BranchExtended;
            if (w == 0x2FC0) return Op::BranchAndLinkExtended;
            return Op::Undefined;   // I-18
        }
        return c == 0x8 ? Op::Undefined : Op::Jump;   // I-14: condition 8 is the S/34's
    }
    case 0x3:
        if (previous == CspInstructionSet::kDisableBaseDisplacement) return Op::IoJump;
        return CspInstructionSet::prefixable(next) ? Op::Prefix : Op::Undefined;   // I-43, I-53
    case 0x4: return decodeOp4(in);
    case 0x5: return Op::TestMask;
    case 0x6: {
        const uint8_t f = in.function();
        return (f == 0xA || f == 0xD) ? Op::Undefined : Op::Arithmetic;   // I-54
    }
    case 0x7: return in.x() ? Op::MspRegisterImmediate : Op::Arithmetic;   // I-57
    case 0x8: return Op::SetBitsOff;
    case 0x9: return Op::SetBitsOn;
    case 0xA: return Op::LoadImmediate;
    case 0xB: return decodeOpB(in);
    case 0xC: return Op::CompareImmediate;
    case 0xD: return Op::SubtractImmediate;
    case 0xE:
        if (w & 0x0080) return Op::MoveRegister;
        return in.x() ? Op::DirectStore : Op::DirectLoad;
    default: return decodeOpF(in);
    }
}

std::string hex(unsigned v, int digits)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "%0*x", digits, v);
    return buf;
}

std::string reg(uint8_t n) { return "r" + std::to_string(n); }
std::string regByte(uint8_t n, bool high) { return reg(n) + (high ? ".high" : ".low"); }

// A register number as the prefixed instruction sees it in an address or
// operand-2 position: 2 is the effective address, 3 the word stored there.
std::string operandReg(const CspInstruction& in, uint8_t n)
{
    if (in.prefixed && n == 2) return "ea";
    if (in.prefixed && n == 3) return "(ea)";
    return reg(n);
}

std::string operandByte(const CspInstruction& in, uint8_t n, bool high)
{
    return operandReg(in, n) + (high ? ".high" : ".low");
}

std::string mvrRegister1(uint8_t r)
{
    if (r < 8) return reg(r);
    if (r == 8) return "MAR";
    if (r == 9) return "MAB";
    return "lsr" + hex(r, 2);
}

const char* jumpName(uint8_t c)
{
    static const char* const names[16] = {"JCY", "JH",  "JL",  "JE",  "JP",  "JN",  "JZ",  "JFLG",
                                          "",    "JNH", "JNL", "JNE", "JNP", "JNN", "JNZ", ""};
    return names[c & 0xF];
}

const char* arithmeticName(uint8_t op, uint8_t f)
{
    static const char* const names[16] = {"ADDN", "XR",  "ZAR",  "OR", "CR", "NCR",  "NR",   "OCR",
                                          "DEC",  "ACYR", "SR.b", "AR", "SR", "AR.b", "SCYR", "INC"};
    (void)op;
    return names[f & 0xF];
}

// The address operand of the op-4 storage forms and how R2 moves.
std::string op4Address(const CspInstruction& in)
{
    const uint8_t f = in.function();
    std::string a = "(" + operandReg(in, in.r2()) + ")";
    switch (in.operation) {
    case Op::LoadMainHalfword:
    case Op::StoreMainHalfword: return a + "+2";
    case Op::ReadMspRegister:
    case Op::ReadMspRegisterPair:
    case Op::WriteMspRegister:
    case Op::WriteMspRegisterPair:
    case Op::ReadStorageControl:
    case Op::WriteStorageControl: return a + "-1";
    default: break;
    }
    if (!in.y()) return a;
    return a + ((f & 1) ? "-1" : "+1");
}

}  // namespace

int CspInstructionSet::lengthOf(uint16_t word) { return (isBranchExtended(word) || isIoBranch(word)) ? 2 : 1; }

// M = 7 loads what sense E reads back (PARKED) and takes a register byte
// too, as the research model has it.
bool CspInstructionSet::processorLoadTakesRegister(uint8_t m)
{
    return m == 0x0 || m == 0x2 || m == 0x6 || m == 0x7 || m == 0x9 || m == 0xA || m == 0xC;
}

bool CspInstructionSet::prefixable(uint16_t word)
{
    const unsigned op = word >> 12;
    return (op >= 0x4 && op <= 0xA) || op == 0xC || op == 0xD || op == 0xE;
}

CspInstruction CspInstructionSet::decode(uint16_t word, uint16_t secondWord, CspConvention, uint16_t previousWord,
                                         bool prefixed)
{
    CspInstruction in;
    in.word = word;
    in.op = static_cast<uint8_t>(word >> 12);
    in.prefixed = prefixed;
    in.length = lengthOf(word);
    in.secondWord = secondWord;
    in.operation = decodeOperation(in, secondWord, previousWord);
    // Only the two-word forms carry their second word; for the others it
    // was the look-ahead.
    if (in.operation != Op::BranchExtended && in.operation != Op::BranchAndLinkExtended &&
        in.operation != Op::IoBranch && in.operation != Op::Prefix)
        in.secondWord = 0;
    if (in.operation != Op::BranchExtended && in.operation != Op::BranchAndLinkExtended &&
        in.operation != Op::IoBranch)
        in.length = 1;
    in.defined = in.operation != Op::Undefined;
    return in;
}

CspDecodeTable::CspDecodeTable()
{
    for (std::size_t w = 0; w < operations_.size(); ++w)
        operations_[w] = CspInstructionSet::decode(static_cast<uint16_t>(w), 0, CspConvention::P3).operation;
}

const CspDecodeTable& CspDecodeTable::instance()
{
    static const CspDecodeTable table;
    return table;
}

std::string CspInstructionSet::mnemonic(const CspInstruction& in)
{
    switch (in.operation) {
    case Op::Undefined: return "DC";
    case Op::Branch: return "B";
    case Op::BranchAndLink: return "BAL";
    case Op::Jump: return jumpName(in.nibble1());
    case Op::Return: return "RETRN";
    case Op::BranchExtended: return "BX";
    case Op::BranchAndLinkExtended: return "BALX";
    case Op::IoJump: return "JIO";
    case Op::HexBranchNumeric: return "HBN";
    case Op::HexBranchZone: return "HBZ";
    case Op::Prefix: return "PFX";
    case Op::LoadMain: return "LM";
    case Op::StoreMain: return "STM";
    case Op::LoadMainHalfword: return "LMH";
    case Op::StoreMainHalfword: return "STMH";
    case Op::LoadControl: return "LCS";
    case Op::LoadControlByte: return "LCSH";
    case Op::StoreControl: return "STCS";
    case Op::StoreControlByte: return "STCSH";
    case Op::ReadMspRegister: return "RMPRB";
    case Op::ReadMspRegisterPair: return "RMPR2";
    case Op::WriteMspRegister: return "WMPRB";
    case Op::WriteMspRegisterPair: return "WMPR2";
    case Op::ReadStorageControl: return "RDSC";
    case Op::WriteStorageControl: return "WTSC";
    case Op::IoStorage: {
        const uint16_t w = in.word;
        return std::string((w & 0x0040) ? "RD" : "WT") + ((w & 0x0020) ? "CS" : "M");
    }
    case Op::TestMask: return in.prefixed && in.r1() == 3 ? "TMS" : "TM";
    case Op::SetBitsOff: return in.prefixed && in.r1() == 3 ? "SBFS" : "SBF";
    case Op::SetBitsOn: return in.prefixed && in.r1() == 3 ? "SBNS" : "SBN";
    case Op::LoadImmediate: return in.prefixed && in.r1() == 3 ? "LIS" : "LI";
    case Op::CompareImmediate: return in.prefixed && in.r1() == 3 ? "CIS" : "CI";
    case Op::SubtractImmediate: return in.prefixed && in.r1() == 3 ? "SIS" : "SI";
    case Op::Arithmetic: return arithmeticName(in.op, in.function());
    case Op::MspRegisterImmediate: return (in.word & 0x0100) ? "WMPR" : "RMPR";
    case Op::DirectLoad: return "L";
    case Op::DirectStore: return "ST";
    case Op::MoveRegister:
        // Prefixed MVR from LSR 2A / 2B is load address / load halfword (I-48).
        if (in.prefixed && (in.word & 0x0040) && (in.word & 0x3F) == 0x2A) return "LA";
        if (in.prefixed && (in.word & 0x0040) && (in.word & 0x3F) == 0x2B) return "LH";
        return "MVR";
    case Op::ShiftRight: return "SRL";
    case Op::ShiftRightDouble: return "SRLD";
    case Op::MoveZoneToZone: return "MZZ";
    case Op::MoveZoneToNumeric: return "MZN";
    case Op::IoLoad: return "IOL";
    case Op::IoSense: return "IOS";
    case Op::SenseInterruptLevel: return "SILSB";
    case Op::ProcessorSense: return "MPS";
    case Op::IoControlLoad: return "IOCL";
    case Op::ProcessorLoad:
    case Op::ProcessorCheckHalt: return "MPLF";
    case Op::IoControlSense: return "IOCS";
    case Op::IoBranch: return "IOBOC";
    }
    return "DC";
}

std::string CspInstructionSet::disassemble(const CspInstruction& in, CspConvention)
{
    const std::string m = mnemonic(in);
    const uint16_t w = in.word;
    const bool x = in.x();
    const uint8_t r1 = in.r1();
    const uint8_t r2 = in.r2();
    switch (in.operation) {
    case Op::Undefined: return m + " " + hex(w, 4) + " ; undefined";
    case Op::Branch:
    case Op::BranchAndLink: return m + " " + hex(w & 0x0FFF, 3);
    case Op::Jump: return m + " " + hex(in.low8(), 2);
    case Op::Return: return m;
    case Op::BranchExtended:
    case Op::BranchAndLinkExtended: return m + " " + hex(in.secondWord, 4);
    case Op::IoJump: return m + " " + hex(in.nibble1(), 1) + "," + hex(in.low8(), 2);
    case Op::HexBranchNumeric:
    case Op::HexBranchZone: return m + " " + regByte(r1, x) + "," + hex(in.function(), 1);
    case Op::Prefix: {
        const uint8_t base = r1;
        const std::string space = x ? "cs" : "ms";
        const std::string b = base == 0 ? "" : reg(base) + "+";
        return m + " " + space + "[" + b + hex(in.low8(), 2) + "]";
    }
    case Op::LoadMain:
    case Op::StoreMain:
    case Op::ReadMspRegister:
    case Op::WriteMspRegister: return m + " " + regByte(r1, x) + "," + op4Address(in);
    case Op::LoadControlByte:
    case Op::StoreControlByte: return m + " " + regByte(r1, true) + "," + op4Address(in);
    case Op::LoadMainHalfword:
    case Op::StoreMainHalfword:
    case Op::LoadControl:
    case Op::StoreControl:
    case Op::ReadMspRegisterPair:
    case Op::WriteMspRegisterPair:
    case Op::ReadStorageControl:
    case Op::WriteStorageControl: return m + " " + reg(r1) + "," + op4Address(in);
    case Op::IoStorage: {
        std::string a = "(" + operandReg(in, r2) + ")";
        if (w & 0x0008) a += (w & 0x0010) ? "-1" : "+1";
        return m + " " + hex(in.nibble1(), 1) + "," + a;
    }
    case Op::TestMask:
    case Op::SetBitsOff:
    case Op::SetBitsOn:
    case Op::LoadImmediate:
    case Op::CompareImmediate:
    case Op::SubtractImmediate: return m + " " + operandByte(in, r1, x) + "," + hex(in.low8(), 2);
    case Op::Arithmetic: {
        const uint8_t f = in.function();
        const bool word = in.op == 0x7;
        const std::string dst = word ? reg(r1) : regByte(r1, x);
        if (f == 0x0 || f == 0x8) return m + " " + dst + "," + std::to_string(in.low4() + 1);
        if (f == 0xF) return m + " " + dst;
        const bool src16 = word && f != 0xA && f != 0xD;
        return m + " " + dst + "," + (src16 ? operandReg(in, r2) : operandByte(in, r2, in.y()));
    }
    case Op::MspRegisterImmediate: {
        const uint8_t r = (w & 0x0400) ? 1 : 0;
        const std::string b = regByte(r, (w & 0x0200) != 0);
        const std::string msp = "msp" + hex(in.low8(), 2);
        return (w & 0x0100) ? m + " " + msp + "," + b : m + " " + b + "," + msp;
    }
    case Op::DirectLoad:
    case Op::DirectStore: return m + " " + reg(r1) + ",[" + hex(w & 0x7F, 2) + "]";
    case Op::MoveRegister: {
        const std::string a = mvrRegister1(in.nibble1());
        if (m != "MVR") return m + " " + a;
        const std::string l = "lsr" + hex(w & 0x3F, 2);
        return (w & 0x0040) ? m + " " + a + "<-" + l : m + " " + a + "->" + l;
    }
    case Op::ShiftRight: return m + " " + regByte(r1, x);
    case Op::ShiftRightDouble: return m + " " + reg(r1);
    case Op::MoveZoneToZone:
    case Op::MoveZoneToNumeric: return m + " " + regByte(r1, x) + "," + regByte(r2, (w & 0x0010) != 0);
    case Op::ProcessorCheckHalt: return m + " e,3 ; processor check halt";
    case Op::ProcessorLoad: {
        const uint8_t mod = in.nibble1();
        if (!CspInstructionSet::processorLoadTakesRegister(mod)) return m + " " + hex(mod, 1) + "," + hex(in.low4(), 1);
        return m + " " + hex(mod, 1) + "," + regByte(r2, in.y());
    }
    case Op::IoBranch: return m + " " + hex(in.nibble1(), 1) + "," + hex(in.secondWord & 0x0FFF, 3);
    case Op::IoLoad:
    case Op::IoSense:
    case Op::SenseInterruptLevel:
    case Op::ProcessorSense:
    case Op::IoControlLoad:
    case Op::IoControlSense: return m + " " + hex(in.nibble1(), 1) + "," + regByte(r2, in.y());
    }
    return m;
}

}  // namespace sim36::processors::microcode
