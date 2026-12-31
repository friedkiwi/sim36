#include "Gui/MonitorPage.h"

#include <algorithm>

#include "Monitor/CommandRegistry.h"

namespace sim36::gui {

namespace {

constexpr wchar_t kClass[] = L"Sim36Monitor";
// Characters the output keeps; the oldest lines go first.
constexpr int kKept = 2000000;
constexpr int kDropped = 400000;

}  // namespace

MonitorPage::MonitorPage(Shell& shell, HWND parent) : Page(shell)
{
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = proc;
    c.hInstance = instance();
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    window_ = CreateWindowExW(WS_EX_CONTROLPARENT, kClass, L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, parent, nullptr,
                              instance(), this);
    output_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"",
                              WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY |
                                  ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_NOHIDESEL,
                              0, 0, 0, 0, window_, reinterpret_cast<HMENU>(IDC_MONITOR_OUTPUT), instance(), nullptr);
    SendMessageW(output_, EM_SETLIMITTEXT, 0, 0);
    input_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0,
                             0, 0, window_, reinterpret_cast<HMENU>(IDC_MONITOR_INPUT), instance(), nullptr);
    dpiChanged(dpiOf(parent));
}

MonitorPage::~MonitorPage()
{
    DestroyWindow(window_);
    DeleteObject(font_);
}

LRESULT CALLBACK MonitorPage::proc(HWND window, UINT message, WPARAM wp, LPARAM lp)
{
    if (message == WM_NCCREATE)
        SetWindowLongPtrW(window, GWLP_USERDATA,
                          reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    auto* self = reinterpret_cast<MonitorPage*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self != nullptr && message == WM_SIZE) {
        self->layout();
        return 0;
    }
    // A read-only edit is grey by default; output reads better on white.
    if (message == WM_CTLCOLORSTATIC) {
        SetTextColor(reinterpret_cast<HDC>(wp), GetSysColor(COLOR_WINDOWTEXT));
        SetBkColor(reinterpret_cast<HDC>(wp), GetSysColor(COLOR_WINDOW));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }
    return DefWindowProcW(window, message, wp, lp);
}

void MonitorPage::layout()
{
    RECT r{};
    GetClientRect(window_, &r);
    const int gap = scaled(window_, 4);
    const int top = std::max(0, static_cast<int>(r.bottom) - rowHeight_);
    const bool newest = atNewest();
    MoveWindow(output_, 0, 0, r.right, std::max(0, top - gap), TRUE);
    if (newest) SendMessageW(output_, EM_SCROLLCARET, 0, 0);
    MoveWindow(input_, 0, top, r.right, rowHeight_, TRUE);
}

