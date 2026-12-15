// A 5250 outbound data stream read once, as the commands and orders a
// display station takes it for (IBM SA21-9247, 5250 Functions Reference).
//
// Where a command starts is not marked in the bytes: x'04' leads a command,
// and x'04' is also a row, a column, a length byte or a control byte inside
// an order.  `11 04 11` is a Set Buffer Address to row 4 column 17, not a
// Write To Display; `13 04 11` is an Insert Cursor; a Roll's operands, a
// Start of Header's bytes and a Write Structured Field's payload are all
// opaque to a byte search.  Only a reader that takes each command and order
// by its own length knows which is which, so there is one such reader, here,
// and everything that asks what a data stream holds asks it: the decoded
// display (ConsoleDisplay) and the work station's read-mode selection.
//
// The reader keeps no screen.  It answers what the bytes are, never what
// they did to a display.
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

namespace sim36::host::ds5250 {

constexpr uint8_t kEsc = 0x04;

// Commands (the byte after ESC).
constexpr uint8_t kClearUnit = 0x40;
constexpr uint8_t kClearUnitAlternate = 0x20;
constexpr uint8_t kClearFormatTable = 0x50;
constexpr uint8_t kWriteToDisplay = 0x11;
constexpr uint8_t kWriteErrorCode = 0x21;
constexpr uint8_t kWriteErrorCodeWindow = 0x22;
constexpr uint8_t kRoll = 0x23;
constexpr uint8_t kReadInputFields = 0x42;
constexpr uint8_t kReadMdtFields = 0x52;
constexpr uint8_t kReadMdtFieldsAlternate = 0x82;
constexpr uint8_t kSavePartialScreen = 0x03;
constexpr uint8_t kWriteStructuredField = 0xF3;

// Orders inside a Write To Display.
constexpr uint8_t kStartOfHeader = 0x01;
constexpr uint8_t kRepeatToAddress = 0x02;
constexpr uint8_t kEraseToAddress = 0x03;
constexpr uint8_t kTransparentData = 0x10;
constexpr uint8_t kSetBufferAddress = 0x11;
constexpr uint8_t kWriteExtendedAttribute = 0x12;
constexpr uint8_t kInsertCursor = 0x13;
constexpr uint8_t kMoveCursor = 0x14;
constexpr uint8_t kWriteDisplayStructuredField = 0x15;
constexpr uint8_t kStartOfField = 0x1D;

inline bool isOrder(uint8_t b)
{
    switch (b) {
    case kStartOfHeader: case kRepeatToAddress: case kEraseToAddress: case kEsc:
    case kTransparentData: case kSetBufferAddress: case kWriteExtendedAttribute:
    case kInsertCursor: case kMoveCursor: case kWriteDisplayStructuredField: case kStartOfField:
        return true;
    default:
        return false;
    }
}

enum class Kind {
    Command,         // ESC code; params = its control/parameter bytes
    Outside,         // bytes after a non-WTD command up to the next ESC: no orders there
    ErrorText,       // one byte of a Write Error Code's message (code = the byte)
    Header,          // SOH; params = the header bytes after the length byte
    SetAddress,      // SBA row col
    InsertCursor,    // IC row col (also inside Write Error Code text)
    MoveCursor,      // MC row col
    Repeat,          // RA row col fill
    Erase,           // EA row col; params = attribute types
    Field,           // SF: ffw, FCWs, attribute, length
    Transparent,     // TD; params = the bytes painted as they are
    ExtendedAttribute,       // WEA type value: no cell
    DisplayStructuredField,  // WDSF; params = the whole field after the order byte
    Data,            // one cell: a character, a null, an attribute (code = the byte)
    Truncated,       // a command or order the end cut short (code = its first byte); nothing follows
};

struct Token {
    Kind kind = Kind::Data;
    int start = 0, end = 0;           // the token's bytes, [start, end)
    uint8_t code = 0;                 // command code, order byte or data byte
    int paramStart = 0, paramEnd = 0; // see Kind
    uint8_t row = 0, col = 0, fill = 0;
    // Start of Field.
    int ffw = -1;                     // -1 when the SF carried none
    int resequenceNext = -1;          // x'80nn' FCW, or -1
    uint8_t attribute = 0;
    int fieldLength = 0;
    // Write Structured Field: each structured field's [start, end).
    std::vector<std::pair<int, int>> structuredFields;

