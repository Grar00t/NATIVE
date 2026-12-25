// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
//
// The cells of a sheet, what their formulas come to, and the CSV form.
#pragma once
#include "formula.hpp"
#include "view.hpp"

namespace ui {

class SheetModel final : public Cells {
public:
    static constexpr int columns = 16, rows = 100, cell_bytes = TextField::capacity;
    static constexpr int csv_bytes = 65536;
    struct Storage {
        char text[rows][columns][cell_bytes];
        Value value[rows][columns];
        uint16_t stack[rows * columns]; // for recalculate
    };
    // The storage is apart, so that it is not part of the kernel's file.
    constexpr explicit SheetModel(Storage &s) : text_(s.text), value_(s.value), stack_(s.stack) {}

    void clear();
    const char *text(int column, int row) const { return text_[row][column]; }
    void set(int column, int row, const char *s);
    // Works every formula out again. Cells that wait on each other become
    // Fault::cycle.
    void recalculate();
    Value at(int column, int row) const override;

    // RFC 4180 with a line feed. The size, or -1 when it does not fit.
    int write_csv(char *out, int capacity) const;
    // nullptr, or why the bytes do not fit this sheet; it is empty then.
    const char *read_csv(const char *bytes, int size);

private:
    char (&text_)[rows][columns][cell_bytes];
    Value (&value_)[rows][columns];
    uint16_t (&stack_)[rows * columns];
    mutable int asked_ = 0; // the cell at() was last asked for
};

} // namespace ui
