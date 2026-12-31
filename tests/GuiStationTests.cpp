// The GUI's per-user settings: station tabs and recent images; and the
// diskette types Media > New offers.
#include <algorithm>
#include <doctest/doctest.h>

#include <string>

#include "Gui/Model/NewMedium.h"
#include "Gui/Model/RecentMedia.h"
#include "Gui/Model/StationSettings.h"

using namespace sim36::gui;

TEST_CASE("recent media: the last used first, each once, ten at most")
{
    RecentMedia r;
    CHECK(r.add("C:\\media\\one.img"));
    CHECK(r.add("C:\\media\\two & three.imd"));
    CHECK_FALSE(r.add("C:\\media\\two & three.imd"));
    CHECK(r.add("c:/MEDIA/one.img"));
    REQUIRE(r.paths().size() == 2);
    CHECK(r.paths()[0] == "c:/MEDIA/one.img");
    CHECK(r.label(0) == "&1  one.img  (c:/MEDIA)");
    CHECK(r.label(1) == "&2  two && three.imd  (C:\\media)");
    CHECK(RecentMedia::fromText(r.text()).paths() == r.paths());
    CHECK_FALSE(r.add(""));
    CHECK_FALSE(r.add("a\nb"));

    for (int i = 0; i < 12; ++i) r.add("d" + std::to_string(i));
    CHECK(r.paths().size() == RecentMedia::kMost);
    CHECK(r.label(9).substr(0, 3) == "1&0");
    r.remove("D11");
    CHECK(r.paths().front() == "d10");
    // A long folder keeps its end, in whole characters.
    std::string folder;
    for (int i = 0; i < 40; ++i) folder += "\xC3\xA9";
    r.add(folder + "x/disk.img");
    const std::string label = r.label(0);
    CHECK(label.find("(...\xC3\xA9") != std::string::npos);
    r.clear();
    CHECK(r.text().empty());
    CHECK(RecentMedia::fromText("").paths().empty());
}

TEST_CASE("station keys: the defaults, and keys of the user's own")
{
    KeyMap map;
    const uint16_t enter = 0x0D, left = 0x25, f1 = 0x70, r = 'R';
    CHECK(map.find({enter}) == StationKey::Enter);
    CHECK(map.find({enter, true}) == StationKey::NewLine);
    CHECK(map.find({enter, false, true}) == StationKey::FieldExit);
    CHECK(map.find({enter, false, false, false, true}) == StationKey::Enter);
    CHECK(map.find({enter, true, false, false, true}) == StationKey::NewLine);
    CHECK(map.find({left, true}) == StationKey::Left);
    CHECK(map.find({f1, true}) == static_cast<StationKey>(static_cast<int>(StationKey::Function1) + 12));
    CHECK(map.find({f1, false, false, true}) == StationKey::Help);
    CHECK(map.find({r}) == StationKey::None);
    CHECK(map.chords(StationKey::ErrorReset).size() == 2);
    for (int k = 1; k <= kStationKeys; ++k) {
        CHECK_FALSE(map.chords(static_cast<StationKey>(k)).empty());
        for (const KeyChord& c : map.chords(static_cast<StationKey>(k))) CHECK(c.assignable());
    }

    CHECK_FALSE(KeyChord{'A'}.assignable());
    CHECK_FALSE(KeyChord{'A', true}.assignable());
    CHECK_FALSE((KeyChord{'E', false, true, true}).assignable());    // AltGr
    CHECK_FALSE((KeyChord{0x73, false, false, true}).assignable());  // Alt+F4
    CHECK((KeyChord{'A', false, true}).assignable());

    // The keypad's Enter apart from the other, and a key that moves.
    map.assign({enter, false, false, false, true}, StationKey::FieldExit);
    CHECK(map.find({enter}) == StationKey::Enter);
    CHECK(map.find({enter, false, false, false, true}) == StationKey::FieldExit);
    map.assign({KeyChord::kRightControl}, StationKey::Enter);
    CHECK(map.chords(StationKey::FieldExit).size() == 2);
    map.clear(StationKey::Print);
    CHECK(map.find({'P', false, true}) == StationKey::None);

    StationSettings s;
    CHECK(s.text().find("key") == std::string::npos);
    s.keys = map;
    CHECK(StationSettings::fromText(s.text()).keys == map);
    CHECK(StationSettings::fromText(s.text()) == s);
}

TEST_CASE("station settings: what is wrong leaves the default")
{
    StationSettings s;
    s.font = "Cascadia Mono";
    s.points = 14;
    s.blockCursor = s.blinkingCursor = s.separators = s.alarm = false;
    s.colours = StationSettings::scheme(StationSettings::Amber);
    CHECK(StationSettings::fromText(s.text()) == s);
    CHECK(StationSettings::fromText("") == StationSettings());
    CHECK(StationSettings::fromText("size=900\ncolours=1 2\nfont=\nkey=zz\nkey=41 enter\nnonsense\n") == StationSettings());
}

TEST_CASE("station settings: the default font is the first one installed, and a chosen one stays")
{
    const auto has = [](std::vector<std::string> fonts) {
        return [fonts](const std::string& f) { return std::find(fonts.begin(), fonts.end(), f) != fonts.end(); };
    };
    StationSettings s;
    CHECK(s.chosenFont(has({"Courier New", "Consolas", "IBM 3270"})) == "IBM 3270");
    CHECK(s.chosenFont(has({"IBM 3270", "IBM3270"})) == "IBM3270");
    CHECK(s.chosenFont(has({"Consolas", "Cascadia Code"})) == "Cascadia Code");
    CHECK(s.chosenFont(has({"Consolas"})) == "Consolas");
    CHECK(s.chosenFont(has({})) == "Courier New");
    // Saving other settings does not choose a font.
    s.points = 12;
    CHECK(StationSettings::fromText(s.text()).font.empty());
    s.font = "Lucida Console";
    CHECK(StationSettings::fromText(s.text()).chosenFont(has({"IBM3270"})) == "Lucida Console");
    s.font = "Consolas";
    CHECK(StationSettings::fromText(s.text()).chosenFont(has({"IBM3270"})) == "Consolas");
}

TEST_CASE("new medium: the diskette types offered, and the one for the machine")
{
    const auto offered = offeredDiskettes();
    REQUIRE(offered.size() == 5);
    CHECK(disketteUse(offered[defaultDiskette(offered, "5362")]) == DisketteUse::Save);
    CHECK(offered[defaultDiskette(offered, "5362")].eightInch);
    CHECK(offered[defaultDiskette(offered, "")].eightInch);
    CHECK(offered[defaultDiskette(offered, "advanced36")].eightInch);
    for (const char* model : {"5363", "5364"}) {
        const auto& f = offered[defaultDiskette(offered, model)];
        CHECK_FALSE(f.eightInch);
        CHECK(disketteUse(f) == DisketteUse::Save);
    }
    int exchange = 0, basic = 0;
    for (const auto& f : offered) {
        CHECK(f.dataSectorBytes != 512);
        exchange += disketteUse(f) == DisketteUse::Exchange;
        basic += disketteUse(f) == DisketteUse::BasicExchange;
    }
    CHECK(exchange == 2);
    CHECK(basic == 1);
}
