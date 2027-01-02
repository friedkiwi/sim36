// Decoding and disassembling CSP instructions.  One 16-bit word, op code in
// bits 0-3; BX and BALX (2F80 / 2FC0) and IOBOC (B m D 0) take a second
// word.  The decoder is pure: it does not touch the machine, so the core,
// the monitor's disassembler and the instruction vectors share it.
//
// Bit numbering is IBM's: bit 0 is the most significant bit of the word.
// Rule ids (I-nn) are those of the research notes' instruction set chapter.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "Processors/Microcode/CspFamily.h"

namespace sim36::processors::microcode {

// What an instruction does, one value per distinct operation.  The core
// executes by this; the disassembler names it.
enum class CspOperation : uint8_t {
    Undefined,            // an encoding the instruction set leaves undefined: the CSP stops (01 §9)
    // ---- control transfer (ops 0, 1, 2, 3 after BFAB, F) ---------------
    Branch,               // 0 aaa
    BranchAndLink,        // 1 aaa
    Jump,                 // 2 c dd, c = 0-7, 9-E
    Return,               // 2F00
    BranchExtended,       // 2F80 aaaa
    BranchAndLinkExtended,// 2FC0 aaaa
    IoJump,               // 3 M dd after BFAB (JIO)
    HexBranchNumeric,     // F X R1 b 0
    HexBranchZone,        // F X R1 b 1
    // ---- the base + displacement prefix (op 3) ----------------------------
    Prefix,               // 3 S B dd
    // ---- op 4 ---------------------------------------------------------------
    LoadMain,             // LM: one main storage byte
    StoreMain,            // STM
    LoadMainHalfword,     // LMH: two main storage bytes, R2 += 2
    StoreMainHalfword,    // STMH
    LoadControl,          // LCS: control storage word
    LoadControlByte,      // LCSH: control storage byte into R1's high byte
    StoreControl,         // STCS
    StoreControlByte,     // STCSH
    ReadMspRegister,      // RMPRB: one MSP register byte, R2 -= 1
    ReadMspRegisterPair,  // RMPR2
    WriteMspRegister,     // WMPRB
    WriteMspRegisterPair, // WMPR2
    ReadStorageControl,   // op 4 f 3, X = 0, C = 0: the 2-byte storage control register (I-31)
    WriteStorageControl,  // op 4 f 7, X = 0, C = 0
    IoStorage,            // op 4 f 0-7 otherwise: one byte between storage and the device (I-33)
    // ---- immediates (ops 5, 8, 9, A, C, D) -----------------------------------
    TestMask,             // TM
    SetBitsOff,           // SBF
    SetBitsOn,            // SBN
    LoadImmediate,        // LI
    CompareImmediate,     // CI
    SubtractImmediate,    // SI
    // ---- ops 6 and 7 ----------------------------------------------------------
    Arithmetic,           // the function in bits 8-11 (I-54)
    MspRegisterImmediate, // 7 1 R X s nn (I-57)
    // ---- op E -------------------------------------------------------------------
    DirectLoad,           // L R1,[dd]
    DirectStore,          // ST R1,[dd]
    MoveRegister,         // MVR
    // ---- op F, other forms ---------------------------------------------------
    ShiftRight,           // SRL: the selected byte
    ShiftRightDouble,     // SRLD: the whole register
    MoveZoneToZone,       // MZZ
    MoveZoneToNumeric,    // MZN
    // ---- op B ---------------------------------------------------------------------
    IoLoad,               // IOL   (function 0)
    IoSense,              // IOS   (4)
    SenseInterruptLevel,  // SILSB (5)
    ProcessorSense,       // MPS   (6)
    IoControlLoad,        // IOCL  (8)
    ProcessorLoad,        // MPLF  (A)
    IoControlSense,       // IOCS  (C)
    IoBranch,             // IOBOC (D), two words
    ProcessorCheckHalt,   // BEA3: processor load E,3 (I-05)
};

struct CspInstruction {
    uint16_t word = 0;
    uint16_t secondWord = 0;
    uint8_t op = 0;          // bits 0-3
    int length = 1;          // words
    bool defined = true;     // false: an encoding the instruction set leaves undefined
    CspOperation operation = CspOperation::Undefined;
    // Decoded under a prefix (the word after an op-3 prefix): changes the
    // names of the immediates and of MVR from/to LSR 2A/2B (I-48).
    bool prefixed = false;

