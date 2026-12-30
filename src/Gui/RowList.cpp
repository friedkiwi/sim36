#include "Gui/RowList.h"

#include <algorithm>
#include <utility>

#include "Gui/Model/RowSync.h"

namespace sim36::gui {

RowList::RowList(HWND parent, int id, std::vector<Column> columns, bool multiple, bool sortable, UINT empty)
    : columns_(std::move(columns)), dpi_(dpiOf(parent)), empty_(empty)
{
    window_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS |
                                  (multiple ? 0U : LVS_SINGLESEL) | (sortable ? 0U : LVS_NOSORTHEADER),
                              0, 0, 0, 0, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance(), nullptr);
    ListView_SetExtendedListViewStyle(window_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP);
    for (std::size_t i = 0; i < columns_.size(); ++i) {
        std::wstring title = text(columns_[i].title);
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        c.fmt = columns_[i].number ? LVCFMT_RIGHT : LVCFMT_LEFT;
        c.cx = scaled(parent, columns_[i].width);
        c.pszText = title.data();
        ListView_InsertColumn(window_, static_cast<int>(i), &c);
    }
}

RowList::~RowList()
{
    if (bold_ != nullptr) DeleteObject(bold_);
}

void RowList::dpiChanged(int dpi, HFONT font)
{
    SendMessageW(window_, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    LOGFONTW f{};
    GetObjectW(font, sizeof f, &f);
    f.lfWeight = FW_BOLD;
    if (bold_ != nullptr) DeleteObject(bold_);
    bold_ = CreateFontIndirectW(&f);
    if (dpi == dpi_) return;
    // The user may have changed a width: it is scaled, not set again.
    for (int i = 0; i < static_cast<int>(columns_.size()); ++i)
        ListView_SetColumnWidth(window_, i, MulDiv(ListView_GetColumnWidth(window_, i), dpi, dpi_));
    dpi_ = dpi;
}

void RowList::setRows(std::vector<Row> rows)
{
    std::vector<std::string> before, after;
    for (const Row& r : rows_) before.push_back(r.key);
    for (const Row& r : rows) after.push_back(r.key);
    if (before == after) {
        rows_.swap(rows);
        for (std::size_t i = 0; i < rows_.size(); ++i)
            if (rows_[i].cells != rows[i].cells || rows_[i].bold != rows[i].bold)
                ListView_RedrawItems(window_, static_cast<int>(i), static_cast<int>(i));
        return;
    }

    RowPosition at;
    for (int i = -1; (i = ListView_GetNextItem(window_, i, LVNI_SELECTED)) >= 0;) at.selected.push_back(i);
    at.focused = ListView_GetNextItem(window_, -1, LVNI_FOCUSED);
    at.top = ListView_GetTopIndex(window_);
    const RowPosition next = followRows(before, after, at);

    updating_ = true;
    SendMessageW(window_, WM_SETREDRAW, FALSE, 0);
    ListView_SetItemState(window_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    rows_ = std::move(rows);
    ListView_SetItemCountEx(window_, static_cast<int>(rows_.size()), LVSICF_NOSCROLL);
    for (int row : next.selected) ListView_SetItemState(window_, row, LVIS_SELECTED, LVIS_SELECTED);
    if (next.focused >= 0) ListView_SetItemState(window_, next.focused, LVIS_FOCUSED, LVIS_FOCUSED);
    RECT r{};
    if (!rows_.empty() && ListView_GetItemRect(window_, 0, &r, LVIR_BOUNDS))
        ListView_Scroll(window_, 0, (next.top - ListView_GetTopIndex(window_)) * static_cast<int>(r.bottom - r.top));
    SendMessageW(window_, WM_SETREDRAW, TRUE, 0);
    // Double buffered: no erasing is seen.
    InvalidateRect(window_, nullptr, TRUE);
    updating_ = false;
}

std::vector<std::string> RowList::selected() const
{
    std::vector<std::string> keys;
    for (int i = -1; (i = ListView_GetNextItem(window_, i, LVNI_SELECTED)) >= 0;)
        if (i < static_cast<int>(rows_.size())) keys.push_back(rows_[static_cast<std::size_t>(i)].key);
    return keys;
}

void RowList::selectAll() { ListView_SetItemState(window_, -1, LVIS_SELECTED, LVIS_SELECTED); }

void RowList::showSort(int column, bool ascending)
{
    HWND header = ListView_GetHeader(window_);
    for (int i = 0; i < static_cast<int>(columns_.size()); ++i) {
        HDITEMW item{};
        item.mask = HDI_FORMAT;
        Header_GetItem(header, i, &item);
        item.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == column) item.fmt |= ascending ? HDF_SORTUP : HDF_SORTDOWN;
        Header_SetItem(header, i, &item);
    }
}

POINT RowList::menuPoint(LPARAM lp) const
{
    // -1: from the keyboard.
    if (lp != -1) return {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    POINT p{0, 0};
    RECT r{};
    const int row = ListView_GetNextItem(window_, -1, LVNI_FOCUSED);
    if (row >= 0 && ListView_GetItemRect(window_, row, &r, LVIR_LABEL)) p = {r.left, r.bottom};
    ClientToScreen(window_, &p);
    return p;
}

bool RowList::notify(const NMHDR* header, LRESULT& result)
{
    if (header->hwndFrom != window_) return false;
    result = 0;
    switch (header->code) {
    case LVN_GETDISPINFOW: {
        LVITEMW& item = reinterpret_cast<NMLVDISPINFOW*>(const_cast<NMHDR*>(header))->item;
        if ((item.mask & LVIF_TEXT) == 0 || item.cchTextMax <= 0) return true;
        const auto row = static_cast<std::size_t>(item.iItem);
        const auto cell = static_cast<std::size_t>(item.iSubItem);
        const bool known = row < rows_.size() && cell < rows_[row].cells.size();
        lstrcpynW(item.pszText, known ? rows_[row].cells[cell].c_str() : L"", item.cchTextMax);
        return true;
    }
    case NM_CUSTOMDRAW: {
        const auto* draw = reinterpret_cast<const NMLVCUSTOMDRAW*>(header);
        if (draw->nmcd.dwDrawStage == CDDS_PREPAINT) {
            result = CDRF_NOTIFYITEMDRAW;
        } else if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && draw->nmcd.dwItemSpec < rows_.size() &&
                   rows_[draw->nmcd.dwItemSpec].bold) {
            SelectObject(draw->nmcd.hdc, bold_);
            result = CDRF_NEWFONT;
        }
        return true;
    }
    case LVN_GETEMPTYMARKUP: {
        if (empty_ == 0) return false;
        auto* markup = reinterpret_cast<NMLVEMPTYMARKUP*>(const_cast<NMHDR*>(header));
        markup->dwFlags = EMF_CENTERED;
        lstrcpynW(markup->szMarkup, text(empty_).c_str(), L_MAX_URL_LENGTH);
        result = TRUE;
        return true;
    }
    default: return false;
    }
}

}  // namespace sim36::gui
