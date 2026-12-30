#include "Host/PrinterPdf.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <sstream>
#include <vector>

#include <hpdf.h>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

namespace sim36::host {
namespace {

struct PdfError {
    HPDF_STATUS code = HPDF_OK;
    HPDF_STATUS detail = HPDF_OK;
};

void errorHandler(HPDF_STATUS code, HPDF_STATUS detail, void* data)
{
    auto* error = static_cast<PdfError*>(data);
    if (error->code == HPDF_OK) {
        error->code = code;
        error->detail = detail;
    }
}

HPDF_REAL pdfColorChannel(int value)
{
    return static_cast<HPDF_REAL>(value) / static_cast<HPDF_REAL>(255);
}

void rgbFill(HPDF_Page page, PrinterColor color)
{
    HPDF_Page_SetRGBFill(page, pdfColorChannel(color.r), pdfColorChannel(color.g),
                         pdfColorChannel(color.b));
}

void rgbStroke(HPDF_Page page, PrinterColor color)
{
    HPDF_Page_SetRGBStroke(page, pdfColorChannel(color.r), pdfColorChannel(color.g),
                           pdfColorChannel(color.b));
}

std::filesystem::path executableDirectory()
{
#ifdef _WIN32
    std::vector<wchar_t> buffer(32768);
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length > 0 && static_cast<std::size_t>(length) < buffer.size())
        return std::filesystem::path(std::wstring(buffer.data(), length)).parent_path();
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buffer(size);
    if (_NSGetExecutablePath(buffer.data(), &size) == 0)
        return std::filesystem::weakly_canonical(buffer.data()).parent_path();
#else
    std::array<char, 4096> buffer{};
    const ssize_t length = readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (length > 0)
        return std::filesystem::path(std::string(buffer.data(), static_cast<std::size_t>(length))).parent_path();
#endif
    return {};
}

// HPDF's origin is the bottom left corner, hence the inverted y.
void drawShape(HPDF_Page page, HPDF_Font formFont, float height, const PrinterFormShape& shape)
{
    using Kind = PrinterFormShape::Kind;
    switch (shape.kind) {
    case Kind::Band:
        rgbFill(page, shape.fill);
        HPDF_Page_Rectangle(page, shape.x, height - shape.y - shape.height, shape.width, shape.height);
        HPDF_Page_Fill(page);
        break;
    case Kind::Rule:
        rgbStroke(page, shape.stroke);
        HPDF_Page_SetLineWidth(page, shape.lineWidth);
        HPDF_Page_MoveTo(page, shape.x, height - shape.y);
        HPDF_Page_LineTo(page, shape.x + shape.width, height - shape.y - shape.height);
        HPDF_Page_Stroke(page);
        break;
    case Kind::Label: {
        rgbFill(page, shape.fill);
        HPDF_Page_BeginText(page);
        HPDF_Page_SetFontAndSize(page, formFont, shape.fontSize);
        const HPDF_REAL width = HPDF_Page_TextWidth(page, shape.text.c_str());
        HPDF_Page_TextOut(page, shape.x - width / 2, height - shape.y, shape.text.c_str());
        HPDF_Page_EndText(page);
        break;
    }
    case Kind::Hole:
        rgbStroke(page, shape.stroke);
        rgbFill(page, shape.fill);
        HPDF_Page_SetLineWidth(page, shape.lineWidth);
        HPDF_Page_Circle(page, shape.x, height - shape.y, shape.radius);
        HPDF_Page_FillStroke(page);
        break;
    }
}

void drawForm(HPDF_Page page, HPDF_Font formFont, const PrinterForm& form, const std::vector<PrinterFormShape>& shapes)
{
    rgbFill(page, {255, 255, 255});
    HPDF_Page_Rectangle(page, 0, 0, form.width, form.height);
    HPDF_Page_Fill(page);
    for (const PrinterFormShape& shape : shapes) drawShape(page, formFont, form.height, shape);
}

}  // namespace

