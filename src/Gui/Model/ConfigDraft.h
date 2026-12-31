// The copy of the machine definition that the Configuration tab edits, with
// every setting as text under the name ConfigCheck.h gives its field.
//
// Fields beside those of ConfigCheck.h:
//   storage/disk0/mode                 rw, ro, overlay
//   storage/autoinstall/cache
//   stations/<port.address>/output-path, signon-at-ipl
//   network/terminal/gui               default, on, off
//   network/terminal/multiplex
//   communications/line<n>/installed, snusnu-link
//   communications/line<n>/token-source  env:NAME or file:PATH; read only.
//                    snusnu-token is a typed token, which replaces it
//   advanced/machine/host-model, host-processor-model, signon-use-router,
//                    signon-statement, signon-request, listener-auto-signon,
//                    ws-interactive
// A switch is "on" or "off".
#pragma once

#include <map>
#include <string>
#include <vector>

#include "Configuration/ConfigCheck.h"
#include "Configuration/ConfigChoices.h"
#include "Configuration/EmulatorConfig.h"

namespace sim36::gui {

class ConfigDraft {
public:
    using Config = configuration::EmulatorConfig;
    using Field = configuration::ConfigField;
    using Problem = configuration::ConfigProblem;
    using Choice = configuration::choices::Choice;

    // The session's definition as it is now.  A draft without edits becomes
    // it; one with edits keeps them and takes what else the session changed.
    // True when the draft changed.
    bool follow(const Config& session);
    // Start again from `session`; edits are lost.
    void reset(const Config& session);
    void revert() { reset(Config(base_)); }
    bool edited() const;

    const Config& config() const { return draft_; }
    // Some text cannot be stored in the definition; config() has a value in
    // its place that the check refuses.
    bool hasUnreadableText() const { return !unreadable_.empty(); }

    std::string value(const Field& field) const;
    void set(const Field& field, const std::string& value);
    // What a list offers, and the value it has; empty for free text.
    std::vector<Choice> choices(const Field& field) const;
    // The setting has a meaning with the others as they are.
    bool applies(const Field& field) const;

    struct StationRow {
        std::string id, role, device, reach;
    };
    std::vector<StationRow> stations() const;
    // The new station's id; empty when every address is taken.
    std::string addStation();
    void removeStation(const std::string& id);

    // The firmware files the chosen model needs: none on the native CSP.
    std::vector<std::string> firmwareItems() const;

    // The check of the draft: what applying it would refuse.
    std::vector<Problem> refusals() const;
    // Those, and what report() added.
    std::vector<Problem> problems() const;
    // What applying the draft said.  A problem goes when its field changes.
    void report(std::vector<Problem> problems) { reported_ = std::move(problems); }
    // The message without the name of the object it is shown at.
    static std::string shortMessage(const Problem& problem);

private:
    std::vector<Choice> offered(const Field& field) const;
    void setMachine(const std::string& field, const std::string& value);
    void setStation(const std::string& id, const std::string& field, const std::string& value);
    void setLine(const std::string& object, const std::string& field, const std::string& value);
    std::string stationValue(const std::string& id, const std::string& field) const;
    std::string lineValue(const std::string& object, const std::string& field) const;
    void moveStation(configuration::StationConfig& station, const std::string& id);

    Config base_, draft_;
    std::map<std::string, std::string> unreadable_;   // Field::id() -> text
    std::vector<Problem> reported_;
};

}  // namespace sim36::gui
