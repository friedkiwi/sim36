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

// What a sense delivers when it is more than a byte for the selected half of
// the register.  The byte forms (ioSense, ioControlSense, processorSense)
// stay; the core asks through the *Detail forms, whose defaults wrap them.
struct CspSensed {
    uint16_t value = 0;
    // Load the whole work register; the byte select is ignored (processor
    // sense 6 and channel IOS 3, the 16-bit I/O clocks, P-31; channel IOCS
    // 4/5, the bus state, 02 section 7).
    bool word = false;
    // Nothing is loaded: the register keeps its value (the panel's answer to
    // processor sense D and F).
    bool none = false;
    // The byte arrived with bad parity (sensed from the channel in forced
    // even parity mode, P-37): a later read of it is a data flow parity
    // check, PEB 10.  The core marks the register bytes it loaded.
    bool badParity = false;
};

class CspMspPort {
public:
    virtual ~CspMspPort() = default;

    // The MSP's register space, system addresses 000-1FF.
    virtual uint8_t readMspRegister(uint16_t address) = 0;
    virtual void writeMspRegister(uint16_t address, uint8_t value) = 0;
    virtual uint16_t readMspRegisterPair(uint16_t address) = 0;
    virtual void writeMspRegisterPair(uint16_t address, uint16_t value) = 0;
    // A register byte just written came from a CSP register byte with bad
    // parity: the MSP keeps the bad parity (section 18.4).
    virtual void markMspRegisterBadParity(uint16_t address) { (void)address; }
    // The CSP addressed the register space through a register byte with bad
    // parity: the MSP records the check too (section 18.4).
    virtual void mspAddressParityCheck(bool write, bool lowByte) { (void)write; (void)lowByte; }
    // A CSP main storage store of a byte with bad parity (section 18.4).
    virtual void mainStorageDataParityCheck(uint16_t address) { (void)address; }
    // True once after a main storage read that found an ECC error, which is
    // an MSP check to the CSP (section 18.4).
    virtual bool takeMainStorageCheck() { return false; }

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

    // Whether IOS m to this device has no effect, and its answer, `value`,
    // stays the same until the device settles the core first
    // (CspCore::settle).  Only such a sense can be in a loop the core sleeps
    // through.
    virtual bool steadySense(uint8_t device, uint8_t m, uint8_t& value)
    {
        (void)device;
        (void)m;
        (void)value;
        return false;
    }

    // The same senses with the word, no-data and parity answers.
    virtual CspSensed ioSenseDetail(uint8_t device, uint8_t m)
    {
        CspSensed r;
        r.value = ioSense(device, m);
        return r;
    }
    virtual CspSensed ioControlSenseDetail(uint8_t device, uint8_t m)
    {
        CspSensed r;
        r.value = ioControlSense(device, m);
        return r;
    }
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
    // The same with the word and no-data answers (sense 6 is 16 bits).
    virtual CspSensed processorSenseDetail(uint8_t m)
    {
        CspSensed r;
        r.value = processorSense(m);
        return r;
    }
    // Guest time moved on by `instructions` CSP instructions.  The core calls
    // it with 1 at the start of every step, before it samples the interrupt
    // requests, so the 8-ms timer and the I/O clocks advance with the
    // instruction count and a request they raise is seen at that sample.
    virtual void advance(uint64_t instructions) { (void)instructions; }
    // How many calls of advance(1) from now on would only move the time: no
    // request goes up, no attachment has anything to do.
    virtual uint64_t quietSteps() const { return 0; }
    // That many calls in one.
    virtual void passSteps(uint64_t steps) { (void)steps; }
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
