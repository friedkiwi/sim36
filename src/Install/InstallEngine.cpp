#include "Install/InstallEngine.h"

#include <algorithm>
#include <cctype>
#include <regex>
#include <set>
#include <utility>

#include <fmt/format.h>

namespace sim36::install {

namespace {

std::string upper(std::string s)
{
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool contains(const std::string& haystack, const std::string& needle)
{
    return haystack.find(needle) != std::string::npos;
}

bool wordChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }


std::string joinRows(const std::vector<std::string>& rows)
{
    std::string s;
    for (const std::string& row : rows) {
        std::string r = row;
        while (!r.empty() && r.back() == ' ') r.pop_back();
        s += r;
        s += '\n';
    }
    return s;
}
}  // namespace

std::string ScreenSnapshot::visibleText() const { return joinRows(visible); }
std::string ScreenSnapshot::allText() const { return joinRows(all); }

InstallEngine::InstallEngine(const ReleaseDefinition& definition, InstallTarget& target,
                             std::map<std::string, std::string> volumes)
    : d_(definition), t_(target), volumes_(std::move(volumes))
{
}

std::vector<std::string> InstallEngine::sysMessages(const std::string& text)
{
    static const std::regex sys("SYS-[0-9]{4}");
    std::vector<std::string> found;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), sys); it != std::sregex_iterator(); ++it)
        if (std::find(found.begin(), found.end(), it->str()) == found.end()) found.push_back(it->str());
    return found;
}

std::vector<std::string> InstallEngine::requestedVolumes(const std::string& text)
{
    static const std::regex number("Insert (?:microcode )?diskette:?[ ]*([0-9]{1,2})[ ]+of[ ]+[0-9]{1,2}");
    static const std::regex label("(?:Label|Volume ID)[ .]*-[ ]*([A-Z0-9#@$][A-Z0-9#@$-]{0,13})");
    std::vector<std::string> found;
    if (text.find("Insert") == std::string::npos) return found;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), label); it != std::sregex_iterator(); ++it)
        found.push_back((*it)[1].str());
    std::smatch m;
    if (std::regex_search(text, m, number)) found.push_back(m[1].str());
    return found;
}

std::string InstallEngine::pendingMessage(const std::string& text)
{
    static const std::regex options("SYS-[0-9]{4}(?=[ ]+Options)");
    std::string last;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), options); it != std::sregex_iterator(); ++it)
        last = it->str();
    return last;
}

std::string InstallEngine::requestedProgramVolume(const std::string& text)
{
    static const std::regex request("volume number are[ .]*([A-Z0-9#@$][A-Z0-9#@$/-]*, ?[0-9]{1,2})");
    std::string last;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), request); it != std::sregex_iterator(); ++it)
        last = (*it)[1].str();
    return last;
}

std::vector<std::string> InstallEngine::installedPrograms() const
{
    std::vector<std::string> names;
    for (const LicensedProgram& p : d_.programs) {
        if (!p.skipped.empty()) continue;
        bool all = true;
        for (const std::string& m : p.installedMessages)
            all = all && std::find(seenInstalled_.begin(), seenInstalled_.end(), m) != seenInstalled_.end();
        if (all) names.push_back(p.name);
    }
    return names;
}

void InstallEngine::noteInstalled(const std::string& text)
{
    // Every "... has/have been installed" line SSP shows is reported once;
    // the definition's installedMessages are checked against these.
    static const std::regex line(R"(([A-Za-z0-9][^\n]*? (?:has|have) been installed))");
    for (std::sregex_iterator it(text.begin(), text.end(), line), end; it != end; ++it) {
        std::string m = (*it)[1].str();
        while (!m.empty() && m.back() == ' ') m.pop_back();
        if (std::find(seenInstalled_.begin(), seenInstalled_.end(), m) != seenInstalled_.end()) continue;
        seenInstalled_.push_back(m);
        t_.progress("SSP: " + m);
    }
}

std::string InstallEngine::expand(const std::string& value) const
{
    std::string out = value;
    const std::string token = "{date}";
    for (std::size_t at = out.find(token); at != std::string::npos; at = out.find(token))
        out.replace(at, token.size(), d_.iplDate);
    return out;
}

