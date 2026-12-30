#include "Host/TerminalSession.h"

#include <fmt/format.h>

namespace sim36::host {

std::string opcodeName(WorkstationOpcode opcode)
{
    switch (opcode) {
        case WorkstationOpcode::NoOperation: return "NoOperation";
        case WorkstationOpcode::Invite: return "Invite";
        case WorkstationOpcode::OutputOnly: return "OutputOnly";
        case WorkstationOpcode::PutGet: return "PutGet";
        case WorkstationOpcode::SaveScreen: return "SaveScreen";
        case WorkstationOpcode::RestoreScreen: return "RestoreScreen";
        case WorkstationOpcode::ReadImmediate: return "ReadImmediate";
        case WorkstationOpcode::ReadScreen: return "ReadScreen";
        case WorkstationOpcode::CancelInvite: return "CancelInvite";
        case WorkstationOpcode::TurnOnMessageLight: return "TurnOnMessageLight";
        case WorkstationOpcode::TurnOffMessageLight: return "TurnOffMessageLight";
    }
    return std::to_string(static_cast<int>(opcode));
}

std::string flagsName(WorkstationRecordFlags flags)
{
    uint8_t f = flagsByte(flags);
    if (f == 0) return "None";
    struct Named { uint8_t bit; const char* name; };
    // Ascending value order, as a flags enumeration renders its members.
    static const Named named[] = {{0x01, "HelpInErrorState"}, {0x02, "TestRequest"}, {0x04, "SystemRequest"},
                                  {0x40, "Attention"}, {0x80, "DataStreamOutputError"}};
    std::string s;
    uint8_t covered = 0;
    for (const Named& n : named)
        if ((f & n.bit) != 0) {
            if (!s.empty()) s += ", ";
            s += n.name;
            covered = static_cast<uint8_t>(covered | n.bit);
        }
    if (covered != f) return std::to_string(static_cast<int>(f));
    return s;
}

std::string hexDash(const uint8_t* data, int length)
{
    std::string s;
    for (int i = 0; i < length; i++) {
        if (i != 0) s += '-';
        s += fmt::format("{:02X}", data[i]);
    }
    return s;
}

std::string WorkstationRecord::toString() const
{
    return fmt::format("{} flags={} {} bytes", opcodeName(opcode), flagsName(flags), data.size());
}

TerminalSessionInfo TerminalSessionInfo::of(const TerminalSession& session, const std::string& station,
                                            StationKind kind, State state)
{
    TerminalSessionInfo info;
    info.station = station;
    info.kind = kind;
    info.state = session.ready() ? state : State::Negotiating;
    info.peer = session.peer();
    info.terminalType = session.terminalType();
    info.connectedSince = session.connectedSince();
    info.traffic = session.traffic();
    return info;
}

const char* TerminalSessionInfo::stateText(State state)
{
    switch (state) {
        case State::Negotiating: return "negotiating";
        case State::Menu: return "menu";
        case State::Parked: return "parked";
        case State::Attached: return "attached";
    }
    return "";
}

}  // namespace sim36::host