    int paramLength() const { return paramEnd - paramStart; }
};

class Tokenizer {
public:
    // Bytes before the first command are read as Write To Display orders,
    // so a bare order fragment (as some callers and tests apply) still
    // decodes.
    Tokenizer(const uint8_t* data, int begin, int end) : d_(data), i_(begin), end_(end) {}

    bool next(Token& t)
    {
        if (i_ >= end_) return false;
        t = Token();
        t.start = i_;
        const uint8_t b = d_[i_];
        if (b == kEsc) {
            command(t);
        } else if (context_ == Context::Outside) {
            int p = i_;
            while (p < end_ && d_[p] != kEsc) p++;
            t.kind = Kind::Outside;
            t.paramStart = i_;
            t.paramEnd = p;
            i_ = p;
        } else if (context_ == Context::ErrorText) {
            if (b == kInsertCursor) {
                if (i_ + 2 < end_) {
                    t.kind = Kind::InsertCursor;
                    t.code = b;
                    t.row = d_[i_ + 1];
                    t.col = d_[i_ + 2];
                    i_ += 3;
                } else {
                    truncated(t, b);
                }
            } else {
                t.kind = Kind::ErrorText;
                t.code = b;
                i_ += 1;
            }
        } else {
            order(t);
        }
        t.end = i_;
        return true;
    }

private:
    enum class Context { Orders, ErrorText, Outside };

    void truncated(Token& t, uint8_t code)
    {
        t.kind = Kind::Truncated;
        t.code = code;
        i_ = end_;
    }

    void command(Token& t)
    {
        if (i_ + 1 >= end_) {
            truncated(t, kEsc);
            return;
        }
        const uint8_t code = d_[i_ + 1];
        t.kind = Kind::Command;
        t.code = code;
        int from = i_ + 2, count = 0;
        context_ = Context::Outside;
        switch (code) {
        case kWriteToDisplay:
            count = 2;   // CC1, CC2
            context_ = Context::Orders;
            break;
        case kReadInputFields: case kReadMdtFields: case kReadMdtFieldsAlternate:
            count = 2;   // CC1, CC2
            break;
        case kClearUnitAlternate:
            count = 1;   // x'00' or x'80'
            break;
        case kRoll:
            count = 3;   // direction/lines, top line, bottom line (1-based, SC30-3533 15.25)
            break;
        case kSavePartialScreen:
            count = 5;
            break;
        case kWriteErrorCode:
            context_ = Context::ErrorText;
            break;
        case kWriteErrorCodeWindow:
            count = 2;   // start and end of the window rows
            context_ = Context::ErrorText;
            break;
        case kWriteStructuredField: {
            // Consecutive LL C T ... fields.  The first is the command's own
            // and is taken by its length whatever it says; a later one must
            // look like a field (LL >= 4, fits, class x'D9').
            int p = from;
            while (p + 2 <= end_) {
                int ll = (d_[p] << 8) | d_[p + 1];
                if (!t.structuredFields.empty() && (ll < 4 || p + ll > end_ || d_[p + 2] != 0xD9)) break;
                int fieldEnd = p + (ll < 2 ? 2 : ll);
                if (fieldEnd > end_) fieldEnd = end_;
                t.structuredFields.emplace_back(p, fieldEnd);
                p = fieldEnd;
            }
            t.paramStart = from;
            t.paramEnd = p;
            i_ = p;
            return;
        }
        default:
            break;
        }
        int stop = from + count > end_ ? end_ : from + count;
        t.paramStart = from;
        t.paramEnd = stop;
        i_ = stop;
    }