std::string InstallEngine::describe(const Step& s) const
{
    switch (s.kind) {
    case StepKind::WaitScreen: return fmt::format("wait up to {}s for W1 to show '{}'", s.timeoutSeconds, s.text);
    case StepKind::WaitStopped:
        return s.text.empty() ? fmt::format("wait up to {}s for SSP to stop the machine", s.timeoutSeconds)
                              : fmt::format("wait up to {}s for SSP to stop the machine or wait at '{}'",
                                            s.timeoutSeconds, s.text);
    case StepKind::Send: return "press " + s.text;
    case StepKind::Answer: return fmt::format("answer '{}' with '{}'", s.text, expand(s.value));
    case StepKind::TypeAtCursor: return fmt::format("type '{}'", s.text);
    case StepKind::InsertVolume: return "insert volume " + s.text;
    case StepKind::EjectDiskette: return "eject the diskette";
    case StepKind::IplFromDisk: return "IPL from the fixed disk";
    case StepKind::SelectPrograms:
        return fmt::format("mark the licensed programs on the CNFIGSSP panels until W1 shows '{}'", s.text);
    case StepKind::ReadMessages:
        return fmt::format("read the console's messages for up to {}s until W1 shows '{}'", s.timeoutSeconds, s.text);
    case StepKind::PowerOff: return "power the machine off";
    case StepKind::PanelLoad: return fmt::format("press panel Load, function {}, data {}", s.text, s.value);
    case StepKind::WaitSrc: return fmt::format("wait up to {}s for SRC {}", s.timeoutSeconds, s.text);
    }
    return "?";
}

InstallFailure InstallEngine::run()
{
    inserted_ = d_.setup.empty() ? d_.iplVolume : d_.setup.volume;
    return runSteps(d_.steps, "", checkPrograms_, true, !d_.setup.empty());
}

InstallFailure InstallEngine::runChecks()
{
    inserted_.clear();
    return runSteps(d_.signOn, " (sign-on)", true, false, false);
}

InstallFailure InstallEngine::runSteps(const std::vector<Step>& first, const char* firstLabel, bool programChecks,
                                       bool verifyInstalled, bool withSetup)
{
    InstallFailure failure;
    checkBaseline_ = t_.condition().checks;
    struct Entry {
        const Step* step;
        const char* label;
        Stage stage;
    };
    std::vector<Entry> all;
    const auto add = [&all](const std::vector<Step>& steps, const char* label, Stage stage) {
        for (const Step& s : steps) all.push_back({&s, label, stage});
    };
    std::vector<Step> reload;
    if (withSetup) {
        reload = {{StepKind::InsertVolume, d_.iplVolume, "", 0, ""},
                  {StepKind::PanelLoad, "2", "0000", 0, "Reload from volume " + d_.iplVolume}};
        add(d_.setup.steps, " (CSP setup)", Stage::Setup);
        add(reload, " (CSP setup)", Stage::Setup);
    }
    add(first, firstLabel, Stage::Install);
    add(d_.successCheck, " (success check)", Stage::Install);
    if (programChecks) add(d_.programChecks, " (licensed program check)", Stage::Install);
    add(d_.shutdown, " (shutdown)", Stage::Shutdown);
    const std::size_t total = all.size();
    int number = 0;
    const Step* firstShutdown = d_.shutdown.empty() || !verifyInstalled ? nullptr : &d_.shutdown.front();
    for (const Entry& entry : all) {
        const Step& step = *entry.step;
        if (&step == firstShutdown) {
            // Every program the definition installs must have said so.
            for (const LicensedProgram& p : d_.programs) {
                if (!p.skipped.empty()) continue;
                for (const std::string& m : p.installedMessages)
                    if (std::find(seenInstalled_.begin(), seenInstalled_.end(), m) == seenInstalled_.end()) {
                        failure.failed = true;
                        failure.step = "the licensed programs";
                        failure.reason = p.name + ": SSP never reported '" + m + "'";
                        failure.hint = "its CNFIGSSP item or media request may be wrong";
                        failure.screen = t_.screen().visibleText();
                        return failure;
                    }
            }
        }
        stage_ = entry.stage;
        currentStep_ = fmt::format("step {} of {}{}: {}", ++number, total, entry.label, describe(step));
        t_.step(number, static_cast<int>(total), step.what);
        try {
            checkCancelled();
            if (!step.what.empty()) t_.progress(step.what);
            runStep(step);
        } catch (const PoweredOff&) {
            continue;
        } catch (const host::Cancelled&) {
            failure.cancelled = true;
            failure.step = currentStep_;
            return failure;
        } catch (const Abort& a) {
            failure.failed = true;
            failure.step = currentStep_;
            failure.reason = a.reason;
            failure.hint = a.hint;
            try {
                failure.screen = a.screen.empty() ? t_.screen().visibleText() : a.screen;
                const std::string src = t_.condition().src;
                if (!src.empty() && !contains(failure.reason, "SRC " + src)) failure.reason += "; SRC " + src;
            } catch (const std::exception& e) {
                failure.screen = std::string("(W1 could not be read: ") + e.what() + ")";
            }
            return failure;
        }
    }
    return failure;
}

