// The GUI's terminals: one session per station whose access is `gui`, kept
// connected from start-up and across `reset` and `ipl`, as the multiplexer
// keeps its clients.
//
// Threads: any thread may ask for a session or attach a terminal.  The
// session chassis, on its command thread, does the rest.  A terminal's
// callback may use its LocalTerminalSession but must not call this class.
#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Host/LocalTerminalSession.h"
#include "Host/StationBackend.h"
#include "Host/StationMultiplexer.h"
#include "Monitor/Tracer.h"

namespace sim36::host {

class LocalTerminals {
public:
    explicit LocalTerminals(monitor::Tracer* trace) : trace_(trace) {}
    // Closes every session; a terminal still attached is told.
    ~LocalTerminals();
    LocalTerminals(const LocalTerminals&) = delete;
    LocalTerminals& operator=(const LocalTerminals&) = delete;

    // ---- the program's side
    // The stations with a session, in port.address order.
    std::vector<std::string> stations() const;
    // nullptr when the station is not reached through the GUI.
    std::shared_ptr<LocalTerminalSession> session(const std::string& station) const;
    // Put a terminal on a station.  It first gets what the station shows: for
    // the console its current screen, for another display what was written
    // while no terminal was attached.  A terminal that replaces another on an
    // ordinary display gets no image; `reset station` brings one.
    bool attach(const std::string& station, LocalTerminalSession::Terminal terminal);
    // Once this returns no callback is running.
    void detach(const std::string& station);

    // ---- the chassis' side
    // Have a session for each of these stations and no other.
    void sync(const std::vector<std::string>& stations);
    // End a station's session: its display is off.  False when it has none.
    bool switchOff(const std::string& station);
    // A new session for a station whose session has ended; rebind() puts it
    // on the machine.  False when nothing had ended.
    bool renew(const std::string& station);
    // Put the sessions on a machine's stations.
    void rebind(const std::vector<MultiplexStationView>& stations);
    // Take them back, before the machine or its backends go.
    void reclaim();
    // `attached`: a machine has the stations.
    std::vector<TerminalSessionInfo> sessions(bool attached) const;

private:
    struct Entry {
        std::shared_ptr<LocalTerminalSession> session;
        StationBackend* backend = nullptr;
    };

    monitor::Tracer* trace_;
    mutable std::mutex gate_;
    std::map<std::string, Entry> entries_;
};

}  // namespace sim36::host