void MonitorPage::dpiChanged(int dpi)
{
    HFONT old = font_;
    font_ = fixedFont(dpi, 10);
    SendMessageW(output_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    SendMessageW(input_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    if (old != nullptr) DeleteObject(old);
    HDC dc = GetDC(input_);
    HGDIOBJ before = SelectObject(dc, font_);
    TEXTMETRICW m{};
    GetTextMetricsW(dc, &m);
    SelectObject(dc, before);
    ReleaseDC(input_, dc);
    lineHeight_ = std::max(1, static_cast<int>(m.tmHeight));
    rowHeight_ = m.tmHeight + MulDiv(8, dpi, 96);
    layout();
}

// The end of the output is in view: new lines are followed.
bool MonitorPage::atNewest() const
{
    RECT r{};
    SendMessageW(output_, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&r));
    const int shown = std::max(1, static_cast<int>(r.bottom - r.top) / lineHeight_);
    const auto first = static_cast<int>(SendMessageW(output_, EM_GETFIRSTVISIBLELINE, 0, 0));
    // The last line is the empty one after the newest.
    return first + shown + 1 >= static_cast<int>(SendMessageW(output_, EM_GETLINECOUNT, 0, 0));
}

void MonitorPage::output(const std::string& utf8)
{
    std::string lines;
    lines.reserve(utf8.size() + utf8.size() / 40);
    for (char c : utf8) {
        if (c == '\r') continue;
        if (c == '\n') lines += '\r';
        lines += c;
    }
    const bool newest = atNewest();
    auto first = static_cast<int>(SendMessageW(output_, EM_GETFIRSTVISIBLELINE, 0, 0));
    int length = GetWindowTextLengthW(output_);
    SendMessageW(output_, WM_SETREDRAW, FALSE, 0);
    if (length > kKept) {
        const auto line = SendMessageW(output_, EM_LINEFROMCHAR, kDropped, 0);
        const auto end = SendMessageW(output_, EM_LINEINDEX, static_cast<WPARAM>(line), 0);
        SendMessageW(output_, EM_SETSEL, 0, end);
        SendMessageW(output_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
        length = GetWindowTextLengthW(output_);
        first = std::max(0, first - static_cast<int>(line));
    }
    SendMessageW(output_, EM_SETSEL, static_cast<WPARAM>(length), length);
    SendMessageW(output_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(widen(lines).c_str()));
    SendMessageW(output_, WM_SETREDRAW, TRUE, 0);
    // The control does not scroll while it does not draw.
    if (newest)
        SendMessageW(output_, EM_SCROLLCARET, 0, 0);
    else
        SendMessageW(output_, EM_LINESCROLL, 0, first - SendMessageW(output_, EM_GETFIRSTVISIBLELINE, 0, 0));
    InvalidateRect(output_, nullptr, TRUE);
}

bool MonitorPage::translate(MSG& message)
{
    if (message.message == WM_CHAR && message.hwnd == output_ && message.wParam >= L' ') {
        // Typing over the output goes to the command line.
        SetFocus(input_);
        message.hwnd = input_;
        return false;
    }
    if (message.message != WM_KEYDOWN || message.hwnd != input_) return false;
    switch (message.wParam) {
    case VK_RETURN: enter(); return true;
    case VK_UP: recall(-1); return true;
    case VK_DOWN: recall(1); return true;
    case VK_TAB: complete(); return true;
    case VK_PRIOR: SendMessageW(output_, EM_SCROLL, SB_PAGEUP, 0); return true;
    case VK_NEXT: SendMessageW(output_, EM_SCROLL, SB_PAGEDOWN, 0); return true;
    default: return false;
    }
}

void MonitorPage::enter()
{
    const std::wstring line = windowText(input_);
    SetWindowTextW(input_, L"");
    const std::string command = narrow(line);
    if (command.find_first_not_of(" \t") == std::string::npos) return;
    output(std::string(monitor::SimulatorSession::kPrompt) +
           monitor::CommandRegistry::redactCommandLine(command) + "\n");
    SendMessageW(output_, EM_SCROLLCARET, 0, 0);
    if (!monitor::CommandRegistry::carriesSecret(command) && (history_.empty() || history_.back() != line))
        history_.push_back(line);
    recalled_ = history_.size();
    shell_.typed(command);
}

void MonitorPage::recall(int step)
{
    if (step < 0 && recalled_ > 0) --recalled_;
    else if (step > 0 && recalled_ < history_.size()) ++recalled_;
    const std::wstring line = recalled_ < history_.size() ? history_[recalled_] : std::wstring();
    SetWindowTextW(input_, line.c_str());
    SendMessageW(input_, EM_SETSEL, line.size(), static_cast<LPARAM>(line.size()));
}

void MonitorPage::complete()
{
    const std::string line = narrow(windowText(input_));
    const std::size_t at = line.find_last_of(" \t");
    const std::string head = at == std::string::npos ? std::string() : line.substr(0, at + 1);
    const std::string partial = monitor::toLower(line.substr(head.size()));
    std::vector<std::string> before;
    std::string word;
    for (char c : head) {
        if (c != ' ' && c != '\t') {
            word += c;
        } else if (!word.empty()) {
            before.push_back(word);
            word.clear();
        }
    }
    std::vector<std::string> found;
    for (const std::string& w : monitor::CommandRegistry::complete(before).words)
        if (monitor::toLower(w).rfind(partial, 0) == 0) found.push_back(w);
    if (found.empty()) return;
    std::string common = found.front();
    for (const std::string& w : found) {
        std::size_t n = 0;
        while (n < common.size() && n < w.size() && common[n] == w[n]) ++n;
        common.resize(n);
    }
    if (found.size() == 1) common += ' ';
    if (common.size() > partial.size()) {
        const std::wstring next = widen(head + common);
        SetWindowTextW(input_, next.c_str());
        SendMessageW(input_, EM_SETSEL, next.size(), static_cast<LPARAM>(next.size()));
        return;
    }
    std::string list;
    for (const std::string& w : found) list += "  " + w;
    output(list + "\n");
}

}  // namespace sim36::gui