void InstallEngine::checkCancelled() const
{
    if (cancel_ != nullptr) cancel_->check();
}

void InstallEngine::pause(int milliseconds)
{
    checkCancelled();
    t_.pause(milliseconds);
    checkCancelled();
}

bool InstallEngine::poweredOff(const MachineCondition& c) const
{
    return stage_ == Stage::Shutdown && !c.running && c.cspStop == processors::microcode::CspStop::PowerOff;
}

void InstallEngine::checkMachine(const MachineCondition& c, bool mayStop) const
{
    if (c.checks > checkBaseline_)
        throw Abort{"machine check: " + c.lastCheck, "use `panic` to capture the diagnostics"};
    if (poweredOff(c)) throw PoweredOff{};
    if (!c.running && !mayStop)
        throw Abort{"the machine stopped" + (c.src.empty() ? std::string() : " with SRC " + c.src) +
                        (c.stopReason.empty() ? std::string() : ": " + c.stopReason),
                    "the step did not complete"};
}

void InstallEngine::loaded(const std::string& before)
{
    const MachineCondition c = t_.condition();
    checkBaseline_ = c.checks;
    answeredScreen_.clear();
    staleScreen_ = c.src.empty() ? std::string() : before;
}

bool InstallEngine::stale(const std::string& text)
{
    if (staleScreen_.empty()) return false;
    if (text == staleScreen_) return true;
    staleScreen_.clear();
    return false;
}

void InstallEngine::runStep(const Step& s)
{
    if (s.kind != StepKind::PowerOff && poweredOff(t_.condition())) throw PoweredOff{};
    switch (s.kind) {
    case StepKind::WaitScreen:
    case StepKind::WaitStopped:
        waitFor(s);
        return;
    case StepKind::Send:
        // Sys Req and Attn are out of band: they need no invitation.
        if (s.text == "SysReq" || s.text == "Attn")
            settledScreen();
        else
            invitedScreen();
        send(s.text);
        return;
    case StepKind::Answer:
        answer(s.text, expand(s.value));
        return;
    case StepKind::TypeAtCursor:
        typeAtCursor(expand(s.text), true);
        return;
    case StepKind::SelectPrograms:
        selectPrograms(s);
        return;
    case StepKind::ReadMessages:
        readMessages(s);
        return;
    case StepKind::PowerOff:
        t_.powerOff();
        return;
    case StepKind::PanelLoad: {
        const std::string before = t_.screen().visibleText();
        t_.panelLoad(std::stoi(s.text), s.value);
        loaded(before);
        return;
    }
    case StepKind::WaitSrc:
        waitForSrc(s);
        return;
    case StepKind::InsertVolume:
        insert(s.text);
        return;
    case StepKind::EjectDiskette:
        t_.ejectDiskette();
        inserted_.clear();
        return;
    case StepKind::IplFromDisk: {
        const std::string before = t_.screen().visibleText();
        t_.iplFromDisk();
        loaded(before);
        inserted_.clear();
        return;
    }
    }
}

