// Shows one page of a print job at a time, on its form.
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "Gui/Win32.h"
#include "Host/PrinterPages.h"

namespace sim36::gui {

class PrintPreview {
public:
    using Document = std::shared_ptr<const host::PrinterDocument>;

    // `changed` is called when the page or the document has changed.
    PrintPreview(HWND parent, int id, std::function<void()> changed);
    ~PrintPreview();
    PrintPreview(const PrintPreview&) = delete;
    PrintPreview& operator=(const PrintPreview&) = delete;

    HWND window() const { return window_; }
    // With no document, `note` is shown.  `keepPage`: the same job again.
    void show(Document document, const std::wstring& note, bool keepPage);
    const Document& document() const { return document_; }
    int page() const { return page_; }
    int pages() const { return document_ ? static_cast<int>(document_->pages.size()) : 0; }
    void turnTo(int page);
    bool fitWidth() const { return fit_; }
    void setFitWidth(bool fit);
    void setFont(HFONT font);
    void dpiChanged();

private:
    static LRESULT CALLBACK proc(HWND window, UINT message, WPARAM wp, LPARAM lp);
    LRESULT handle(UINT message, WPARAM wp, LPARAM lp);
    void paint();
    void render(HDC like);
    void dropImage();
    void layout();
    void scrollTo(int bar, int position);
    void scrollMessage(int bar, int code);
    // By a screenful, then to the next page.
    void pageKey(int step);
    bool key(WPARAM code);

    HWND window_ = nullptr;
    HFONT font_ = nullptr;   // the page's owner deletes it
    std::function<void()> changed_;
    Document document_;
    std::wstring note_;
    int page_ = 0;
    bool fit_ = true;
    HBITMAP image_ = nullptr;
    int width_ = 0, height_ = 0;     // of the page, in pixels
    int left_ = 0, top_ = 0;         // scrolled away
    int wheel_ = 0;
};

}  // namespace sim36::gui