    void order(Token& t)
    {
        const uint8_t b = d_[i_];
        t.code = b;
        auto need = [&](int n) { return i_ + n <= end_; };
        switch (b) {
        case kStartOfHeader: {
            if (!need(2)) return truncated(t, b);
            int n = d_[i_ + 1];
            t.kind = Kind::Header;
            t.paramStart = i_ + 2;
            t.paramEnd = i_ + 2 + n > end_ ? end_ : i_ + 2 + n;
            i_ = t.paramEnd;
            return;
        }
        case kSetBufferAddress: case kInsertCursor: case kMoveCursor: case kWriteExtendedAttribute:
            if (!need(3)) return truncated(t, b);
            t.kind = b == kSetBufferAddress ? Kind::SetAddress
                   : b == kInsertCursor     ? Kind::InsertCursor
                   : b == kMoveCursor       ? Kind::MoveCursor
                                            : Kind::ExtendedAttribute;
            t.row = d_[i_ + 1];
            t.col = d_[i_ + 2];
            i_ += 3;
            return;
        case kRepeatToAddress:
            if (!need(4)) return truncated(t, b);
            t.kind = Kind::Repeat;
            t.row = d_[i_ + 1];
            t.col = d_[i_ + 2];
            t.fill = d_[i_ + 3];
            i_ += 4;
            return;
        case kEraseToAddress: {
            // EA row col length types...; length counts itself.
            if (!need(4)) return truncated(t, b);
            t.kind = Kind::Erase;
            t.row = d_[i_ + 1];
            t.col = d_[i_ + 2];
            int n = d_[i_ + 3];
            t.paramStart = i_ + 4;
            int stop = i_ + 3 + (n < 1 ? 1 : n);
            t.paramEnd = stop > end_ ? end_ : stop;
            i_ = t.paramEnd;
            return;
        }
        case kTransparentData: {
            if (!need(3)) return truncated(t, b);
            int n = (d_[i_ + 1] << 8) | d_[i_ + 2];
            t.kind = Kind::Transparent;
            t.paramStart = i_ + 3;
            t.paramEnd = i_ + 3 + n > end_ ? end_ : i_ + 3 + n;
            i_ = t.paramEnd;
            return;
        }
        case kWriteDisplayStructuredField: {
            // LL counts its own two bytes.
            if (!need(3)) return truncated(t, b);
            int n = (d_[i_ + 1] << 8) | d_[i_ + 2];
            t.kind = Kind::DisplayStructuredField;
            t.paramStart = i_ + 1;
            int stop = i_ + 1 + (n < 2 ? 2 : n);
            t.paramEnd = stop > end_ ? end_ : stop;
            i_ = t.paramEnd;
            return;
        }
        case kStartOfField:
            return field(t);
        default:
            // Anything that is not an order takes a cell: a character, a
            // null (data, not nothing) or an attribute x'20'-x'3F'.
            t.kind = Kind::Data;
            i_ += 1;
            return;
        }
    }

    // SF [FFW(2)] [FCW(2)]... attribute length(2).  An FFW's first byte has
    // bit x'40', an FCW's bit x'80'; an attribute is x'20'-x'3F'.
    void field(Token& t)
    {
        int p = i_ + 1;
        if (p + 1 < end_ && (d_[p] & 0x40) != 0) {
            t.ffw = (d_[p] << 8) | d_[p + 1];
            p += 2;
        }
        while (p + 1 < end_ && (d_[p] & 0x80) != 0) {
            if (d_[p] == 0x80) t.resequenceNext = d_[p + 1];
            p += 2;
        }
        if (p + 3 > end_) return truncated(t, kStartOfField);
        t.kind = Kind::Field;
        t.attribute = d_[p];
        t.fieldLength = (d_[p + 1] << 8) | d_[p + 2];
        i_ = p + 3;
    }

    const uint8_t* d_;
    int i_, end_;
    Context context_ = Context::Orders;
};

}  // namespace sim36::host::ds5250
