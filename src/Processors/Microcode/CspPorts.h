// What the CSP core calls outside itself.  The core decodes and executes
// instructions; every instruction that reaches the MSP, an attachment or a
// processor register goes through one of these ports, so each part can be
// built and tested with a stand-in for the others.
//
//   CspMspPort        op 7 MSP register immediate forms, op 4 MSP register
//                     and main storage forms.  MspBridge implements it.
//   CspIoPort         op B I/O load/sense, I/O control load/sense, SILSB,
//                     IOBOC, the op-3 JIO and the op-4 I/O storage forms.
//                     Channel implements it.
//   CspProcessorPort  op B processor load and processor sense.
//                     CspProcessorControl implements it.
//   CspTraceSink      one record per executed instruction, for the trace and
//                     the cross-check against the research emulator.
//
// Changing a port changes more than one part: agree it first.
#pragma once

#include <cstdint>

#include "Processors/Microcode/CspState.h"

namespace sim36::processors::microcode {

class CspMspPort {
public:
    virtual ~CspMspPort() = default;

    // The MSP's register space, system addresses 000-1FF.
    virtual uint8_t readMspRegister(uint16_t address) = 0;
    virtual void writeMspRegister(uint16_t address, uint8_t value) = 0;
    virtual uint16_t readMspRegisterPair(uint16_t address) = 0;
    virtual void writeMspRegisterPair(uint16_t address, uint16_t value) = 0;

    // A CSP main storage byte access at a 16-bit address, extended through
    // the PACT CSP register (real) or an ATR group (translated).  False
    // means the access failed (a protected or invalid ATR): nothing was
    // stored or loaded, and the bridge has set the status the hardware sets;
    // the core raises the machine check.
    virtual bool readMain(uint16_t address, uint8_t& value) = 0;
    virtual bool writeMain(uint16_t address, uint8_t value) = 0;
};

class CspIoPort {
public:
    virtual ~CspIoPort() = default;

    // Op B functions 0, 4, 8, C: device = WR0 low of the running level
    // (00 is the channel itself), m = the modifier.
    virtual void ioLoad(uint8_t device, uint8_t m, uint8_t value) = 0;
    virtual uint8_t ioSense(uint8_t device, uint8_t m) = 0;
    virtual void ioControlLoad(uint8_t device, uint8_t m, uint8_t value) = 0;
    virtual uint8_t ioControlSense(uint8_t device, uint8_t m) = 0;
    // Op B function 5: the OR of the bits of every attachment whose
    // interrupt line is up at this interrupt address.
    virtual uint8_t senseInterruptLevelStatus(uint8_t interruptAddress) = 0;
    // IOBOC (op B function D) and JIO (op 3 after F,B): whether the
    // device's condition m is met.
    virtual bool ioCondition(uint8_t device, uint8_t m) = 0;
    // Op 4 functions 0-7: one byte between the core and the device.
    // toStorage: the device supplies `value`; else it takes `value`.
    virtual void ioStorage(uint8_t device, uint8_t m, bool toStorage, uint8_t& value) = 0;
};

class CspProcessorPort {
public:
    virtual ~CspProcessorPort() = default;

    // Op B function A.  For the register forms (m = 0, 2, 6, 9, A, C)
    // `operand` is the register byte; for the others it is the sub-code
    // (bits 12-15).
    virtual void processorLoad(uint8_t m, uint8_t operand) = 0;
    // Op B function 6.
    virtual uint8_t processorSense(uint8_t m) = 0;
};

// One executed instruction, as the cross-check compares it.
struct CspTraceRecord {
    uint64_t instruction = 0;     // CspState::instructions before it ran
    CspLevel level = CspLevel::Main;
    uint16_t address = 0;         // its own address
    uint16_t word = 0;
    uint16_t secondWord = 0;      // BX, BALX, IOBOC
    uint16_t src = 0;             // LSR 0B after it ran
};

class CspTraceSink {
public:
    virtual ~CspTraceSink() = default;
    virtual void instruction(const CspTraceRecord& record) = 0;
};

}  // namespace sim36::processors::microcode
