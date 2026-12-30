#include "Devices/UnitBlock.h"

#include <fmt/format.h>

#include "Host/OperatorIo.h"

namespace sim36::devices {

namespace {

void dumpJobAssociation(machine::MachineState& m, int block)
{
    int jobTask = m.readAddr24(block + UnitBlock::kOffOwningJobTask);
    int jcb = m.readAddr24(block + UnitBlock::kOffJobControlBlock);
    bool taskWellFormed = jobTask != 0 && jobTask + 1 < m.backingBytes() && m.readHalf(jobTask) == 0xE3C2;   // "TB"
    host::print("  +62 job task     {:06X}  {}\n", jobTask,
               jobTask == 0 ? "none"
               : taskWellFormed ? "owning interactive job task (\"TB\")"
                                : "set, but no \"TB\" eyecatcher at target");
    host::print("  +65 JCB          {:06X}  {}\n", jcb, jcb == 0 ? "none" : "job control block");
    const char* verdict;
    if (jobTask != 0)
        verdict = "yes";
    else if (jcb != 0)
        verdict = "no; JCB set, no owning job task";
    else
        verdict = "no; no owning job task, no JCB";
    host::print("  resumable job    {}\n", verdict);
}

void dumpCpetTable(machine::MachineState& m, int block)
{
    int table = m.readAddr24(block + UnitBlock::kOffCpetTablePointer);
    if (table == 0) {
        host::print("  CPET table       NULL; not walked\n");
        return;
    }
    // The table holds at most twenty 16-byte entries with FF at byte zero of
    // the following slot: scan the twenty entry starts plus that terminator.
    for (int slot = 0; slot <= UnitBlock::kCpetMaximumEntries; slot++) {
        long long start = static_cast<long long>(table) + static_cast<long long>(slot) * UnitBlock::kCpetEntrySize;
        if (start < 0 || start >= m.backingBytes()) {
            host::print("  CPET table       truncated before slot {} (+{:04X})\n", slot, slot * UnitBlock::kCpetEntrySize);
            return;
        }
        if (m.readByte(static_cast<int>(start)) == 0xFF) {
            host::print("  CPET table       {} x 16-byte entries; FF terminator at slot {} (+{:04X}); valid\n", slot, slot,
                       slot * UnitBlock::kCpetEntrySize);
            return;
        }
        if (start + UnitBlock::kCpetEntrySize > m.backingBytes()) {
            host::print("  CPET table       truncated in entry {} (+{:04X})\n", slot, slot * UnitBlock::kCpetEntrySize);
            return;
        }
    }
    host::print("  CPET table       invalid: no FF terminator in 21 16-byte slots\n");
}

void dumpPointer(machine::MachineState& m, int block, int leftmost, int rightmost, const char* role)
{
    int pointer = m.readAddr24(block + leftmost);
    std::string target;
    if (pointer == 0)
        target = "NULL";
    else if (pointer < 0 || pointer + 1 >= m.backingBytes())
        target = "outside guest main storage";
    else
        target = fmt::format("target eye {:04X}", m.readHalf(pointer));
    host::print("  +{:02X} ptr [{:02X}..{:02X}] {:06X}  {}; {}\n", rightmost, leftmost, rightmost, pointer, target, role);
}

}  // namespace

void UnitBlock::dump(machine::MachineState& m, int block)
{
    host::print("unit block {:06X}{}\n", block, isWellFormed(m, block) ? " (TU)" : ", no \"TU\" eyecatcher");
    host::print("  +07 flags        {:02X} {}\n", m.readByte(block + kOffFlags),
               isSignedOn(m, block) ? "(signed on)" : "(not signed on)");
    host::print("  +0A class        {:02X}\n", m.readByte(block + kOffClass));
    host::print("  +27 state        {:02X}\n", m.readByte(block + kOffState));
    host::print("  +28 queue header {:04X}\n", m.readHalf(block + kOffQueueHeader));
    host::print("  +2A status       {:02X}\n", m.readByte(block + kOffStatus));
    host::print("  +2D chain        {:06X}\n", m.readAddr24(block + kOffChain));
    dumpJobAssociation(m, block);
    host::print("  +90..+9F raw     ");
    for (int i = 0x90; i <= 0x9F; i++) {
        if (i != 0x90) host::print(" ");
        host::print("{:02X}", m.readByte(block + i));
    }
    host::print("\n");
    dumpPointer(m, block, kOffActiveSessionPointer, kActiveSessionPointerRightmost, "active-session/replacement");
    dumpPointer(m, block, kOffPointerEnding95, kPointerEnding95Rightmost, "role unresolved; overlaps CPET pointer byte 0");
    dumpPointer(m, block, kOffCpetTablePointer, kCpetTablePointerRightmost, "CPET table");
    dumpCpetTable(m, block);
    host::print("  +99..+9A half    {:04X}\n", m.readHalf(block + 0x99));
}

}  // namespace sim36::devices