void InstallEngine::typeAtCursor(const std::string& text, bool invited)
{
    const ScreenSnapshot snap = invited ? invitedScreen() : settledScreen();
    const ScreenField* target = nullptr;
    for (const ScreenField& f : snap.inputFields)
        if (f.row == snap.cursorRow && snap.cursorCol >= f.col && snap.cursorCol < f.col + f.length) target = &f;
    for (const ScreenField& f : snap.inputFields) {
        if (target != nullptr) break;
        if (f.row > snap.cursorRow || (f.row == snap.cursorRow && f.col >= snap.cursorCol)) target = &f;
    }
    if (target == nullptr || !t_.typeInto(target->row, target->col, text))
        throw Abort{"W1 has no input field at or after the cursor", "the panel is not the one the definition expects"};
    if (verbose_) t_.progress(fmt::format("type '{}' at {},{}", text, target->row, target->col));
}

namespace {

// The first input field after `label` on the screen (on its row after it,
// or on a later row), or nullptr.  The label is matched as whole words.
// Whether the last non-blank row of the screen holds `text`.
bool lastLineHolds(const ScreenSnapshot& snap, const std::string& text)
{
    for (auto row = snap.visible.rbegin(); row != snap.visible.rend(); ++row)
        if (row->find_first_not_of(' ') != std::string::npos) return contains(*row, text);
    return false;
}

const ScreenField* fieldAfter(const ScreenSnapshot& snap, const std::string& label)
{
    const std::string wanted = upper(label);
    int labelRow = 0, labelEnd = 0;
    for (std::size_t r = 0; r < snap.all.size() && labelRow == 0; ++r) {
        const std::string row = upper(snap.all[r]);
        for (std::size_t at = row.find(wanted); at != std::string::npos; at = row.find(wanted, at + 1)) {
            const bool startOk = at == 0 || !wordChar(row[at - 1]);
            const std::size_t end = at + wanted.size();
            const bool endOk = end >= row.size() || !wordChar(row[end]) || !wordChar(wanted.back());
            if (startOk && endOk) {
                labelRow = static_cast<int>(r) + 1;
                labelEnd = static_cast<int>(end) + 1;   // 1-based column after the label
                break;
            }
        }
    }
    if (labelRow == 0) return nullptr;
    const ScreenField* first = nullptr;
    for (const ScreenField& f : snap.inputFields)
        if (f.row > labelRow || (f.row == labelRow && f.col >= labelEnd)) {
            first = &f;
            break;
        }
    // A row of bypass fields (CNFIGSSP's '*' and '&' columns) before the
    // entry field: the operator types into the entry field on that row.
    if (first != nullptr && first->bypass)
        for (const ScreenField& f : snap.inputFields)
            if (!f.bypass && f.row == first->row && f.col > first->col) return &f;
    return first;
}

}  // namespace

void InstallEngine::selectPrograms(const Step& s)
{
    // One pass per panel; a panel that answers Enter with a note ("IDDU is
    // required and will be added") is shown again and passed again.
    std::set<std::string> offered;
    for (int panel = 0; panel < 60; ++panel) {
        const ScreenSnapshot snap = settledScreen();
        if (contains(snap.visibleText(), s.text)) {
            for (const LicensedProgram& p : d_.programs)
                if (p.skipped.empty() && offered.count(p.name) == 0)
                    throw Abort{"CNFIGSSP never offered " + p.name, "the panels name it differently on this release"};
            return;
        }
        service(snap, t_.condition(), false);
        for (const LicensedProgram& p : d_.programs) {
            if (!p.skipped.empty()) continue;
            for (const std::string& item : p.items) {
                const ScreenField* f = fieldAfter(snap, item);
                if (f == nullptr) continue;
                if (!t_.typeInto(f->row, f->col, "+"))
                    throw Abort{"W1 refused the mark for '" + item + "'", "the panel is not the one the definition expects"};
                if (verbose_) t_.progress(fmt::format("mark '{}' at {},{}", item, f->row, f->col));
                offered.insert(p.name);
            }
        }
        send("Enter");
    }
    throw Abort{"the CNFIGSSP programming support panels never ended at '" + s.text + "'",
                "the panel is not the one the definition expects"};
}

