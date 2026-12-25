// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
#include "sheet_model.hpp"

namespace ui {

void SheetModel::clear()
{
    for (auto &row : text_) for (auto &cell : row) cell[0] = '\0';
    for (auto &row : value_) for (auto &value : row) value = Value{};
}

void SheetModel::set(int column, int row, const char *s)
{
    copy(text_[row][column], cell_bytes, s);
    recalculate();
}

Value SheetModel::at(int column, int row) const
{
    if (column >= columns || row >= rows) return {Value::fault, Fault::reference, 0};
    asked_ = row * columns + column;
    return value_[row][column];
}

void SheetModel::recalculate()
{
    const auto waits = [](const Value &v) { return v.kind == Value::fault && v.why == Fault::pending; };
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < columns; ++c) {
            const char *s = text_[r][c];
            Value &v = value_[r][c];
            if (!*s) v = Value{};
            else if (*s == '=') v = Value{Value::fault, Fault::pending, 0};
            else {
                // A number is digits with an optional sign and nothing after.
                const bool negative = *s == '-';
                const char *p = s + negative;
                Number n;
                v = read_number(p, n) && !*p ? Value{Value::number, Fault::none, negative ? -n : n}
                                             : Value{Value::text, Fault::none, 0};
            }
        }
    // Depth first: a formula that needs a cell not worked out yet waits on the
    // stack while that cell is done. Every wait ends with one cell done, so
    // there are at most twice as many evaluations as cells.
    for (int first = 0; first < rows * columns; ++first) {
        int depth = 0;
        if (waits(value_[first / columns][first % columns])) stack_[depth++] = static_cast<uint16_t>(first);
        while (depth) {
            const int i = stack_[depth - 1];
            const Value v = evaluate(text_[i / columns][i % columns] + 1, this);
            if (!waits(v)) {
                value_[i / columns][i % columns] = v;
                --depth;
                continue;
            }
            int k = depth;
            while (k && stack_[k - 1] != asked_) --k;
            if (!k) {
                stack_[depth++] = static_cast<uint16_t>(asked_);
                continue;
            }
            // From there up, each cell waits on the next and the last on the first.
            for (; depth >= k; --depth) {
                const int c = stack_[depth - 1];
                value_[c / columns][c % columns] = Value{Value::fault, Fault::cycle, 0};
            }
        }
    }
}

int SheetModel::write_csv(char *out, int capacity) const
{
    int used = 0, last_row = -1;
    bool fits = true;
    const auto put = [&](char c) { if (used < capacity) out[used++] = c; else fits = false; };
    for (int r = 0; r < rows; ++r) for (int c = 0; c < columns; ++c) if (*text_[r][c]) last_row = r;
    for (int r = 0; r <= last_row; ++r) {
        int last = 0;
        for (int c = 0; c < columns; ++c) if (*text_[r][c]) last = c;
        for (int c = 0; c <= last; ++c) {
            const char *s = text_[r][c];
            bool quote = false;
            for (const char *p = s; *p; ++p) quote |= *p == ',' || *p == '"';
            if (c) put(',');
            if (quote) put('"');
            for (; *s; ++s) { if (*s == '"') put('"'); put(*s); }
            if (quote) put('"');
        }
        put('\n');
    }
    return fits ? used : -1;
}

const char *SheetModel::read_csv(const char *bytes, int size)
{
    int row = 0, column = 0, used = 0;
    bool quoted = false, started = false;
    const char *wrong = nullptr;
    clear();
    // A byte order mark in front is not content.
    int i = size >= 3 && bytes[0] == '\xef' && bytes[1] == '\xbb' && bytes[2] == '\xbf' ? 3 : 0;
    for (; i < size && !wrong; ++i) {
        const char c = bytes[i];
        if (!quoted && (c == ',' || c == '\n')) {
            if (c == ',') ++column; else { ++row; column = 0; }
            used = 0;
            started = false;
            continue;
        }
        if (!quoted && c == '\r' && i + 1 < size && bytes[i + 1] == '\n') continue;
        if (c == '"' && !started) { quoted = started = true; continue; }
        if (c == '"' && quoted) {
            if (i + 1 < size && bytes[i + 1] == '"') ++i;
            else { quoted = false; continue; }
        }
        started = true;
        if (column >= columns || row >= rows) wrong = "size";
        else if (static_cast<unsigned char>(c) < ' ') wrong = "content";
        else if (used + 1 >= cell_bytes) wrong = "cell";
        else {
            text_[row][column][used++] = c;
            text_[row][column][used] = '\0';
        }
    }
    if (!wrong && quoted) wrong = "content";
    if (wrong) clear();
    recalculate();
    return wrong;
}

} // namespace ui
