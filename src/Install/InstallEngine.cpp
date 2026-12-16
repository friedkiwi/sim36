#include "Install/InstallEngine.h"

#include <algorithm>
#include <cctype>
#include <regex>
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
    }
    return "?";
}

InstallFailure InstallEngine::run()
{
    InstallFailure failure;
    checkBaseline_ = t_.condition().checks;
    inserted_ = d_.iplVolume;
    std::vector<std::pair<const Step*, std::string>> all;
    const std::size_t total = d_.steps.size() + d_.successCheck.size();
    std::size_t index = 0;
    for (const Step& s : d_.steps) all.push_back({&s, fmt::format("step {} of {}", ++index, total)});
    for (const Step& s : d_.successCheck) all.push_back({&s, fmt::format("step {} of {} (success check)", ++index, total)});
    for (const auto& entry : all) {
        currentStep_ = entry.second + ": " + describe(*entry.first);
        try {
            if (!entry.first->what.empty()) t_.progress(entry.first->what);
            runStep(*entry.first);
        } catch (const Abort& a) {
            failure.failed = true;
            failure.step = currentStep_;
            failure.reason = a.reason;
            failure.hint = a.hint;
            try {
                failure.screen = t_.screen().visibleText();
            } catch (const std::exception& e) {
                failure.screen = std::string("(W1 could not be read: ") + e.what() + ")";
            }
            return failure;
        }
    }
    return failure;
}

void InstallEngine::runStep(const Step& s)
{
    switch (s.kind) {
    case StepKind::WaitScreen:
    case StepKind::WaitStopped:
        waitFor(s);
        return;
    case StepKind::Send:
        settledScreen();
        send(s.text);
        return;
    case StepKind::Answer:
        answer(s.text, expand(s.value));
        return;
    case StepKind::TypeAtCursor: {
        const ScreenSnapshot snap = settledScreen();
        const ScreenField* target = nullptr;
        for (const ScreenField& f : snap.inputFields)
            if (f.row == snap.cursorRow && snap.cursorCol >= f.col && snap.cursorCol < f.col + f.length) target = &f;
        for (const ScreenField& f : snap.inputFields) {
            if (target != nullptr) break;
            if (f.row > snap.cursorRow || (f.row == snap.cursorRow && f.col >= snap.cursorCol)) target = &f;
        }
        if (target == nullptr || !t_.typeInto(target->row, target->col, expand(s.text)))
            throw Abort{"W1 has no input field at or after the cursor",
                        "the panel is not the one the definition expects"};
        if (verbose_) t_.progress(fmt::format("type '{}' at {},{}", expand(s.text), target->row, target->col));
        return;
    }
    case StepKind::InsertVolume:
        insert(s.text);
        return;
    case StepKind::EjectDiskette:
        t_.ejectDiskette();
        inserted_.clear();
        return;
    case StepKind::IplFromDisk:
        t_.iplFromDisk();
        checkBaseline_ = t_.condition().checks;
        inserted_.clear();
        answeredScreen_.clear();
        return;
    }
}

ScreenSnapshot InstallEngine::settledScreen()
{
    ScreenSnapshot last = t_.screen();
    double since = t_.now();
    const double deadline = since + 30;
    for (;;) {
        t_.pause(kPollMilliseconds);
        ScreenSnapshot next = t_.screen();
        if (next.all != last.all || next.visible != last.visible || next.cursorRow != last.cursorRow ||
            next.cursorCol != last.cursorCol) {
            last = std::move(next);
            since = t_.now();
        } else if (t_.now() - since >= kSettleMilliseconds / 1000.0) {
            return last;
        }
        if (t_.now() > deadline) return last;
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
        t_.pause(kPollMilliseconds);
        if (t_.screen().visibleText() != before) return;
        if (!t_.condition().running) return;
    }
}