ScreenSnapshot InstallEngine::settledScreen()
{
    return settledScreen(d_.cspType == "microcode" ? kMicrocodeSettleMilliseconds : kSettleMilliseconds);
}

ScreenSnapshot InstallEngine::settledScreen(int milliseconds)
{
    ScreenSnapshot last = t_.screen();
    double since = t_.now();
    const double deadline = since + 30;
    for (;;) {
        pause(kPollMilliseconds);
        ScreenSnapshot next = t_.screen();
        if (next.all != last.all || next.visible != last.visible || next.cursorRow != last.cursorRow ||
            next.cursorCol != last.cursorCol) {
            last = std::move(next);
            since = t_.now();
        } else if (t_.now() - since >= milliseconds / 1000.0) {
            return last;
        }
        if (t_.now() > deadline) return last;
    }
}

ScreenSnapshot InstallEngine::invitedScreen()
{
    // A screen that is quiet is not yet one the guest reads: a compile shows
    // its "procedure is running" panel with the keyboard locked for minutes,
    // and a panel can arrive in several records.  Act once the screen has
    // settled AND the guest invites input, before and after the settling.
    const double deadline = t_.now() + kInviteSeconds;
    for (;;) {
        const bool before = t_.inputInvited();
        ScreenSnapshot snap = settledScreen();
        const MachineCondition c = t_.condition();
        // The microcode CSP's keyboard can stay open on a stopped machine.
        if (!c.src.empty()) checkMachine(c, false);
        if (before && t_.inputInvited() && !stale(snap.visibleText())) return snap;
        if (!c.running)
            throw Abort{"the machine stopped while W1 waited for input", "the previous step ended the system"};
        if (t_.now() > deadline)
            throw Abort{fmt::format("W1 never invited input in {} s", kInviteSeconds),
                        "the previous step may still be running, or SSP waits on another station"};
    }
}

void InstallEngine::send(const std::string& key)
{
    const std::string before = t_.screen().visibleText();
    if (verbose_) t_.progress("press " + key);
    t_.sendKey(key);
    // Give the guest time to answer the key, so the next step does not act
    // on the panel the key was meant for.
    const double deadline = t_.now() + 10;
    while (t_.now() < deadline) {
        pause(kPollMilliseconds);
        if (t_.screen().visibleText() != before) return;
        if (!t_.condition().running) return;
    }
}

void InstallEngine::answer(const std::string& label, const std::string& value)
{
    const ScreenSnapshot snap = invitedScreen();
    if (!contains(upper(snap.allText()), upper(label)))
        throw Abort{"W1 does not show the prompt '" + label + "'", "the panel is not the one the definition expects"};
    const ScreenField* f = fieldAfter(snap, label);
    if (f != nullptr && t_.typeInto(f->row, f->col, value)) {
        if (verbose_) t_.progress(fmt::format("type '{}' at {},{} after '{}'", value, f->row, f->col, label));
        return;
    }
    throw Abort{"W1 has no input field after the prompt '" + label + "'",
                "the panel is not the one the definition expects"};
}

void InstallEngine::insert(const std::string& key)
{
    const VolumeSource* v = d_.volume(key);
    const auto path = v == nullptr ? volumes_.end() : volumes_.find(v->key);
    if (v == nullptr || path == volumes_.end())
        throw Abort{"SSP asks for volume " + key + ", which the definition has no source for",
                    "the definition's volume list is incomplete, or the machine model selects other media"};
    t_.progress("inserting volume " + key + (verbose_ ? " (" + path->second + ")" : std::string()));
    t_.insertDiskette(path->second);
    inserted_ = v->key;
}

