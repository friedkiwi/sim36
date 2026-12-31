#include "Gui/Model/ConfigDraft.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#include <fmt/format.h>

#include "Configuration/SettingRules.h"
#include "Firmware/FirmwareTable.h"
#include "Monitor/ConfigurationRenderer.h"

namespace sim36::gui {

using configuration::CommLineConfig;
using configuration::CspKind;
using configuration::EmulatorConfig;
using configuration::Secret;
using configuration::StationAccess;
using configuration::StationConfig;
using configuration::StationRoute;
namespace settings = configuration::settings;
namespace choices_ = configuration::choices;

namespace {

// In place of a number that cannot be read; every rule refuses it.
constexpr int kUnreadable = -1;

struct Text {
    const char* field;
    std::string EmulatorConfig::*member;
};
constexpr Text kTexts[] = {
    {"csp-attachments", &EmulatorConfig::cspAttachments}, {"ipl-type", &EmulatorConfig::iplType},
    {"ipl-source", &EmulatorConfig::iplSourceName},       {"host-model", &EmulatorConfig::hostModel},
    {"host-processor-model", &EmulatorConfig::hostProcessorModel},
};

struct Switch {
    const char* field;
    bool EmulatorConfig::*member;
};
constexpr Switch kSwitches[] = {
    {"signon-use-router", &EmulatorConfig::consoleSignOnUseRouter},
    {"signon-statement", &EmulatorConfig::consoleSignOnStatement},
    {"signon-request", &EmulatorConfig::consoleSignOnRequest},
    {"listener-auto-signon", &EmulatorConfig::listenerAutoSignOn},
    {"ws-interactive", &EmulatorConfig::wsInteractive},
};

struct Number {
    const char* field;
    int EmulatorConfig::*member;
    int base;
    int digits;
};
constexpr Number kNumbers[] = {
    {"ipl-option", &EmulatorConfig::iplOption, 16, 4},
    {"task-work-area-sectors", &EmulatorConfig::taskWorkAreaSectors, 10, 1},
    {"host-processor-feature", &EmulatorConfig::hostProcessorFeature, 16, 4},
    {"signon-router-key", &EmulatorConfig::consoleSignOnRouterKey, 16, 1},
};

struct LineText {
    const char* field;
    std::string CommLineConfig::*member;
};
constexpr LineText kLineTexts[] = {
    {"snusnu", &CommLineConfig::snusnuUrl},
    {"snusnu-ca-file", &CommLineConfig::snusnuCaFile},
    {"snusnu-cp", &CommLineConfig::snusnuLocalCp},
    {"snusnu-partner", &CommLineConfig::snusnuPartner},
};

template <typename Table>
auto find(const Table& table, const std::string& field)
{
    const auto at = std::find_if(std::begin(table), std::end(table), [&](const auto& t) { return field == t.field; });
    return at == std::end(table) ? nullptr : &*at;
}

std::string onOff(bool on) { return on ? "on" : "off"; }

int readNumber(const std::string& text, int base)
{
    const char* digits = base == 16 ? "0123456789abcdefABCDEF" : "0123456789";
    if (text.empty() || text.size() > 8 || text.find_first_not_of(digits) != std::string::npos) return kUnreadable;
    const unsigned long value = std::strtoul(text.c_str(), nullptr, base);
    return value > 0x7FFFFFFF ? kUnreadable : static_cast<int>(value);
}

// "512K", "512" or "default".
int readStorage(std::string text)
{
    if (text == "default") return 0;
    if (!text.empty() && (text.back() == 'K' || text.back() == 'k')) text.pop_back();
    const int kb = readNumber(text, 10);
    return kb == 0 ? kUnreadable : kb;
}

std::string endpointText(const std::string& host, int port) { return port == 0 ? "" : host + ":" + std::to_string(port); }

// An empty text is port 0.  False when the text is no endpoint.
bool readEndpoint(const std::string& text, std::string& host, int& port)
{
    if (text.empty()) {
        port = 0;
        return true;
    }
    if (settings::parseEndpoint(text, 1, host, port)) return true;
    port = kUnreadable;
    return false;
}

StationConfig* station(EmulatorConfig& c, const std::string& id)
{
    for (StationConfig& s : c.stations)
        if (s.id() == id) return &s;
    return nullptr;
}
const StationConfig* station(const EmulatorConfig& c, const std::string& id)
{
    return station(const_cast<EmulatorConfig&>(c), id);
}

// The number in "line3" or "twx1-3".
int objectNumber(const std::string& object) { return object.empty() ? -1 : object.back() - '0'; }

std::string typedToken(const CommLineConfig& l) { return l.snusnuToken ? l.snusnuToken->reveal() : std::string(); }

// The media in the drives are not part of the draft.
void copyMedia(EmulatorConfig& to, const EmulatorConfig& from)
{
    to.diskettePath = from.diskettePath;
    to.disketteReadOnly = from.disketteReadOnly;
    to.tape = from.tape ? std::make_unique<configuration::TapeConfig>(*from.tape) : nullptr;
}

bool sameLine(const CommLineConfig& a, const CommLineConfig& b)
{
    return a.line == b.line && a.protocol == b.protocol && a.snusnu == b.snusnu && a.snusnuUrl == b.snusnuUrl &&
           a.snusnuTokenSource == b.snusnuTokenSource && typedToken(a) == typedToken(b) &&
           a.snusnuCaFile == b.snusnuCaFile && a.snusnuLocalCp == b.snusnuLocalCp && a.snusnuPartner == b.snusnuPartner;
}

// The items of a list by key: what the draft has as `base` had it becomes
// what `session` has, additions and removals included.
template <typename Item, typename Key, typename Same>
void mergeItems(std::vector<Item>& draft, const std::vector<Item>& base, const std::vector<Item>& session, Key key, Same same)
{
    const auto in = [&key](const std::vector<Item>& list, const Item& item) -> const Item* {
        const auto at = std::find_if(list.begin(), list.end(), [&](const Item& i) { return key(i) == key(item); });
        return at == list.end() ? nullptr : &*at;
    };
    std::vector<Item> merged;
    for (const Item& d : draft) {
        const Item* was = in(base, d);
        const Item* now = in(session, d);
        if (was == nullptr || !same(d, *was)) merged.push_back(d);
        else if (now != nullptr) merged.push_back(*now);
    }
    for (const Item& s : session)
        if (in(base, s) == nullptr && in(draft, s) == nullptr) merged.push_back(s);
    draft = std::move(merged);
}

// Bring what `session` changed since `base` into a draft with edits.  An
// edited setting keeps the edit.
void mergeSession(EmulatorConfig& draft, const EmulatorConfig& base, const EmulatorConfig& session)
{
    const auto unedited = [&](auto member) { return draft.*member == base.*member; };
    const auto take = [&](auto... members) {
        if ((unedited(members) && ...)) ((draft.*members = session.*members), ...);
    };
    using C = EmulatorConfig;
    take(&C::volumePath, &C::volumeReadOnly, &C::volumeOverlay);
    take(&C::autoinstallCache);
    take(&C::taskWorkAreaSectors);
    take(&C::iplType);
    take(&C::iplSourceName);
    take(&C::iplOption);
    take(&C::listenerAutoSignOn);
    take(&C::consoleSignOnRouterKey);
    take(&C::consoleSignOnUseRouter);
    take(&C::consoleSignOnStatement);
    take(&C::consoleSignOnRequest);
    take(&C::wsInteractive);
    take(&C::stationMultiplex);
    take(&C::terminalGui);
    take(&C::multiplexHost, &C::multiplexPort);
    // A model brings its CSP, storage and host identity.
    take(&C::model, &C::modelOrigin, &C::modelEvidence, &C::cspType, &C::cspAttachments, &C::mainStorageKb, &C::hostModel,
         &C::hostProcessorFeature, &C::hostProcessorModel);
    // With the same model and CSP the rest stands alone.
    if (draft.model == session.model && draft.cspType == session.cspType && base.model == session.model &&
        base.cspType == session.cspType) {
        take(&C::cspAttachments);
        take(&C::mainStorageKb);
        take(&C::hostModel);
        take(&C::hostProcessorFeature);
        take(&C::hostProcessorModel);
    }
    for (std::size_t bus = 0; bus < draft.twx1.size(); ++bus)
        if (draft.twx1[bus] == base.twx1[bus]) draft.twx1[bus] = session.twx1[bus];
    for (const auto* list : {&base.firmwarePaths, &session.firmwarePaths})
        for (const auto& entry : *list) {
            const std::string item = entry.first;
            const auto path = [&item](const C& c) {
                const auto at = c.firmwarePaths.find(item);
                return at == c.firmwarePaths.end() ? std::string() : at->second;
            };
            if (path(draft) != path(base)) continue;
            if (session.firmwarePaths.count(item) != 0) draft.firmwarePaths[item] = path(session);
            else draft.firmwarePaths.erase(item);
        }
    mergeItems(draft.stations, base.stations, session.stations, [](const StationConfig& s) { return s.id(); },
               [](const StationConfig& a, const StationConfig& b) { return a == b; });
    mergeItems(draft.commLines, base.commLines, session.commLines, [](const CommLineConfig& l) { return l.line; }, sameLine);
}

bool sameDefinition(const EmulatorConfig& a, const EmulatorConfig& b)
{
    if (a.modelExplicit() != b.modelExplicit()) return false;
    if (monitor::ConfigurationRenderer::renderCommands(a) != monitor::ConfigurationRenderer::renderCommands(b)) return false;
    return std::equal(a.commLines.begin(), a.commLines.end(), b.commLines.begin(), b.commLines.end(),
                      [](const CommLineConfig& x, const CommLineConfig& y) {
                          return x.snusnuTokenSource == y.snusnuTokenSource && typedToken(x) == typedToken(y);
                      });
}

const char* routeName(StationRoute route)
{
    switch (route) {
    case StationRoute::Cable: return "twx1";
    case StationRoute::NotPlugged: return "not-plugged";
    case StationRoute::Gui: return "gui";
    case StationRoute::Multiplex: return "multiplex";
    case StationRoute::Listener: return "listener";
    }
    return "";
}

}  // namespace

// ---- the draft and the session's definition ------------------------------------

void ConfigDraft::reset(const Config& session)
{
    base_ = session;
    draft_ = session;
    unreadable_.clear();
    reported_.clear();
}

bool ConfigDraft::edited() const { return !unreadable_.empty() || !sameDefinition(draft_, base_); }

bool ConfigDraft::follow(const Config& session)
{
    const bool detected = !session.modelExplicit() && session.model != base_.model;
    copyMedia(base_, session);
    copyMedia(draft_, session);
    if (!detected && sameDefinition(session, base_)) return false;
    if (!edited()) {
        const std::vector<Problem> kept = std::move(reported_);
        reset(session);
        reported_ = kept;
        return true;
    }
    mergeSession(draft_, base_, session);
    if (!session.modelExplicit() && !draft_.modelExplicit() && draft_.model == base_.model &&
        draft_.cspType == base_.cspType) {
        // The IPL detects the model; nobody chose it, nor a CSP that brings one.
        draft_.model = session.model;
        draft_.modelOrigin = session.modelOrigin;
        draft_.modelEvidence = session.modelEvidence;
        if (draft_.hostModel == base_.hostModel) draft_.hostModel = session.hostModel;
        if (draft_.hostProcessorFeature == base_.hostProcessorFeature)
            draft_.hostProcessorFeature = session.hostProcessorFeature;
        if (draft_.hostProcessorModel == base_.hostProcessorModel) draft_.hostProcessorModel = session.hostProcessorModel;
    }
    base_ = session;
    return true;
}

// ---- reading -------------------------------------------------------------------

std::string ConfigDraft::value(const Field& f) const
{
    if (const auto at = unreadable_.find(f.id()); at != unreadable_.end()) return at->second;
    if (f.page == "stations") return stationValue(f.object, f.field);
    if (f.page == "communications") return lineValue(f.object, f.field);
    if (f.object == "firmware") {
        const auto at = draft_.firmwarePaths.find(f.field);
        return at == draft_.firmwarePaths.end() ? std::string() : at->second;
    }
    if (f.page == "storage") {
        if (f.field == "path") return draft_.volumePath;
        if (f.field == "cache") return draft_.autoinstallCache;
        return draft_.volumeOverlay ? "overlay" : draft_.volumeReadOnly ? "ro" : "rw";
    }
    if (f.page == "network") {
        if (f.object == "multiplex") return draft_.multiplexHost + ":" + std::to_string(draft_.multiplexPort);
        if (f.field == "gui") return draft_.terminalGui ? onOff(*draft_.terminalGui) : "default";
        if (f.field == "multiplex") return onOff(draft_.stationMultiplex);
        const configuration::Twx1Config& t = draft_.twx1.at(static_cast<std::size_t>(objectNumber(f.object)));
        return endpointText(t.host, t.port);
    }
    if (f.field == "model") return draft_.modelExplicit() ? draft_.model : "auto";
    if (f.field == "csp-type") return draft_.cspType;
    if (f.field == "storage") return draft_.mainStorageKb == 0 ? "default" : std::to_string(draft_.mainStorageKb) + "K";
    if (const Text* t = find(kTexts, f.field)) return draft_.*t->member;
    if (const Switch* s = find(kSwitches, f.field)) return onOff(draft_.*s->member);
    if (const Number* n = find(kNumbers, f.field))
        return n->base == 16 ? fmt::format("{:0{}X}", draft_.*n->member, n->digits) : std::to_string(draft_.*n->member);
    return {};
}

std::string ConfigDraft::stationValue(const std::string& id, const std::string& field) const
{
    const StationConfig* s = station(draft_, id);
    if (s == nullptr) return {};
    if (field == "id") return s->id();
    if (field == "role") return s->role;
    if (field == "device-code") return s->deviceCode;
    if (field == "access") return stationAccessName(s->access);
    if (field == "listen") return endpointText(s->listenHost, s->listenPort);
    if (field == "output") return s->printerOutput;
    if (field == "output-path") return s->printerOutputPath;
    if (field == "paper") return s->printerPaper;
    if (field == "signon-at-ipl") return onOff(s->signOnAtIpl);
    return {};
}

std::string ConfigDraft::lineValue(const std::string& object, const std::string& field) const
{
    const CommLineConfig* l = draft_.findCommLine(objectNumber(object));
    if (field == "installed") return onOff(l != nullptr);
    if (l == nullptr) return field == "snusnu-link" ? "off" : "";
    if (field == "snusnu-link") return onOff(l->snusnu);
    if (field == "snusnu-token") return typedToken(*l);
    if (field == "token-source") return l->snusnuTokenSource;
    const LineText* t = find(kLineTexts, field);
    return t != nullptr ? l->*t->member : std::string();
}

std::vector<ConfigDraft::StationRow> ConfigDraft::stations() const
{
    std::vector<StationRow> rows;
    for (const StationConfig& s : draft_.stations)
        rows.push_back({s.id(), s.role, s.deviceCode, s.isPrinter() ? s.printerOutput : routeName(draft_.routeOf(s, true))});
    std::sort(rows.begin(), rows.end(), [](const StationRow& a, const StationRow& b) { return a.id < b.id; });
    return rows;
}

std::vector<std::string> ConfigDraft::firmwareItems() const
{
    std::vector<std::string> items;
    if (draft_.cspKind() != CspKind::Microcode) return items;
    if (const firmware::RosImage* ros = firmware::findRosImage(draft_.model)) items.push_back(ros->item);
    if (const firmware::RosImage* panel = firmware::findPanelImage(draft_.model)) items.push_back(panel->item);
    return items;
}

// A value that is set but not offered stays, as one more choice.
std::vector<ConfigDraft::Choice> ConfigDraft::choices(const Field& f) const
{
    std::vector<Choice> all = offered(f);
    const std::string now = value(f);
    if (all.empty() || now.empty() || f == Field::machine("storage")) return all;
    const auto at = std::find_if(all.begin(), all.end(), [&](const Choice& c) {
        return std::equal(c.value.begin(), c.value.end(), now.begin(), now.end(),
                          [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
    });
    if (at == all.end()) all.push_back({now, {}});
    else at->value = now;
    return all;
}

std::vector<ConfigDraft::Choice> ConfigDraft::offered(const Field& f) const
{
    if (f.page == "stations") {
        const StationConfig* s = station(draft_, f.object);
        if (s == nullptr) return {};
        if (f.field == "role") return choices_::stationRoles(s->port, s->address);
        if (f.field == "device-code") return choices_::deviceCodes(s->isPrinter());
        if (f.field == "output") return choices_::printerOutputs();
        if (f.field == "paper") return choices_::printerPapers();
        std::vector<Choice> out;
        if (f.field == "id") {
            for (int port = 0; port <= 7; ++port)
                for (int address = 0; address <= 6; ++address)
                    if (draft_.findStation(port, address) == nullptr || (port == s->port && address == s->address))
                        out.push_back({fmt::format("{}.{}", port, address), {}});
        } else if (f.field == "access") {
            for (StationAccess a : {StationAccess::Default, StationAccess::Gui, StationAccess::Multiplex, StationAccess::Listener})
                if (settings::stationAccessRefusal(*s, a).empty())
                    out.push_back({stationAccessName(a), {}});
        }
        return out;
    }
    if (f.page != "machine") return {};
    if (f.field == "model") {
        std::vector<Choice> out = {{"auto", {}}};
        for (Choice& m : choices_::models()) out.push_back(std::move(m));
        return out;
    }
    if (f.field == "storage") {
        std::vector<Choice> out = {{"default", {}}};
        for (int kb : choices_::storage(draft_.model).sizesKb) out.push_back({std::to_string(kb) + "K", {}});
        return out;
    }
    if (f.field == "csp-type") return choices_::cspTypes(draft_);
    if (f.field == "csp-attachments") return choices_::cspAttachments(draft_.cspType, draft_.model);
    if (f.field == "ipl-source") return choices_::iplSources();
    if (f.field == "ipl-type") return choices_::iplTypes();
    return {};
}

bool ConfigDraft::applies(const Field& f) const
{
    if (f.page == "stations") {
        const StationConfig* s = station(draft_, f.object);
        if (s == nullptr) return false;
        const bool printer = s->isPrinter();
        if (f.field == "id") return !s->isConsole();
        if (f.field == "output") return printer;
        if (f.field == "output-path") return printer && settings::outputTakesPath(s->printerOutput);
        if (f.field == "paper") return printer && (s->printerOutput == "pdfout" || s->printerOutput == "tray" || s->printerOutput == "console");
        if (f.field == "listen") {
            if (printer) return s->printerOutput == "tn5250";
            if (s->isConsole() || s->access == StationAccess::Listener) return !s->isConsole();
            return s->access == StationAccess::Default && draft_.routeOf(*s, true) == StationRoute::Listener;
        }
        if (f.field == "device-code" || f.field == "access" || f.field == "signon-at-ipl") return !printer;
        return true;
    }
    if (f.object == "multiplex") return draft_.stationMultiplex || draft_.multiplexerNeeded(true);
    if (f.page == "communications") {
        const CommLineConfig* l = draft_.findCommLine(objectNumber(f.object));
        if (f.field == "installed") return true;
        if (l == nullptr) return false;
        if (f.field == "snusnu-link") return true;
        return l->snusnu;
    }
    if (f.object == "firmware" || f.field == "csp-attachments" || f.field == "ipl-option")
        return draft_.cspKind() == CspKind::Microcode;
    if (f.field.rfind("host-", 0) == 0) return draft_.machineModel().hostedM36;
    if (f.field == "signon-router-key") return draft_.consoleSignOnUseRouter;
    return true;
}

// ---- changing ------------------------------------------------------------------

void ConfigDraft::set(const Field& f, const std::string& value)
{
    unreadable_.erase(f.id());
    reported_.erase(std::remove_if(reported_.begin(), reported_.end(), [&](const Problem& p) { return p.field == f; }),
                    reported_.end());
    bool readable = true;
    if (f.page == "stations") {
        setStation(f.object, f.field, value);
        return;
    }
    if (f.page == "communications") {
        setLine(f.object, f.field, value);
        return;
    }
    if (f.object == "firmware") {
        if (value.empty()) draft_.firmwarePaths.erase(f.field);
        else draft_.firmwarePaths[f.field] = value;
    } else if (f.page == "storage") {
        if (f.field == "path") {
            draft_.volumePath = value;
        } else if (f.field == "cache") {
            draft_.autoinstallCache = value;
        } else {
            draft_.volumeOverlay = value == "overlay";
            draft_.volumeReadOnly = value == "ro";
        }
    } else if (f.object == "multiplex") {
        readable = !value.empty() && readEndpoint(value, draft_.multiplexHost, draft_.multiplexPort);
        if (!readable) draft_.multiplexPort = kUnreadable;
    } else if (f.page == "network" && f.field == "gui") {
        if (value == "default") draft_.terminalGui.reset();
        else draft_.terminalGui = value == "on";
    } else if (f.page == "network" && f.field == "multiplex") {
        draft_.stationMultiplex = value == "on";
    } else if (f.page == "network") {
        configuration::Twx1Config& t = draft_.twx1.at(static_cast<std::size_t>(objectNumber(f.object)));
        readable = readEndpoint(value, t.host, t.port);
    } else if (f.field == "storage") {
        draft_.mainStorageKb = readStorage(value);
        readable = draft_.mainStorageKb != kUnreadable;
    } else if (const Number* n = find(kNumbers, f.field)) {
        draft_.*n->member = readNumber(value, n->base);
        readable = draft_.*n->member != kUnreadable;
    } else {
        setMachine(f.field, value);
    }
    if (!readable) unreadable_[f.id()] = value;
}

void ConfigDraft::setMachine(const std::string& field, const std::string& value)
{
    if (const Text* t = find(kTexts, field)) {
        draft_.*t->member = value;
    } else if (const Switch* s = find(kSwitches, field)) {
        draft_.*s->member = value == "on";
    } else if (field == "csp-type") {
        // A model nobody chose becomes the type's.
        draft_.selectCspType(value);
        draft_.dropStorageTheModelLacks();
    } else if (field == "model") {
        if (value == "auto") draft_.chooseModelAutomatically();
        else draft_.chooseModel(value);
        // Keep only what the new model can have.
        draft_.dropStorageTheModelLacks();
        if (draft_.mainStorageKb == 0) unreadable_.erase(Field::machine("storage").id());
        const std::vector<Choice> types = choices_::cspTypes(draft_);
        const bool known = std::any_of(types.begin(), types.end(), [&](const Choice& c) { return c.value == draft_.cspType; });
        if (!known && !types.empty()) draft_.cspType = types.front().value;
        // The host's settings now have the model's values.
        unreadable_.erase(Field::advanced("host-processor-feature").id());
    }
}

void ConfigDraft::setStation(const std::string& id, const std::string& field, const std::string& value)
{
    StationConfig* s = station(draft_, id);
    if (s == nullptr) return;
    const std::string listen = Field::station(*s, "listen").id();
    if (field == "id") {
        moveStation(*s, value);
    } else if (field == "role") {
        s->changeRole(value);
    } else if (field == "device-code") {
        s->deviceCode = value;
        s->deviceCodeGiven = true;
    } else if (field == "access") {
        configuration::parseStationAccess(value, s->access);
    } else if (field == "listen") {
        if (!readEndpoint(value, s->listenHost, s->listenPort)) unreadable_[listen] = value;
    } else if (field == "output") {
        // Another output with a path starts from this one's.
        s->changeOutput(value, s->printerOutputPath);
        if (s->listenPort == 0) unreadable_.erase(listen);
    } else if (field == "output-path") {
        s->printerOutputPath = value;
        // The missing path is reported at the output.
        reported_.erase(std::remove_if(reported_.begin(), reported_.end(),
                                       [&](const Problem& p) { return p.field == Field::station(*s, "output"); }),
                        reported_.end());
    } else if (field == "paper") {
        s->printerPaper = value;
    } else if (field == "signon-at-ipl") {
        s->signOnAtIpl = value == "on";
    }
}

void ConfigDraft::moveStation(StationConfig& s, const std::string& id)
{
    if (id.size() != 3 || id == s.id() || station(draft_, id) != nullptr) return;
    const std::string listen = Field::station(s, "listen").id();
    s.port = id[0] - '0';
    s.address = id[2] - '0';
    if (const auto at = unreadable_.find(listen); at != unreadable_.end()) {
        unreadable_[Field::station(s, "listen").id()] = at->second;
        unreadable_.erase(at);
    }
}

std::string ConfigDraft::addStation()
{
    for (int port = 0; port <= 7; ++port)
        for (int address = 0; address <= 6; ++address) {
            if (draft_.findStation(port, address) != nullptr) continue;
            StationConfig s;
            s.port = port;
            s.address = address;
            if (s.isConsole()) s.role = "console";
            draft_.stations.push_back(s);
            return s.id();
        }
    return {};
}

void ConfigDraft::removeStation(const std::string& id)
{
    auto& all = draft_.stations;
    all.erase(std::remove_if(all.begin(), all.end(), [&](const StationConfig& s) { return s.id() == id; }), all.end());
    unreadable_.erase(Field{"stations", id, "listen"}.id());
    reported_.erase(std::remove_if(reported_.begin(), reported_.end(),
                                   [&](const Problem& p) { return p.field.page == "stations" && p.field.object == id; }),
                    reported_.end());
}

void ConfigDraft::setLine(const std::string& object, const std::string& field, const std::string& value)
{
    const int number = objectNumber(object);
    if (field == "installed") {
        if (value == "on") draft_.findOrCreateCommLine(number);
        else draft_.removeCommLine(number);
        return;
    }
    CommLineConfig* l = draft_.findCommLine(number);
    if (l == nullptr) return;
    if (field == "snusnu-link") {
        l->snusnu = value == "on";
    } else if (field == "snusnu-token") {
        l->snusnuToken = value.empty() ? nullptr : std::make_shared<const Secret>(value);
        // Without a typed token the session's variable or file counts again.
        const CommLineConfig* before = base_.findCommLine(number);
        l->snusnuTokenSource = value.empty() && before != nullptr ? before->snusnuTokenSource : std::string();
    } else if (const LineText* t = find(kLineTexts, field)) {
        l->*t->member = value;
    }
}

// ---- problems ------------------------------------------------------------------

std::vector<ConfigDraft::Problem> ConfigDraft::refusals() const
{
    std::vector<Problem> all = configuration::checkDraft(draft_, true);
    // The check knows no rule for some numbers.
    for (const Number& n : kNumbers) {
        const Field f = std::string(n.field) == "ipl-option" ? Field::machine(n.field) : Field::advanced(n.field);
        const bool there = std::any_of(all.begin(), all.end(), [&](const Problem& p) { return p.field == f; });
        if (!there && unreadable_.count(f.id()) != 0)
            all.push_back({f, n.base == 16 ? "needs a hex number" : "needs a number", false});
    }
    return all;
}

std::vector<ConfigDraft::Problem> ConfigDraft::problems() const
{
    std::vector<Problem> all = refusals();
    for (const Problem& p : reported_) {
        const bool there = std::any_of(all.begin(), all.end(), [&](const Problem& q) { return q.field == p.field; });
        if (!there) all.push_back(p);
    }
    return all;
}

std::string ConfigDraft::shortMessage(const Problem& p)
{
    std::string text = p.message;
    const auto drop = [&text](const std::string& prefix) {
        if (text.size() <= prefix.size() || text.rfind(prefix, 0) != 0) return;
        const std::string rest = text.substr(prefix.size());
        if (rest.rfind("and ", 0) != 0) text = rest;
    };
    if (p.field.page == "stations") {
        drop("station " + p.field.object + ": ");
        drop("station " + p.field.object + " ");
        // The field is emptied for that.
        const std::string off = " or off";
        if (p.field.field == "listen" && text.size() > off.size() && text.compare(text.size() - off.size(), off.size(), off) == 0)
            text.resize(text.size() - off.size());
    }
    if (p.field == Field::machine("storage")) {
        // The field shows the model and the size.
        const std::size_t sizes = text.find("; ");
        if (sizes != std::string::npos) text.erase(0, sizes + 2);
    }
    if (p.field.page == "communications") drop(p.field.object + ": ");
    if (p.field.page == "network") {
        drop("twx1: ");
        drop("set terminal multiplex ");
    }
    return text;
}

}  // namespace sim36::gui