std::string findPrinterFont(std::string& searched)
{
    namespace fs = std::filesystem;
    const fs::path name = fs::path("fonts") / "IBMPlexMono-Regular.ttf";
    const fs::path exe = executableDirectory();
    std::vector<fs::path> candidates;
    if (!exe.empty()) {
        candidates.push_back(exe / name);
        candidates.push_back(exe.parent_path() / name);
    }
    candidates.push_back(name);
    candidates.push_back(fs::path("assets") / name);
    candidates.push_back(fs::path("..") / "assets" / name);
    searched.clear();
    for (const auto& candidate : candidates) {
        std::error_code ignored;
        if (fs::is_regular_file(candidate, ignored)) return candidate.string();
        if (!searched.empty()) searched += ", ";
        searched += candidate.string();
    }
    return {};
}

bool writePrinterPdf(const std::string& path, const std::string& text,
                     const std::string& paper, std::string& error)
{
    int truncatedLines = 0;
    return writePrinterPdf(path, text, paper, error, truncatedLines);
}

bool writePrinterPdf(const std::string& path, const std::string& text,
                     const std::string& paper, std::string& error, int& truncatedLines)
{
    const PrinterDocument laidOut = layoutPrinterText(text, paper);
    truncatedLines = laidOut.truncatedLines;
    return writePrinterPdf(path, laidOut, error);
}

bool writePrinterPdf(const std::string& path, const PrinterDocument& laidOut, std::string& error)
{
    PdfError pdfError;
    HPDF_Doc document = HPDF_New(errorHandler, &pdfError);
    if (document == nullptr) {
        error = "cannot allocate PDF document";
        return false;
    }
    std::string searched;
    const std::filesystem::path font = findPrinterFont(searched);
    if (font.empty()) {
        error = "cannot find the bundled font IBMPlexMono-Regular.ttf (looked in " + searched + ")";
        HPDF_Free(document);
        return false;
    }

    HPDF_UseUTFEncodings(document);
    HPDF_SetCurrentEncoder(document, "UTF-8");
    const char* loadedName = HPDF_LoadTTFontFromFile(document, font.string().c_str(), HPDF_TRUE);
    HPDF_Font pdfFont = loadedName == nullptr ? nullptr : HPDF_GetFont(document, loadedName, "UTF-8");
    HPDF_Font formFont = HPDF_GetFont(document, "Helvetica", nullptr);
    if (pdfFont == nullptr || formFont == nullptr) {
        error = "cannot load bundled font " + font.string();
        HPDF_Free(document);
        return false;
    }

    const PrinterForm& form = laidOut.form;
    const std::vector<PrinterFormShape> shapes = printerFormShapes(form, laidOut.palette);
    for (const PrinterPage& laidOutPage : laidOut.pages) {
        HPDF_Page page = HPDF_AddPage(document);
        HPDF_Page_SetWidth(page, form.width);
        HPDF_Page_SetHeight(page, form.height);
        drawForm(page, formFont, form, shapes);
        HPDF_Page_SetRGBFill(page, 0, 0, 0);
        HPDF_Page_BeginText(page);
        HPDF_Page_SetFontAndSize(page, pdfFont, form.fontSize);
        for (const PrinterLine& line : laidOutPage.lines)
            HPDF_Page_TextOut(page, line.x, form.height - line.baseline, line.text.c_str());
        HPDF_Page_EndText(page);
    }

    const HPDF_STATUS saved = HPDF_SaveToFile(document, path.c_str());
    if (saved != HPDF_OK || pdfError.code != HPDF_OK) {
        std::ostringstream message;
        message << "libharu error 0x" << std::hex
                << (pdfError.code == HPDF_OK ? saved : pdfError.code)
                << " detail 0x" << pdfError.detail;
        error = message.str();
        HPDF_Free(document);
        return false;
    }
    HPDF_Free(document);
    return true;
}

}  // namespace sim36::host