bool InstallEngine::service(const ScreenSnapshot& snap, const MachineCondition& c, bool mayStop, bool settledSnap)
{
    const std::string text = snap.visibleText();
    if (stage_ == Stage::Setup || stale(text)) {
        checkMachine(c, mayStop);
        return false;
    }
    for (const std::string& m : sysMessages(text)) {
        if (std::find(d_.expectedMessages.begin(), d_.expectedMessages.end(), m) != d_.expectedMessages.end()) continue;
        const KnownDamage* known = nullptr;
        for (const KnownDamage& k : d_.knownDamage)
            if (k.message == m && contains(text, k.text)) known = &k;
        if (known == nullptr) {
            if (!settledSnap) {
                const ScreenSnapshot after = settledScreen(kVerdictMilliseconds);
                return service(after, t_.condition(), mayStop, true);
            }
            throw Abort{"SSP reported " + m + ", which this installation does not expect", "see W1's text above", text};
        }
        const std::string note = fmt::format("{} ({}) went past: volume {} is damaged; {}", m, known->text,
                                             known->volume, known->consequence);
        if (std::find(workarounds_.begin(), workarounds_.end(), note) == workarounds_.end()) {
            workarounds_.push_back(note);
            t_.progress("known damage: " + note);
        }
    }
    checkMachine(c, mayStop);

    noteInstalled(text);
    // A licensed-program diskette: SSP names its label and volume and
    // pauses with SYS-3725; the answer is the diskette and option 0.  When
    // SSP first tries the diskette already in the drive it says instead that
    // the volume ID is wrong (SYS-1493, 0 retries) or that the file is not
    // on it (SYS-1494, 1 retries); a media change can also end the first
    // request after the insert with SYS-1494.  The answer is the same.
    const std::string pending = pendingMessage(text);
    const char* retry = pending == "SYS-3725" || pending == "SYS-1493" ? "0" : pending == "SYS-1494" ? "1" : nullptr;
    if (retry != nullptr) {
        const std::string key = requestedProgramVolume(text);
        // The answer is in and SSP shows the same request, unchanged: it is
        // not going on with the diskette it was given.
        if (!key.empty() && text == answeredScreen_ && t_.now() - answeredAt_ > kStalledSeconds)
            throw Abort{fmt::format("SSP did not go on after {} was answered for volume {} ({} s)", pending, key,
                                    kStalledSeconds),
                        "see W1's text above; the diskette may be the wrong one"};
        if (!key.empty() && text != answeredScreen_) {
            const ScreenSnapshot settled = settledScreen();
            const std::string now = settled.visibleText();
            if (pendingMessage(now) != pending || requestedProgramVolume(now) != key) return true;
            if (key == lastRequest_) {
                if (++requestAnswers_ > kMaxVolumeAnswers)
                    throw Abort{fmt::format("SSP still refuses volume {} after {} answers ({})", key,
                                            kMaxVolumeAnswers, pending),
                                "the definition maps that volume to a diskette SSP does not accept"};
            } else {
                lastRequest_ = key;
                requestAnswers_ = 1;
            }
            if (inserted_.empty() || !sameVolumeKey(key, inserted_)) insert(key);
            typeAtCursor(retry);
            answeredScreen_ = now;
            answeredAt_ = t_.now();
            endOfVolumeAnswered_.clear();
            send("Enter");
            return true;
        }
    }
    // The file continues on the next volume of the same set (SYS-1485).
    if (pending == "SYS-1485" && !inserted_.empty() && endOfVolumeAnswered_ != inserted_) {
        const ScreenSnapshot settled = settledScreen();
        const std::string now = settled.visibleText();
        if (pendingMessage(now) != pending) return true;
        const std::string next = nextVolumeKey(inserted_);
        if (next.empty())
            throw Abort{"SSP asks for the volume after " + inserted_ + ", which has no number",
                        "the definition's volume keys are wrong"};
        endOfVolumeAnswered_ = inserted_;
        insert(next);
        typeAtCursor("0");
        answeredScreen_ = now;
        send("Enter");
        return true;
    }

    const std::vector<std::string> asked = requestedVolumes(text);
    if (!asked.empty()) {
        std::string volume;
        for (const std::string& candidate : asked)
            if (volume.empty() && d_.volume(candidate) != nullptr) volume = candidate;
        if (volume.empty()) volume = asked.back();
        if (inserted_.empty() || !sameVolumeKey(volume, inserted_)) {
            const ScreenSnapshot settled = settledScreen();
            if (requestedVolumes(settled.visibleText()) != asked) return true;
            insert(volume);
            send("Enter");
            return true;
        }
    }
    for (const Responder& r : d_.responders) {
        if (contains(text, r.when) && text != answeredScreen_) {
            const ScreenSnapshot settled = settledScreen();
            const std::string now = settled.visibleText();
            if (!contains(now, r.when)) return true;
            if (r.onlyLatest && !lastLineHolds(settled, r.when)) continue;
            t_.progress("W1 shows " + r.when + (r.type.empty() ? "" : "; typing " + r.type) + "; pressing " + r.key);
            answeredScreen_ = now;
            if (!r.type.empty()) typeAtCursor(r.type);
            send(r.key);
            return true;
        }
    }
    return false;
}

