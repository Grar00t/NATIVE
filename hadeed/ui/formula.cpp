// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
#include "formula.hpp"

namespace ui {
namespace {

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; }
bool letter(char c) { return upper(c) >= 'A' && upper(c) <= 'Z'; }
bool digit(char c) { return c >= '0' && c <= '9'; }

enum class Function { sum, average, minimum, maximum, count, absolute, round };
constexpr struct { const char *name; Function function; } functions[] = {
    {"SUM", Function::sum}, {"AVERAGE", Function::average}, {"MIN", Function::minimum},
    {"MAX", Function::maximum}, {"COUNT", Function::count}, {"ABS", Function::absolute},
    {"ROUND", Function::round}};

class Parser {
public:
    Parser(const char *text, const Cells *cells) : at_(text), cells_(cells) {}

    Value run()
    {
        const Number result = sum();
        skip();
        if (*at_) fail(Fault::syntax);
        return fault_ == Fault::none ? Value{Value::number, Fault::none, result} : Value{Value::fault, fault_, 0};
    }

private:
    const char *at_;
    const Cells *cells_;
    Fault fault_ = Fault::none;

    // What a function has gathered from its arguments.
    struct Tally { Number total = 0, low = 0, high = 0; int64_t count = 0; };

    void skip() { while (*at_ == ' ') ++at_; }
    // The first fault stays, but a real one replaces "not worked out yet".
    Number fail(Fault f)
    {
        if (fault_ == Fault::none || fault_ == Fault::pending) fault_ = f;
        return 0;
    }
    bool stopped() const { return fault_ != Fault::none && fault_ != Fault::pending; }
    bool take(char c) { skip(); if (*at_ != c) return false; ++at_; return true; }
    Number add(Number a, Number b) { Number r; return __builtin_add_overflow(a, b, &r) ? fail(Fault::range) : r; }
    Number subtract(Number a, Number b) { Number r; return __builtin_sub_overflow(a, b, &r) ? fail(Fault::range) : r; }
    Number scale(Number a, Number b, Number c)
    {
        Number r;
        if (c == 0) return fail(fault_ == Fault::pending ? Fault::pending : Fault::divide);
        return multiply_divide(a, b, c, r) ? r : fail(Fault::range);
    }

    Number sum()
    {
        Number left = product();
        while (!stopped()) {
            if (take('+')) left = add(left, product());
            else if (take('-')) left = subtract(left, product());
            else break;
        }
        return left;
    }

    Number product()
    {
        Number left = signed_term();
        while (!stopped()) {
            if (take('*')) left = scale(left, signed_term(), number_one);
            else if (take('/')) left = scale(left, number_one, signed_term());
            else break;
        }
        return left;
    }

    Number signed_term()
    {
        bool negative = false;
        for (;;) {
            if (take('-')) negative = !negative;
            else if (!take('+')) break;
        }
        Number v = term();
        while (!stopped() && take('%')) v = scale(v, 1, 100);
        return negative ? subtract(0, v) : v;
    }

    Number term()
    {
        if (stopped()) return 0;
        skip();
        if (take('(')) {
            const Number v = sum();
            if (!take(')')) return fail(Fault::syntax);
            return v;
        }
        if (digit(*at_) || *at_ == '.') {
            const bool any = digit(*at_) || digit(at_[1]);
            Number v;
            return read_number(at_, v) ? v : fail(any ? Fault::range : Fault::syntax);
        }
        if (letter(*at_)) {
            int column, row;
            const char *const start = at_;
            if (reference(column, row)) return amount(cell(column, row));
            at_ = start;
            return call();
        }
        return fail(Fault::syntax);
    }

    // B12: moves past it when that is what stands here.
    bool reference(int &column, int &row)
    {
        const char *s = at_;
        column = row = 0;
        for (; letter(*s) && column < 1000; ++s) column = column * 26 + upper(*s) - 'A' + 1;
        if (s == at_ || letter(*s) || !digit(*s)) return false;
        for (; digit(*s) && row < 100000; ++s) row = row * 10 + *s - '0';
        if (letter(*s) || digit(*s) || *s == '(') return false;
        --column;
        --row;
        at_ = s;
        return true;
    }

