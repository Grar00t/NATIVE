// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
//
// Arithmetic with + - * / %, brackets, cell references and SUM, AVERAGE,
// MIN, MAX, COUNT, ABS and ROUND. The calculator uses it without cells.
#pragma once
#include "number.hpp"

namespace ui {

enum class Fault : uint8_t { none, syntax, name, value, divide, reference, range, cycle, pending };
const char *fault_text(Fault f); // as spreadsheets write it: "#DIV/0!"

struct Value {
    enum Kind : uint8_t { empty, number, text, fault } kind;
    Fault why;
    Number amount;
};

class Cells {
public:
    // Column and row from 0. A place outside the sheet is Fault::reference,
    // one not worked out yet Fault::pending.
    virtual Value at(int column, int row) const = 0;
};

// The value of the text after "=". It never recurses deeper than the text is
// long, and does not follow references: the caller works those out first.
Value evaluate(const char *text, const Cells *cells);

} // namespace ui
