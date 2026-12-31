// Media > New Diskette and New Tape: the file and what it is.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "Gui/Win32.h"
#include "Storage/BlankMedia.h"

namespace sim36::gui {

class NewMediumDialog {
public:
    // `model`: the machine, whose drive decides the diskette type offered first.
    NewMediumDialog(bool tape, std::string model) : tape_(tape), model_(std::move(model)) {}
    // The command that creates it and puts it in the drive; empty when
    // cancelled.
    std::string run(HWND owner);

private:
    static INT_PTR CALLBACK proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp);
    void start();
    void showUse();
    void browse();
    void update();
    void accept();
    std::wstring value(int id) const;

    bool tape_;
    std::string model_;
    HWND dialog_ = nullptr;
    std::vector<storage::BlankMedia::DisketteFormat> formats_;   // the list's entries
    std::string command_;
};

}  // namespace sim36::gui