    Value cell(int column, int row)
    {
        if (!cells_) return {Value::fault, Fault::name, 0};
        if (column < 0 || row < 0) return {Value::fault, Fault::reference, 0};
        return cells_->at(column, row);
    }

    Number amount(const Value &v)
    {
        if (v.kind == Value::fault) return fail(v.why);
        if (v.kind == Value::text) return fail(Fault::value);
        return v.kind == Value::number ? v.amount : 0;
    }

    void count(Tally &t, Number v)
    {
        if (!t.count || v < t.low) t.low = v;
        if (!t.count || v > t.high) t.high = v;
        t.total = add(t.total, v);
        ++t.count;
    }

    // One argument: a cell or a block of cells, whose text and empty cells do
    // not count, or an expression.
    void argument(Tally &t)
    {
        int c0, r0, c1, r1;
        skip();
        const char *const start = at_;
        if (reference(c0, r0)) {
            c1 = c0;
            r1 = r0;
            const bool block = take(':');
            if (block) {
                skip();
                if (!reference(c1, r1)) { fail(Fault::syntax); return; }
            }
            skip();
            if (block || *at_ == ',' || *at_ == ';' || *at_ == ')') {
                if (c1 < c0) { const int s = c0; c0 = c1; c1 = s; }
                if (r1 < r0) { const int s = r0; r0 = r1; r1 = s; }
                for (int row = r0; row <= r1 && !stopped(); ++row)
                    for (int column = c0; column <= c1 && !stopped(); ++column) {
                        const Value v = cell(column, row);
                        if (v.kind == Value::fault) fail(v.why);
                        else if (v.kind == Value::number) count(t, v.amount);
                    }
                return;
            }
            at_ = start;
        }
        count(t, sum());
    }

    Number call()
    {
        const char *const start = at_;
        int n = 0;
        while (letter(at_[n])) ++n;
        for (const auto &f : functions) {
            int k = 0;
            while (k < n && f.name[k] && upper(start[k]) == f.name[k]) ++k;
            if (k != n || f.name[k]) continue;
            at_ += n;
            if (!take('(')) return fail(Fault::syntax);
            return f.function == Function::absolute || f.function == Function::round ? plain(f.function)
                                                                                     : gather(f.function);
        }
        return fail(Fault::name);
    }

    Number gather(Function f)
    {
        Tally t;
        do argument(t); while (!stopped() && (take(',') || take(';')));
        if (!take(')')) return fail(Fault::syntax);
        switch (f) {
        case Function::average: return scale(t.total, 1, t.count);
        case Function::minimum: return t.low;
        case Function::maximum: return t.high;
        case Function::count: return t.count * number_one;
        default: return t.total;
        }
    }

    // ABS(x) and ROUND(x, places).
    Number plain(Function f)
    {
        const Number v = sum();
        Number places = 0;
        if (f == Function::round) {
            if (!take(',') && !take(';')) return fail(Fault::syntax);
            places = sum();
        }
        if (!take(')')) return fail(Fault::syntax);
        if (f == Function::absolute) return v < 0 ? subtract(0, v) : v;
        if (places % number_one || places < 0) return fail(Fault::value);
        Number unit = number_one;
        for (Number i = 0; i < places / number_one && unit > 1; ++i) unit /= 10;
        Number whole;
        if (!multiply_divide(v, 1, unit, whole)) return fail(Fault::range);
        return __builtin_mul_overflow(whole, unit, &whole) ? fail(Fault::range) : whole;
    }
};

} // namespace

const char *fault_text(Fault f)
{
    switch (f) {
    case Fault::name: return "#NAME?";
    case Fault::value: return "#VALUE!";
    case Fault::divide: return "#DIV/0!";
    case Fault::reference: return "#REF!";
    case Fault::range: return "#NUM!";
    case Fault::cycle: return "#CYCLE!";
    default: return "#ERROR!";
    }
}

Value evaluate(const char *text, const Cells *cells) { return Parser(text, cells).run(); }

} // namespace ui
