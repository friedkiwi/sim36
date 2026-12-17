// The few control storage words a System/36 control storage processor is
// asked for by SSP itself.
//
// SSP R4 and R5 #MSIPL read the control processor's task table before the
// pseudo IPL that "IPL from disk" asks for, through transient 03 ($NULC on
// the machine) with +0 bit 08 and bit 80: R4 reads 8 words at 42A0 and
// tests byte 7 for bits 3F, R5 reads 40 words and walks 6-byte entries
// from byte 12 for an active 8041 up to the FFFF terminator.  Either one
// answers SYS-2847 "Other tasks are running" when it finds one.
//
// The table is part of the nucleus ($NU4, loaded at 4000; its pointer
// vector names it at 405D and 4061) and has the same shape on every
// 5360, 5362, 5363 and 5364 microcode volume from SSP 3.0 to 5.1: a
// six-word header, ten three-word entries and an FFFF terminator at 42C4.
// The last three words read are past the table, in storage the module
// leaves at its link-edit fill.  What is modelled is the table after IPL
// with no other task: $IPL clears header byte 2 and byte 7 bits 3F as it
// hands over to the main storage processor, and nothing has made an
// entry.  The two header bits $IPL can set on another IPL path (byte 6
// 7F and byte 7 C0) are not set here; SSP does not read them.
//
// Nothing else in control storage is modelled, so a read outside this
// window has no answer.
#pragma once

#include <cstdint>
#include <optional>

namespace sim36::processors::controlstorage {

class CspTaskTable {
public:
    static constexpr int kFirstWord = 0x42A0;
    static constexpr int kTerminatorWord = 0x42C4;
    // One word past the last word SSP R5 reads (40 words from 42A0).
    static constexpr int kEndWord = 0x42C8;

    // The word at a control storage word address, or nothing outside the
    // modelled window.
    static constexpr std::optional<uint16_t> word(int address)
    {
        if (address < kFirstWord || address >= kEndWord) return std::nullopt;
        if (address == kFirstWord) return kHeaderFirst;
        if (address == kTerminatorWord) return kTerminator;
        if (address > kTerminatorWord) return kLinkEditFill;
        return 0x0000;
    }

private:
    static constexpr uint16_t kHeaderFirst = 0xFFFF;
    static constexpr uint16_t kTerminator = 0xFFFF;
    // The fill the microcode link editor leaves in storage a module
    // reserves but does not initialise.
    static constexpr uint16_t kLinkEditFill = 0xBFA9;
};

}  // namespace sim36::processors::controlstorage