void InstallEngine::answer(const std::string& label, const std::string& value)
{
    const ScreenSnapshot snap = settledScreen();
    const std::string wanted = upper(label);
    int labelRow = 0, labelEnd = 0;
    for (std::size_t r = 0; r < snap.all.size() && labelRow == 0; ++r) {
        const std::string row = upper(snap.all[r]);
        for (std::size_t at = row.find(wanted); at != std::string::npos; at = row.find(wanted, at + 1)) {
            const bool startOk = at == 0 || !wordChar(row[at - 1]);
            const std::size_t end = at + wanted.size();
            const bool endOk = end >= row.size() || !wordChar(row[end]);
            if (startOk && endOk) {
                labelRow = static_cast<int>(r) + 1;
                labelEnd = static_cast<int>(end) + 1;   // 1-based column after the label
                break;
            }
        }
    }
    if (labelRow == 0)
        throw Abort{"W1 does not show the prompt '" + label + "'", "the panel is not the one the definition expects"};
    for (const ScreenField& f : snap.inputFields) {
        if (f.row > labelRow || (f.row == labelRow && f.col >= labelEnd)) {
            if (!t_.typeInto(f.row, f.col, value)) break;
            if (verbose_) t_.progress(fmt::format("type '{}' at {},{} after '{}'", value, f.row, f.col, label));
            return;
        }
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

bool InstallEngine::service(const ScreenSnapshot& snap, bool expectRunning)
{
    const std::string text = snap.visibleText();
    for (const std::string& m : sysMessages(text))
        if (std::find(d_.expectedMessages.begin(), d_.expectedMessages.end(), m) == d_.expectedMessages.end())
            throw Abort{"SSP reported " + m + ", which this installation does not expect",
                        "W1's text above has the full message; it names the failing function"};
    const MachineCondition c = t_.condition();
    if (c.checks > checkBaseline_)
        throw Abort{"machine check: " + c.lastCheck,
                    "the emulator stopped on something SSP needs that it does not provide yet; "
                    "`panic` captures the diagnostics"};
    if (expectRunning && !c.running)
        throw Abort{"the machine stopped" + (c.stopReason.empty() ? std::string() : ": " + c.stopReason),
                    "SSP or the emulator stopped the machine before the step completed"};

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
            t_.progress("W1 shows " + r.when + "; pressing " + r.key);
            answeredScreen_ = now;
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
        if (s.kind == StepKind::WaitScreen && contains(snap.visibleText(), s.text)) {
            const ScreenSnapshot settled = settledScreen();
            service(settled, true);
            if (contains(settled.visibleText(), s.text)) {
                if (verbose_) t_.progress("W1 shows '" + s.text + "'");
                return;
            }
            continue;
        }
        if (s.kind == StepKind::WaitStopped) {
            const MachineCondition c = t_.condition();
            if (c.checks > checkBaseline_)
                throw Abort{"machine check: " + c.lastCheck,
                            "the emulator stopped on something SSP needs that it does not provide yet; "
                            "`panic` captures the diagnostics"};
            if (!c.running) return;
            // Some releases end the generation by waiting for the operator
            // to press Load rather than stopping: the step names the panel
            // text (searched with non-display fields, since the panel keeps
            // its completion lines there), and W1 must stay unchanged for
            // kQuietSeconds.
            if (!s.text.empty() && contains(snap.allText(), s.text) && t_.now() - quietSince >= kQuietSeconds) {
                if (verbose_) t_.progress("W1 shows '" + s.text + "' and SSP waits for the operator");
                return;
            }
        }
        const bool acted = service(snap, s.kind == StepKind::WaitScreen);
        if (!acted && t_.now() > deadline)
            throw Abort{fmt::format("timed out after {}s", s.timeoutSeconds),
                        s.kind == StepKind::WaitStopped
                            ? "SSP kept running; W1 may be waiting for an answer the definition does not give"
                            : "W1 never showed the text; it may be waiting for an answer the definition does not give"};
        if (!acted) t_.pause(kPollMilliseconds);
    }
}

}  // namespace sim36::install
