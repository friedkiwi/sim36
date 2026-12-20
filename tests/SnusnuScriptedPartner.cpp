// sim36_snusnu_partner: a scripted secondary SDLC partner on a snusnu
// concentrator, for gates that need a partner which ends a call on purpose
// and then answers the next one, as an OS/400 controller with switched
// disconnect does (it drops the connection after its last session ends and
// still accepts the next call).  It is test tooling, not part of the
// emulator, and carries no SNA sessions: it answers XIDs with a format-3
// XID (fixed part only), answers contact with link ready, and takes PIUs without reading
// them.
//
//   sim36_snusnu_partner [--url URL] [--token env:NAME|file:PATH]
//                        --cp NETID.CP --node BBBIIIII
//
// Commands on stdin, one per line:
//   hangup    end the current call (circuit close), as the partner would
//   ignore    stop answering XIDs and contact (the partner is gone)
//   answer    answer them again
//   quit      leave
// It reports on stdout, one line each: "partner: ready", "partner: xid",
// "partner: contacted", "partner: hung up", "partner: call ended",
// "partner: lost <why>".  Exit status 0 after quit, 1 when the link fails.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Configuration/EmulatorConfig.h"
#include "Devices/CommLinkBackend.h"
#include "Host/SnusnuLink.h"
#include "Host/SnusnuProtocol.h"

using namespace sim36;
using devices::CommLinkEvent;
using devices::CommLinkEventKind;
using Bytes = std::vector<uint8_t>;

namespace {

// A format-3 XID for a secondary T2.1 station without APPN: the fixed part
// only (SNA Formats, XID3), no negotiation state, no control-point name, as
// a System/36 secondary's own XID3 is laid out:
//   +0 format 3, type 2; +1 length; +2..5 node ID (block, ID number);
//   +8 INIT-SELF / BIND support; +9 no negotiation; +17..18 DLC section;
//   +19 secondary link station; +21..22 maximum BTU; +27 window.
Bytes xid3(uint32_t node)
{
    Bytes x(29, 0);
    x[0] = 0x32;
    x[1] = static_cast<uint8_t>(x.size());
    x[2] = static_cast<uint8_t>(node >> 24);
    x[3] = static_cast<uint8_t>(node >> 16);
    x[4] = static_cast<uint8_t>(node >> 8);
    x[5] = static_cast<uint8_t>(node);
    x[8] = 0xA0;
    x[9] = 0x80;
    x[17] = 0x01;
    x[18] = 0x0B;
    x[19] = 0x00;                  // secondary
    x[21] = 0x01;
    x[22] = 0x09;                  // 265-byte BTU
    x[27] = 0x07;
    return x;
}

void say(const std::string& line)
{
    std::printf("partner: %s\n", line.c_str());
    std::fflush(stdout);
}

[[noreturn]] void usage()
{
    std::fprintf(stderr, "usage: sim36_snusnu_partner [--url URL] [--token env:NAME|file:PATH] --cp NETID.CP "
                         "--node BBBIIIII\n");
    std::exit(2);
}

}  // namespace

int main(int argc, char** argv)
{
    std::string url, tokenSource, cp;
    uint32_t node = 0;
    bool haveNode = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) usage();
            return argv[++i];
        };
        if (a == "--url") url = value();
        else if (a == "--token") tokenSource = value();
        else if (a == "--cp") cp = value();
        else if (a == "--node") {
            const std::string v = value();
            if (v.size() != 8 || v.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) usage();
            node = static_cast<uint32_t>(std::stoul(v, nullptr, 16));
            haveNode = true;
        } else usage();
    }
    host::SnaName cpName;
    if (cp.empty() || !haveNode || !host::SnaName::parse(cp, cpName)) usage();
    if (url.empty()) url = configuration::CommLineConfig::kDefaultSnusnuUrl;

    host::SnusnuLinkSettings settings;
    settings.name = "partner";
    settings.url = url;
    settings.softwareVersion = "partner";
    settings.protocol.localCp = cpName.qualified();
    settings.credential = [tokenSource](std::string& token, std::string& error) {
        if (tokenSource.empty()) {
            token.clear();
            return true;
        }
        return host::readCredential(tokenSource, token, error);
    };
    host::SnusnuLink link(settings);
    link.enable();

    std::mutex gate;
    std::vector<std::string> commands;
    std::atomic<bool> inputDone{false};
    std::thread reader([&] {
        std::string line;
        while (std::getline(std::cin, line)) {
            std::lock_guard<std::mutex> lock(gate);
            commands.push_back(line);
        }
        inputDone = true;
    });
    reader.detach();

    bool answering = true;
    bool ready = false;
    for (;;) {
        std::vector<std::string> todo;
        {
            std::lock_guard<std::mutex> lock(gate);
            todo.swap(commands);
        }
        for (const std::string& c : todo) {
            if (c == "hangup") {
                link.disconnect();
                say("hung up");
            } else if (c == "ignore") {
                answering = false;
                say("ignoring calls");
            } else if (c == "answer") {
                answering = true;
                say("answering calls");
            } else if (c == "quit") {
                link.terminate();
                return 0;
            }
        }
        if (inputDone && todo.empty()) {
            std::lock_guard<std::mutex> lock(gate);
            if (commands.empty()) {
                link.terminate();
                return 0;
            }
        }
        CommLinkEvent e;
        if (!link.pollEvent(e)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        switch (e.kind) {
        case CommLinkEventKind::LineReady:
            if (!ready) say("ready");
            ready = true;
            break;
        case CommLinkEventKind::PermanentError:
            say("lost " + e.detail);
            return 1;
        case CommLinkEventKind::XidReceived:
            if (!answering || e.response) break;
            link.sendXid(xid3(node), true, e.pollFinal);
            say("xid");
            break;
        case CommLinkEventKind::ContactReceived:
            if (!answering) break;
            link.contact();
            say("contacted");
            break;
        case CommLinkEventKind::TestReceived:
            if (answering && !e.response) link.sendTest(e.data, true, e.pollFinal);
            break;
        case CommLinkEventKind::Disconnected:
        case CommLinkEventKind::CarrierLost:
            say("call ended");
            break;
        default:
            break;
        }
    }
}
