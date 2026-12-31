// A report list whose rows are replaced as a whole.  The selection and the
// scroll position stay with their rows, and only what changed is drawn.
#pragma once

#include <string>
#include <vector>

#include "Gui/Win32.h"

namespace sim36::gui {

class RowList {
public:
    struct Column {
        UINT title;       // a string resource
        int width;        // in 96-DPI units
        bool number = false;
    };
    struct Row {
        std::string key;  // unique in the list
        std::vector<std::wstring> cells;
        bool bold = false;
    };

    // `empty`: a string resource shown while there are no rows, or 0.
    RowList(HWND parent, int id, std::vector<Column> columns, bool multiple, bool sortable, UINT empty = 0);
    ~RowList();
    RowList(const RowList&) = delete;
    RowList& operator=(const RowList&) = delete;

    HWND window() const { return window_; }
    // `font` stays the caller's.
    void dpiChanged(int dpi, HFONT font);

    void setRows(std::vector<Row> rows);
    const std::vector<Row>& rows() const { return rows_; }
    std::vector<std::string> selected() const;
    void selectAll();
    // The arrow on a column's heading.
    void showSort(int column, bool ascending);
    // Where to put a context menu, on the screen, for WM_CONTEXTMENU's lParam.
    POINT menuPoint(LPARAM lp) const;

    // For the parent's WM_NOTIFY: true when the list answers it, with
    // `result` to return.
    bool notify(const NMHDR* header, LRESULT& result);
    // The selection is being moved with its rows; the user did nothing.
    bool updating() const { return updating_; }

private:
    HWND window_;
    std::vector<Column> columns_;
    std::vector<Row> rows_;
    HFONT bold_ = nullptr;
    int dpi_ = 0;
    UINT empty_;
    bool updating_ = false;
};

}  // namespace sim36::gui