void InstallEngine::waitFor(const Step& s)
{
    const double deadline = t_.now() + s.timeoutSeconds;
    std::string lastText;
    double quietSince = t_.now();
    for (;;) {
        const ScreenSnapshot snap = t_.screen();
        if (snap.visibleText() != lastText) {
            lastText = snap.visibleText();
            quietSince = t_.now();
        }
        const bool old = stale(lastText);
        if (s.kind == StepKind::WaitScreen && !old && contains(snap.visibleText(), s.text)) {
            const ScreenSnapshot settled = settledScreen();
            service(settled, t_.condition(), false);
            if (contains(settled.visibleText(), s.text)) {
                if (verbose_) t_.progress("W1 shows '" + s.text + "'");
                return;
            }
            continue;
        }
        const MachineCondition c = t_.condition();
        // A CSP that stopped itself (a halt, a power-off) is not SSP's stop.
        const bool mayStop = s.kind == StepKind::WaitStopped && c.cspStop == processors::microcode::CspStop::None;
        if (s.kind == StepKind::WaitStopped) {
            checkMachine(c, mayStop);
            if (!c.running) return;
            // Some releases end the generation by waiting for the operator
            // to press Load rather than stopping: the step names the panel
            // text (searched with non-display fields, since the panel keeps
            // its completion lines there), and W1 must stay unchanged for
            // kQuietSeconds.
            if (!s.text.empty() && !old && contains(snap.allText(), s.text) && t_.now() - quietSince >= kQuietSeconds) {
                if (verbose_) t_.progress("W1 shows '" + s.text + "' and SSP waits for the operator");
                return;
            }
        }
        const bool acted = service(snap, c, mayStop);
        if (!acted && t_.now() > deadline)
            throw Abort{fmt::format("timed out after {}s", s.timeoutSeconds),
                        s.kind == StepKind::WaitStopped
                            ? "SSP kept running; W1 may be waiting for an answer"
                            : "W1 never showed the text; it may be waiting for an answer"};
        if (!acted) pause(kPollMilliseconds);
    }
}

void InstallEngine::waitForSrc(const Step& s)
{
    const double deadline = t_.now() + s.timeoutSeconds;
    double since = -1;   // when the SRC came up; negative while it is not
    for (;;) {
        const MachineCondition c = t_.condition();
        if (c.src == s.text) {
            checkMachine(c, c.cspStop != processors::microcode::CspStop::PowerOff);
            if (since < 0) since = t_.now();
            if (t_.now() - since >= kVerdictMilliseconds / 1000.0) return;
        } else {
            since = -1;
            if (service(t_.screen(), c, false)) continue;
            if (t_.now() > deadline)
                throw Abort{fmt::format("timed out after {}s", s.timeoutSeconds),
                            "the SRC never came up; W1 may be waiting for an answer"};
        }
        pause(kPollMilliseconds);
    }
}

void InstallEngine::readMessages(const Step& s)
{
    const double deadline = t_.now() + s.timeoutSeconds;
    for (;;) {
        const ScreenSnapshot snap = settledScreen();
        service(snap, t_.condition(), false);
        if (!stale(snap.visibleText()) && contains(snap.visibleText(), s.text)) {
            if (verbose_) t_.progress("W1 shows '" + s.text + "'");
            return;
        }
        if (t_.now() > deadline)
            throw Abort{fmt::format("timed out after {}s", s.timeoutSeconds),
                        t_.messageWaiting() ? "W1 has a message waiting, but never showed the text"
                                            : "W1 never got the message; a job may still be running"};
        if (t_.messageWaiting() && t_.inputInvited()) send("Enter");
        else pause(kPollMilliseconds);
    }
}

}  // namespace sim36::install