    // The fields as the instruction set lays them out (01 §2).  Which of
    // them an operation uses is the operation's business.
    bool x() const { return (word & 0x0800) != 0; }                        // bit 4
    uint8_t r1() const { return static_cast<uint8_t>((word >> 8) & 7); }   // bits 5-7
    uint8_t nibble1() const { return static_cast<uint8_t>((word >> 8) & 0xF); }  // bits 4-7: M, condition, MVR R1
    uint8_t function() const { return static_cast<uint8_t>((word >> 4) & 0xF); } // bits 8-11
    bool y() const { return (word & 0x0008) != 0; }                        // bit 12 (Y, C, h)
    uint8_t r2() const { return static_cast<uint8_t>(word & 7); }           // bits 13-15
    uint8_t low4() const { return static_cast<uint8_t>(word & 0xF); }      // bits 12-15
    uint8_t low8() const { return static_cast<uint8_t>(word & 0xFF); }     // bits 8-15
};

class CspInstructionSet {
public:
    static constexpr uint16_t kProcessorCheckHalt = 0xBEA3;
    // Processor load F,B: the op 3 after it is a JIO, not a prefix (I-22).
    static constexpr uint16_t kDisableBaseDisplacement = 0xBFAB;

    // How many words `word` takes (I-03): 2 for BX, BALX and IOBOC, else 1.
    // The op-3 prefix is an instruction of its own and is 1.
    static int lengthOf(uint16_t word);
    // Ops 4-A, C-E can follow a prefix (I-43).
    static bool prefixable(uint16_t word);
    // Processor load functions that take a register byte; the others take
    // a sub-code in bits 12-15 (02 §6.1, M = 7 PARKED).
    static bool processorLoadTakesRegister(uint8_t m);
    // Decode one instruction.  `secondWord` is the word after it: the
    // address word of BX/BALX/IOBOC, and for op 3 the instruction a prefix
    // would modify.  `previousWord` decides whether an op 3 is a JIO (I-22).
    // `prefixed`: the word is the one an op-3 prefix modifies.
    static CspInstruction decode(uint16_t word, uint16_t secondWord, CspConvention convention,
                                 uint16_t previousWord = 0, bool prefixed = false);
    // One line of disassembly: mnemonic and operands, no address.
    static std::string disassemble(const CspInstruction& insn, CspConvention convention);
    // The mnemonic alone.
    static std::string mnemonic(const CspInstruction& insn);
};

// What decode() makes of every instruction word, for the core's fetch.  The
// operation depends on the word alone, not on where it is stored, so a store
// into control storage leaves the table valid.  Only an op 3 depends on its
// neighbours; it goes through decode().
class CspDecodeTable {
public:
    // The one table, 64K bytes, made when a CSP core first asks for it.
    static const CspDecodeTable& instance();

    // The same answer as CspInstructionSet::decode().
    CspInstruction decode(uint16_t word, uint16_t secondWord, CspConvention convention, uint16_t previousWord,
                          bool prefixed) const
    {
        const auto op = static_cast<uint8_t>(word >> 12);
        if (op == 0x3 || (prefixed && !CspInstructionSet::prefixable(word)))
            return CspInstructionSet::decode(word, secondWord, convention, previousWord, prefixed);
        CspInstruction in;
        in.word = word;
        in.op = op;
        in.prefixed = prefixed;
        in.operation = operations_[word];
        if (in.operation == CspOperation::BranchExtended || in.operation == CspOperation::BranchAndLinkExtended ||
            in.operation == CspOperation::IoBranch) {
            in.length = 2;
            in.secondWord = secondWord;
        }
        in.defined = in.operation != CspOperation::Undefined;
        return in;
    }

private:
    CspDecodeTable();

    std::array<CspOperation, 0x10000> operations_{};
};

}  // namespace sim36::processors::microcode
