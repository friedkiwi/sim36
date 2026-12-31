#include "Gui/Model/FrontPanel.h"

#include <algorithm>

#include <fmt/format.h>

namespace sim36::gui {

void FrontPanel::sessionStarted()
{
    follow({}, {});
    service_ = true;
}

void FrontPanel::follow(const monitor::SessionStatus& status, const std::optional<monitor::PanelState>& core)
{
    const bool gone = status_.constructed && !status.constructed;
    const bool wentOff = !status_.poweredOff && status.poweredOff;
    const bool started = !status_.running && status.running;
    if (!status.open || wentOff || status_.microcodeCsp != status.microcodeCsp) on_ = false;
    else if (gone) on_ = keepPower_;
    // The core's panel has the switch, and keeps it when the power goes.  A
    // turn not yet done there is not undone by an older state.
    if (status.microcodeCsp && status.constructed && core && (!core_ || core_->key != core->key))
        service_ = core->key != "normal";
    status_ = status;
    core_ = core;

    const bool before = powered_;
    powered_ = on_ || (status.constructed && !status.poweredOff);
    if (powered_ && !before) comeOn();
    if (!powered_) {
        function_ = 0;
        digits_ = 0;
        keyed_ = lampTest_ = false;
    }
    if (started) keyed_ = lampTest_ = false;
}

void FrontPanel::comeOn()
{
    function_ = service_ ? 1 : 0;
    digits_ = 0;
    keyed_ = service_;
    lampTest_ = false;
}

FrontPanel::Action FrontPanel::power()
{
    if (!status_.open) return Action::None;
    if (powered_) {
        if (status_.constructed && !status_.poweredOff) return Action::PowerOff;
        on_ = powered_ = false;
        follow(status_, core_);
        return Action::None;
    }
    if (!service_) return Action::Ipl;
    if (status_.microcodeCsp) return Action::PowerOn;
    on_ = powered_ = true;
    comeOn();
    return Action::None;
}

FrontPanel::Action FrontPanel::turnKey()
{
    service_ = !service_;
    if (status_.microcodeCsp && status_.constructed) return Action::Core;
    if (!powered_) return Action::None;
    // Normal clears the panel; Service brings function 1 and 0000.
    const bool running = status_.running;
    comeOn();
    if (running) keyed_ = false;
    return Action::None;
}

FrontPanel::Action FrontPanel::select()
{
    if (!powered_) return Action::None;
    lampTest_ = false;
    if (core()) return Action::Core;
    // The functions this panel has, in their order.
    constexpr std::array<int, 6> kFunctions = {1, 2, 5, 6, 8, 9};
    const auto next = std::upper_bound(kFunctions.begin(), kFunctions.end(), function_);
    function_ = !service_ || next == kFunctions.end() ? kFunctions.front() : *next;
    keyed_ = service_;
    return Action::None;
}

FrontPanel::Action FrontPanel::input(int key)
{
    if (!powered_ || key < 1 || key > 4) return Action::None;
    if (core()) return Action::Core;
    if (!service_ || !digitsApply()) return Action::None;
    const int shift = 4 * (4 - key);
    const unsigned digit = ((digits_ >> shift) + 1) & 0xF;
    digits_ = (digits_ & ~(0xFu << shift)) | digit << shift;
    keyed_ = true;
    return Action::None;
}

FrontPanel::Action FrontPanel::start()
{
    if (!powered_) return Action::None;
    lampTest_ = false;
    const int f = function();
    if (f >= 1 && f <= 3 && core()) return Action::Load;
    // The real program does every function itself; the model of it leaves
    // these to the machine around it.
    if (core() && (core_ && (core_->card || (f != 5 && f != 6 && f != 8)))) return Action::Core;
    switch (f) {
    case 0: return Action::None;
    case 1:
    case 2: return Action::Load;
    case 5: return status_.microcodeCsp ? Action::PowerOn : Action::Reset;
    case 6: return power();
    case 8: lampTest_ = true; return Action::None;
    case 9: return status_.constructed && !status_.poweredOff ? Action::Start : Action::None;
    default: return Action::None;
    }
}

bool FrontPanel::service() const { return core() && core_ ? core_->key != "normal" : service_; }

int FrontPanel::function() const { return core() ? (core_ ? core_->function : 0) : function_; }

bool FrontPanel::digitsApply() const
{
    return function_ == 1 || function_ == 2;
}

std::string FrontPanel::display() const
{
    if (!powered_) return {};
    if (lampTest_) return "8888";
    if (core()) {
        const std::string shown = core_ ? core_->display : std::string();
        // The panel's program lights Output Display with the code of a stop.
        const bool own = core_ && (core_->asked || (!status_.running && core_->card && core_->lights[3]));
        if (own && shown.find_first_not_of(' ') != std::string::npos) return shown;
        const std::string code = reference();
        return code.empty() ? shown : code;
    }
    if (keyed_ && digitsApply()) return fmt::format("{:04X}", digits_);
    return reference();
}

std::string FrontPanel::reference() const
{
    if (status_.running && status_.iplComplete) return "----";
    return status_.src >= 0 ? fmt::format("{:04X}", status_.src & 0xFFFF) : std::string();
}

std::string FrontPanel::option() const
{
    // The fourth light: the display shows the machine's output instead.
    if (!core() || !core_ || !core_->card || core_->key == "normal" || core_->lights[3]) return {};
    if (core_->function < 1 || core_->function > 3) return {};
    const std::string& s = core_->display;
    return s.size() == 4 && s.find_first_not_of("0123456789ABCDEF") == std::string::npos ? s : std::string();
}

std::array<bool, 4> FrontPanel::lights() const
{
    if (!powered_) return {};
    if (lampTest_) return {true, true, true, true};
    if (core()) return core_ ? core_->lights : std::array<bool, 4>{};
    return {false, status_.programCheck, status_.processorCheck, false};
}

void FrontPanel::noteDiskette(uint32_t requests, uint64_t now)
{
    // A new machine counts from 0 again.
    if (requests != disketteRequests_ && requests != 0) {
        disketteUsed_ = true;
        disketteUntil_ = now + kDisketteHold;
    } else if (requests == 0 || now >= disketteUntil_) {
        disketteUsed_ = false;
    }
    disketteRequests_ = requests;
}

}  // namespace sim36::gui
