// The System/36 main storage processor instruction set.
//
// The model in one line: an opcode's high nibble is two 2-bit operand modes
// and its low nibble is the operation:
//
//     opcode = (mode1 << 6) | (mode2 << 4) | operation
//
// Instruction length follows from the high nibble alone, which is what lets
// a decoder advance without consulting the operation table.  The one
// exception is SVC, which is 3 to 6 bytes depending on the inline
// parameters its R-byte takes.  28 machine operations.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace sim36::processors {

// Which register or base an operand is reached through.
enum class OperandMode {
    Direct = 0,   // 2 operand bytes, an absolute address
    Xr1 = 1,      // 1 byte, displacement from index register 1
    Xr2 = 2,      // 1 byte, displacement from index register 2
    None = 3,     // absent, or - when both modes are 3 - displacement from the ARR
};

// The machine operations, one per mnemonic.  The executor switches on this
// rather than comparing mnemonic strings.
enum class Operation : uint8_t {
    Invalid,
    // F-nibble control forms.
    BC, JC, SVC, XFER, LPMR,
    // Two-address forms.
    ZAZ, AZ, SZ, MVX, ED, ITC, MVC, CLC, ALC, SLC,
    // One-address forms.
    ST, L, A, S, TBN, TBF, SBN, SBF, MVI, CLI, SRC, SLI,
    // The ARR-relative form with no operand-1 mode.
    LA,
};

class InstructionSet {
public:
    // The longest encoding: opcode, Q and two 2-byte operands, or an SVC with
    // three inline parameters.
    static constexpr int kMaxLength = 6;

    static constexpr uint8_t kSvcOpcode = 0xF4;
    // The second SVC op code: SSP 5.1 for the 5363/5364 is assembled with FC
    // where the 5360/5362 and 7.5 code has F4, and the Advanced/36 accepts
    // both.  Treating them alike boots the 5.1 volume.
    static constexpr uint8_t kSvcOpcodeAlt = 0xFC;
    // JC backwards: the displacement byte is unsigned and the sign is the op
    // code, F1 subtracts and F2 adds (SA21-9436 3-28).
    static constexpr uint8_t kJumpBackwardOpcode = 0xF1;

    static bool isSvc(uint8_t opcode) { return opcode == kSvcOpcode || opcode == kSvcOpcodeAlt; }
    static int modeWidth(OperandMode m) { return m == OperandMode::Direct ? 2 : 1; }
    static void modes(uint8_t opcode, OperandMode& m1, OperandMode& m2)
    {
        m1 = static_cast<OperandMode>((opcode >> 6) & 3);
        m2 = static_cast<OperandMode>((opcode >> 4) & 3);
    }
    // Operand widths in bytes; 0 means the operand is not present.
    static void operandWidths(uint8_t opcode, int& w1, int& w2);
    // Total length: opcode + Q-byte + operands.  Pass the R-byte for SVC;
    // without it every parameterised supervisor call desynchronises.
    static int length(uint8_t opcode, int rByte = -1);
    // The operation an opcode encodes, or Operation::Invalid if unassigned.
    static Operation operation(uint8_t opcode);
    // The mnemonic of an operation, or nullptr for Operation::Invalid.
    static const char* name(Operation op);
    // Mnemonic for an opcode, or nullptr if the encoding is unassigned.
    static const char* mnemonic(uint8_t opcode) { return name(operation(opcode)); }
    static const char* family(uint8_t opcode);
};

// One decoded instruction.  Renders to the same text the disassembler emits.
struct Instruction {
    int address = 0;
    uint8_t opcode = 0;
    uint8_t q = 0;
    std::optional<int> operand1;
    std::optional<int> operand2;
    int length = 0;
    Operation operation = Operation::Invalid;
    const char* mnemonic = nullptr;
    // The encoded bytes; the first `length` are meaningful.  A fixed array,
    // because the executor decodes every instruction and must not allocate.
    std::array<uint8_t, InstructionSet::kMaxLength> raw{};

    std::size_t rawLength() const { return static_cast<std::size_t>(length); }

    bool valid() const { return mnemonic != nullptr; }
    std::string operandText() const;
    std::string toString() const;
};

}  // namespace sim36::processors
