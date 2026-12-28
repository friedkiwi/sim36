#include "Monitor/CspReport.h"

#include <vector>

#include <fmt/format.h>

#include "Monitor/SnapshotInspection.h"
#include "Processors/Microcode/BusCoupler.h"
#include "Processors/Microcode/Channel.h"
#include "Processors/Microcode/ControlStore.h"
#include "Processors/Microcode/CspCore.h"
#include "Processors/Microcode/CspDebug.h"
#include "Processors/Microcode/CspInstructionSet.h"
#include "Processors/Microcode/CspTrace.h"

namespace sim36::monitor::cspreport {

using processors::microcode::CspDebug;
using processors::microcode::CspInstruction;
using processors::microcode::CspInstructionSet;
using processors::microcode::CspProcessorView;
using processors::microcode::CspTraceFile;
using processors::microcode::CspTraceRecord;
using processors::microcode::MicrocodeControlProcessor;

std::string state(MicrocodeControlProcessor& mc, const CspProcessorView& cp, const std::string& model)
{
    std::string out;
    if (cp.coupler == nullptr) {
        out += fmt::format("csp type microcode, machine model {}\n{}\n", model, mc.statusText());
        for (processors::microcode::BusCoupler* c : mc.busCouplers())
            out += MicrocodeControlProcessor::controllerStatusText(*c) + "\n";
    } else {
        out += MicrocodeControlProcessor::controllerStatusText(*cp.coupler) + "\n" + cp.coupler->statusText() + "\n";
    }
    out += snapshotview::cspRegisters(*cp.state, *cp.family);
    // The cards on the channel: their latches, requests and devices.
    const auto& cards = cp.channel->attachments();
    if (cards.empty()) out += "channel: no attachments\n";
    for (const auto& card : cards)
        for (const std::string& line : card->describe()) out += "channel: " + line + "\n";
    return out;
}

std::string historyRows(const CspProcessorView& cp, std::size_t count)
{
    std::string out;
    const CspDebug* d = cp.core->debugState();
    if (d == nullptr) return out;
    const std::vector<CspTraceRecord> records = d->history(count);
    for (std::size_t i = 0; i < records.size(); ++i) {
        const CspTraceRecord& r = records[i];
        if (i != 0 && records[i - 1].level != r.level) out += fmt::format("-- level {}\n", CspTraceFile::levelChar(r.level));
        // The words around it as they ran: the record before and after when
        // they are the neighbouring words, else control storage as it is
        // now.  An op 3 needs both: the word before decides JIO, the word
        // after is the instruction a prefix modifies.
        const auto wordBefore = [&](std::size_t k) {
            const CspTraceRecord& x = records[k];
            return (k != 0 && records[k - 1].address == x.address - 1)
                       ? records[k - 1].word
                       : cp.controlStore->word(static_cast<uint16_t>(x.address - 1));
        };
        const uint16_t next = r.secondWord != 0 ? r.secondWord
                              : (i + 1 < records.size() && records[i + 1].address == r.address + 1)
                                  ? records[i + 1].word
                                  : cp.controlStore->word(static_cast<uint16_t>(r.address + 1));
        const bool prefixed = i != 0 && records[i - 1].address == r.address - 1 &&
                              CspInstructionSet::decode(records[i - 1].word, r.word, cp.family->convention,
                                                        wordBefore(i - 1))
                                      .operation == processors::microcode::CspOperation::Prefix;
        const CspInstruction insn =
            CspInstructionSet::decode(r.word, next, cp.family->convention, wordBefore(i), prefixed);
        const std::string name = d->name(r.address);
        const std::string text = CspInstructionSet::disassemble(insn, cp.family->convention);
        if (name.empty()) out += fmt::format("{}  {}\n", CspTraceFile::format(r), text);
        else out += fmt::format("{}  {:<28} {}\n", CspTraceFile::format(r), text, name);
    }
    return out;
}

}  // namespace sim36::monitor::cspreport
