// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
//
// The applications, the question and the C door to them (ui.h).
#include "sheet_model.hpp"
#include "ui.h"
#include "viewer.hpp"

// The layouts, as they are in the XML files, each with a terminator.
#define LAYOUT(name)                                                                                    \
    __asm__(".pushsection .rodata\n.global layout_" #name "\nlayout_" #name ":\n.incbin \"ui/" #name \
            ".xml\"\n.byte 0\n.popsection");                                                            \
    extern "C" __attribute__((visibility("hidden"))) const char layout_##name[]
LAYOUT(calculator);
LAYOUT(sheet);
LAYOUT(devices);
LAYOUT(memory);
LAYOUT(settings);
LAYOUT(files);
LAYOUT(viewer);
LAYOUT(dialog);

namespace ui {
namespace {

// ---- the question before what cannot be undone

class Dialog final : public App {
public:
    constexpr explicit Dialog(View &v) : App(v) {}
    bool open() const { return yes_ != nullptr; }

    void ask(const ui_question &q, void (*yes)())
    {
        say("title", q.title[0], q.title[1]);
        say("text", q.text[0], q.text[1]);
        say("yes", q.yes[0], q.yes[1]);
        yes_ = yes;
        since_ = hal_->milliseconds();
        focus(false);
        char line[96];
        copy(line, sizeof line, "ASK ");
        append(line, sizeof line, q.title[0]);
        hal_->log(line);
    }

    void panel(Box b) const
    {
        const Graphics g(*hal_);
        g.fill_rectangle(b, HAL_SURFACE);
        g.draw_rectangle(b, HAL_BORDER_STRONG);
        g.fill_rectangle({{b.x, b.y, b.w, 3}}, HAL_ACCENT);
    }

    void type(char c) override { if (c == '\n' || c == ' ') answer(on_yes_); }
    bool key(ui_key k) override
    {
        if (k == UI_KEY_ESCAPE) answer(false);
        else if (k == UI_KEY_TAB || k == UI_KEY_LEFT || k == UI_KEY_RIGHT) focus(!on_yes_);
        return true;
    }

private:
    void (*yes_)() = nullptr;
    unsigned since_ = 0;
    bool on_yes_ = false;

    void focus(bool yes)
    {
        on_yes_ = yes;
        if (Node *n = view_.find("yes")) n->focus = yes;
        if (Node *n = view_.find("no")) n->focus = !yes;
    }

    void answer(bool yes)
    {
        if (!yes_ || (yes && hal_->milliseconds() - since_ < UI_QUESTION_GUARD_MS)) return;
        void (*const act)() = yes_;
        yes_ = nullptr;
        hal_->log(yes ? "ANSWER yes" : "ANSWER no");
        if (yes) act();
    }

    void pressed(const char *id) override { answer(same(id, "yes")); }
};

View dialog_view;
constinit Dialog dialog(dialog_view);

// ---- calculator

class Calculator final : public App {
public:
    constexpr explicit Calculator(View &v) : App(v) {}

    void type(char c) override
    {
        if (c == '\n' || c == '=') { work_out(); return; }
        if (c == '\b') {
            fault_ = Fault::none;
            if (done_) clear(); else input_.backspace();
            return;
        }
        bool known = false;
        for (const char *p = "0123456789.+-*/()%"; *p; ++p) known |= *p == c;
        if (!known) return;
        // After a result an operator goes on with it; a digit starts again.
        if (done_ && c != '+' && c != '-' && c != '*' && c != '/' && c != '%') input_.set("");
        done_ = false;
        fault_ = Fault::none;
        above_[0] = '\0';
        if (operation(c) && !make_room(c)) return;
        (void)input_.insert(c);
    }

    bool key(ui_key k) override
    {
        if (k == UI_KEY_LEFT || k == UI_KEY_RIGHT) { done_ = false; input_.move(k == UI_KEY_LEFT ? -1 : 1); }
        else if (k == UI_KEY_HOME) input_.home();
        else if (k == UI_KEY_END) input_.end();
        else if (k == UI_KEY_DELETE) { fault_ = Fault::none; input_.erase(); }
        else return false;
        return true;
    }

private:
    TextField input_{};
    char above_[TextField::capacity + 4] = {};
    Fault fault_ = Fault::none;
    bool done_ = false;

    void clear() { input_.set(""); above_[0] = '\0'; fault_ = Fault::none; done_ = false; }

    static bool operation(char c) { return c == '+' || c == '-' || c == '*' || c == '/' || c == '%'; }
    // What may stand after an operator or at the start: a number, a bracket
    // and a minus sign. After + or - a minus takes the operator's place.
    static bool opens(char before) { return !before || before == '(' || before == '*' || before == '/'; }
    char before() const { return input_.caret() ? input_.text()[input_.caret() - 1] : '\0'; }

    // The last operator typed is the one meant: takes out those it replaces.
    // False when it has nothing to work on.
    bool make_room(char c)
    {
        if (c == '-' && opens(before())) return true;
        if (c == '%') return !opens(before()) && before() != '+' && before() != '-';
        // A lone sign stays: there is no number in front of it to work on.
        int n = 0;
        while (n < input_.caret() && before_is_operator(n)) ++n;
        const int left = input_.caret() - n;
        if (!left || input_.text()[left - 1] == '(') return false;
        while (n--) input_.backspace();
        return true;
    }
    bool before_is_operator(int n) const
    {
        const char o = input_.text()[input_.caret() - 1 - n];
        return operation(o) && o != '%';
    }

    // Moving the caret or erasing can still leave two operators in a row.
    bool tangled() const
    {
        const char *const s = input_.text();
        for (int i = 1; *s && s[i]; ++i)
            if (operation(s[i]) && s[i - 1] != '%' && operation(s[i - 1]) &&
                !(s[i] == '-' && opens(s[i - 1]))) return true;
        return false;
    }

    void work_out()
    {
        if (done_ || !*input_.text()) return;
        const Value v = tangled() ? Value{Value::fault, Fault::syntax, 0} : evaluate(input_.text(), nullptr);
        copy(above_, sizeof above_, input_.text());
        if (v.kind == Value::number) {
            char text[number_chars];
            append(above_, sizeof above_, " =");
            write_number(v.amount, text);
            input_.set(text);
            done_ = true;
        } else {
            fault_ = v.kind == Value::fault ? v.why : Fault::syntax;
        }
        char line[TextField::capacity + 12];
        copy(line, sizeof line, input_.text());
        if (fault_ != Fault::none) {
            append(line, sizeof line, " ");
            append(line, sizeof line, fault_text(fault_));
        }
        hal_->log(line);
    }

    void pressed(const char *id) override
    {
        if (same(id, "clear")) clear(); else type(*id);
    }

    void canvas(const Graphics &g, const Node &n, bool active) override
    {
        g.fill_rectangle(n.box, HAL_PANEL);
        g.draw_rectangle(n.box, HAL_BORDER_STRONG);
        const Box in = n.box.inset(10);
        g.set_clip(in);
        g.draw_string(fault_ == Fault::none     ? above_
                      : fault_ == Fault::divide ? pick("division by zero", "قسمة على صفر")
                      : fault_ == Fault::range  ? pick("too large", "أكبر من المدى")
                                                : pick("not complete", "العملية ناقصة"),
                      {{in.x, in.y, in.w, 24}}, HAL_RIGHT, fault_ == Fault::none ? HAL_MUTED : HAL_ACCENT);
        const char *const s = *input_.text() ? input_.text() : "0";
        const Box line{{in.x, in.y + 32, in.w - 4, 30}};
        const int width = g.measure_string(s, HAL_FONT_MONO);
        // A long line keeps the caret in sight.
        char before[TextField::capacity];
        copy(before, input_.caret() + 1, input_.text());
        const int behind = width - (*input_.text() ? g.measure_string(before, HAL_FONT_MONO) : width);
        const int shift = behind > line.w - 4 ? behind - line.w + 4 : 0;
        g.draw_string(s, {{line.x + shift, line.y, line.w, line.h}}, HAL_RIGHT, HAL_TEXT, HAL_FONT_MONO);
        if (active && !done_)
            g.fill_rectangle({{line.x + line.w + shift - behind + 1, line.y + 5, 2, line.h - 10}}, HAL_TEXT);
        g.reset_clip();
    }
};

// ---- sheet

constexpr int cell_height = 24, cell_width = 104, head_width = 40;

SheetModel::Storage cells;
constinit SheetModel model(cells);
char csv[SheetModel::csv_bytes];

class Sheet final : public App {
public:
    constexpr explicit Sheet(View &v) : App(v) {}
    bool unsaved() const { return changed_ || editing_; }

    void type(char c) override
    {
        if (naming_) {
            if (c == '\n') naming_ = false;
            else if (c == '\b') name_.backspace();
            else (void)name_.insert(c);
            return;
        }
        if (c == '\n') { commit(); go(0, 1); return; }
        if (!editing_) {
            // Typing on a cell replaces it; Backspace edits what is there.
            if (c != '\b') content_.set("");
            editing_ = true;
        }
        if (c == '\b') content_.backspace(); else (void)content_.insert(c);
    }

    bool key(ui_key k) override
    {
        if (naming_) {
            switch (k) {
            case UI_KEY_LEFT: name_.move(-1); return true;
            case UI_KEY_RIGHT: name_.move(1); return true;
            case UI_KEY_HOME: name_.home(); return true;
            case UI_KEY_END: name_.end(); return true;
            case UI_KEY_DELETE: name_.erase(); return true;
            case UI_KEY_TAB: case UI_KEY_ESCAPE: naming_ = false; return true;
            default: break;
            }
        } else if (editing_) {
            switch (k) {
            case UI_KEY_LEFT: content_.move(-1); return true;
            case UI_KEY_RIGHT: content_.move(1); return true;
            case UI_KEY_HOME: content_.home(); return true;
            case UI_KEY_END: content_.end(); return true;
            case UI_KEY_DELETE: content_.erase(); return true;
            case UI_KEY_ESCAPE: editing_ = false; show(); return true;
            default: break;
            }
        }
        switch (k) {
        case UI_KEY_LEFT: go(-1, 0); return true;
        case UI_KEY_RIGHT: case UI_KEY_TAB: commit(); go(1, 0); return true;
        case UI_KEY_UP: commit(); go(0, -1); return true;
        case UI_KEY_DOWN: commit(); go(0, 1); return true;
        case UI_KEY_PAGE_UP: commit(); go(0, 1 - shown_rows_); return true;
        case UI_KEY_PAGE_DOWN: commit(); go(0, shown_rows_ - 1); return true;
        case UI_KEY_HOME: go(-column_, 0); return true;
        case UI_KEY_END: go(SheetModel::columns, 0); return true;
        case UI_KEY_DELETE: content_.set(""); editing_ = true; commit(); return true;
        case UI_KEY_SAVE: save(); return true;
        case UI_KEY_NEW: fresh(); return true;
        default: return false;
        }
    }

private:
    TextField name_{}, content_{};
    char place_[8] = {};
    int column_ = 0, row_ = 0, left_ = 0, top_ = 0, shown_columns_ = 1, shown_rows_ = 1;
    char own_[TextField::capacity] = {}; // the file the cells came from or went to
    bool editing_ = false, naming_ = false, changed_ = false;

    void ready() override
    {
        model.clear();
        name_.set("SHEET.CSV");
        show();
        help();
    }

    void help()
    {
        say("status", "=A1*2  =SUM(A1:A9)  AVERAGE MIN MAX COUNT ROUND ABS", "مثال: \u2066=SUM(A1:A9)\u2069 ثم Enter");
    }

    void show()
    {
        int n = 0;
        place_[n++] = static_cast<char>('A' + column_);
        const int r = row_ + 1;
        if (r >= 100) place_[n++] = static_cast<char>('0' + r / 100);
        if (r >= 10) place_[n++] = static_cast<char>('0' + r / 10 % 10);
        place_[n++] = static_cast<char>('0' + r % 10);
        place_[n] = '\0';
        say("place", place_, place_);
        content_.set(model.text(column_, row_));
    }

    void commit()
    {
        if (!editing_) return;
        editing_ = false;
        if (same(content_.text(), model.text(column_, row_))) return;
        model.set(column_, row_, content_.text());
        changed_ = true;
        char line[TextField::capacity + 8 + number_chars];
        copy(line, sizeof line, place_);
        append(line, sizeof line, " ");
        const Value v = model.at(column_, row_);
        char amount[number_chars];
        write_number(v.amount, amount);
        append(line, sizeof line, v.kind == Value::number ? amount : v.kind == Value::fault ? fault_text(v.why)
                                                                                            : content_.text());
        hal_->log(line);
    }

    void go(int right, int down)
    {
        const auto within = [](int v, int most) { return v < 0 ? 0 : v > most ? most : v; };
        column_ = within(column_ + right, SheetModel::columns - 1);
        row_ = within(row_ + down, SheetModel::rows - 1);
        if (column_ < left_) left_ = column_;
        if (row_ < top_) top_ = row_;
        if (column_ >= left_ + shown_columns_) left_ = column_ - shown_columns_ + 1;
        if (row_ >= top_ + shown_rows_) top_ = row_ - shown_rows_ + 1;
        show();
    }

    void settled()
    {
        changed_ = editing_ = false;
        column_ = row_ = left_ = top_ = 0;
        show();
    }

    void fresh()
    {
        static constexpr ui_question q = {
            {"Start an empty sheet?", "بدء جدول فارغ؟"},
            {"The changes that were not saved will be lost.", "ستُفقد التغييرات التي لم تُحفظ."},
            {"Discard changes", "ترك التغييرات"}};
        commit();
        if (changed_) dialog.ask(q, now_fresh); else fresh_now();
    }

    void fresh_now()
    {
        model.clear();
        settled();
        own_[0] = '\0';
        help();
        hal_->log("SHEET new");
    }

    void open()
    {
        static constexpr ui_question q = {
            {"Open another sheet?", "فتح جدول آخر؟"},
            {"The changes that were not saved will be lost.", "ستُفقد التغييرات التي لم تُحفظ."},
            {"Discard changes", "ترك التغييرات"}};
        commit();
        if (changed_) dialog.ask(q, now_open); else open_now();
    }

    void open_now()
    {
        size_t size = 0;
        const hal_file rc = hal_->read_file(name_.text(), csv, sizeof csv, &size);
        if (rc == HAL_FILE_MISSING) say("status", "There is no file of that name.", "لا يوجد ملف بهذا الاسم.");
        else if (rc == HAL_FILE_TOO_LARGE) say("status", "The file is over 64 KiB.", "الملف أكبر من المسموح.");
        else if (rc != HAL_FILE_OK) say("status", "The disk could not be read.", "تعذرت قراءة القرص.");
        else {
            const char *const wrong = model.read_csv(csv, static_cast<int>(size));
            settled();
            copy(own_, sizeof own_, wrong ? "" : name_.text());
            if (!wrong) say("status", "Opened.", "فُتح الملف.");
            else if (same(wrong, "size")) say("status", "Not opened: more than 16 columns or 100 rows.", "لم يُفتح: الجدول أكبر من المسموح.");
            else if (same(wrong, "cell")) say("status", "Not opened: a cell is longer than 63 bytes.", "لم يُفتح: خلية أطول من المسموح.");
            else say("status", "Not opened: this is not a CSV text file.", "لم يُفتح: ليس ملف CSV نصيا.");
            hal_->log(wrong ? "SHEET open refused" : "SHEET opened");
            return;
        }
        hal_->log("SHEET open failed");
    }

    void save()
    {
        static constexpr ui_question q = {
            {"Replace the file?", "استبدال الملف؟"},
            {"Another file has this name. What it holds will be lost.", "يوجد ملف آخر بهذا الاسم، وسيُفقد ما فيه."},
            {"Replace", "استبدال"}};
        commit();
        size_t size = 0;
        const hal_file there = same(own_, name_.text()) ? HAL_FILE_MISSING
                                                        : hal_->read_file(name_.text(), csv, sizeof csv, &size);
        if (there == HAL_FILE_OK || there == HAL_FILE_TOO_LARGE) dialog.ask(q, now_save);
        else if (there == HAL_FILE_FAILED) refused(); // it may hold a file: neither replaced nor asked about
        else save_now();
    }

    void refused()
    {
        say("status", "Not saved: the disk or the name was refused (names are 8.3).",
            "لم يُحفظ: رفض القرص الكتابة أو الاسم.");
        hal_->log("SHEET save failed");
    }

    void save_now()
    {
        const int size = model.write_csv(csv, sizeof csv);
        if (size < 0) { say("status", "Not saved: over 64 KiB.", "لم يُحفظ: أكبر من المسموح."); return; }
        if (hal_->write_file(name_.text(), csv, static_cast<size_t>(size)) != HAL_FILE_OK) {
            refused();
            return;
        }
        changed_ = false;
        copy(own_, sizeof own_, name_.text());
        say("status", "Saved.", "حُفظ الملف.");
        hal_->log("SHEET saved");
    }

    // What the question calls after "yes"; defined after the object.
    static void now_fresh();
    static void now_open();
    static void now_save();

    void pressed(const char *id) override
    {
        naming_ = same(id, "name");
        if (same(id, "new")) fresh();
        else if (same(id, "open")) open();
        else if (same(id, "save")) save();
        else if (same(id, "content") && !editing_) editing_ = true;
        if (naming_) commit();
    }

    const TextField *field(const char *id) const override { return same(id, "name") ? &name_ : &content_; }
    bool focused(const char *id) const override { return same(id, "name") == naming_ && (naming_ || editing_); }

    void canvas(const Graphics &g, const Node &n, bool active) override
    {
        const Box b = n.box;
        shown_columns_ = (b.w - head_width) / cell_width > 0 ? (b.w - head_width) / cell_width : 1;
        shown_rows_ = b.h / cell_height > 1 ? b.h / cell_height - 1 : 1;
        g.fill_rectangle(b, HAL_SURFACE);
        g.fill_rectangle({{b.x, b.y, b.w, cell_height}}, HAL_PANEL);
        g.fill_rectangle({{b.x, b.y, head_width, b.h}}, HAL_PANEL);
        for (int c = left_; c < SheetModel::columns; ++c) {
            const int x = b.x + head_width + (c - left_) * cell_width;
            if (x + cell_width > b.x + b.w) break;
            const char head[2] = {static_cast<char>('A' + c), '\0'};
            g.draw_string(head, {{x, b.y, cell_width, cell_height}}, HAL_CENTER, c == column_ ? HAL_ACCENT : HAL_MUTED);
            for (int r = top_; r < SheetModel::rows && r - top_ < shown_rows_; ++r)
                draw_cell(g, {{x, b.y + (r - top_ + 1) * cell_height, cell_width, cell_height}}, c, r, active);
            g.fill_rectangle({{x, b.y, 1, b.h}}, HAL_BORDER);
        }
        for (int r = top_; r < SheetModel::rows && r - top_ < shown_rows_; ++r) {
            const int y = b.y + (r - top_ + 1) * cell_height;
            char text[number_chars];
            write_number(Number{r + 1} * number_one, text);
            g.draw_string(text, {{b.x, y, head_width, cell_height}}, HAL_CENTER, r == row_ ? HAL_ACCENT : HAL_MUTED);
            g.fill_rectangle({{b.x, y, b.w, 1}}, HAL_BORDER);
        }
        g.draw_rectangle(b, HAL_BORDER_STRONG);
        const int cx = (column_ - left_) * cell_width, cy = (row_ - top_ + 1) * cell_height;
        if (cx >= 0 && head_width + cx + cell_width <= b.w && cy + cell_height <= b.h) {
            const Box here{{b.x + head_width + cx, b.y + cy, cell_width + 1, cell_height + 1}};
            g.draw_rectangle(here, HAL_ACCENT);
            g.draw_rectangle(here.inset(1), HAL_ACCENT);
        }
    }

    void draw_cell(const Graphics &g, Box b, int c, int r, bool)
    {
        const Box in{{b.x + 5, b.y + 1, b.w - 9, b.h - 1}};
        if (editing_ && c == column_ && r == row_) {
            g.set_clip(in);
            g.draw_string(content_.text(), in, HAL_LEFT, HAL_TEXT);
            g.reset_clip();
            return;
        }
        const Value v = model.at(c, r);
        if (v.kind == Value::empty) return;
        char amount[number_chars];
        const char *s = v.kind == Value::fault ? fault_text(v.why) : model.text(c, r);
        if (v.kind == Value::number) {
            write_number(v.amount, amount);
            s = amount;
            // A number that does not fit is never shown cut.
            if (g.measure_string(s) > in.w) s = "####";
        }
        g.set_clip(in);
        g.draw_string(s, in, v.kind == Value::number ? HAL_RIGHT : v.kind == Value::fault ? HAL_CENTER : HAL_LEFT,
                      v.kind == Value::fault ? HAL_ACCENT : HAL_TEXT);
        g.reset_clip();
    }

    void canvas_click(const Node &, int x, int y) override
    {
        naming_ = false;
        if (x < head_width || y < cell_height) return;
        const int c = left_ + (x - head_width) / cell_width, r = top_ + y / cell_height - 1;
        if (c >= SheetModel::columns || r >= SheetModel::rows || c - left_ >= shown_columns_ || r - top_ >= shown_rows_) return;
        commit();
        column_ = c;
        row_ = r;
        show();
    }
};

// ---- devices

constexpr int device_height = 28, kind_width = 130;

class Devices final : public App {
public:
    constexpr explicit Devices(View &v) : App(v) {}
    void type(char) override {}
    bool key(ui_key k) override
    {
        if (k == UI_KEY_DOWN || k == UI_KEY_PAGE_DOWN) turn(1);
        else if (k == UI_KEY_UP || k == UI_KEY_PAGE_UP) turn(-1);
        else if (k == UI_KEY_SAVE) report();
        else return false;
        return true;
    }

private:
    int first_ = 0, shown_ = 1;

    void turn(int by)
    {
        hal_device d;
        const int next = first_ + by * shown_;
        if (next < 0) first_ = 0;
        else if (hal_->device(static_cast<unsigned>(next), &d)) first_ = next;
    }

    void pressed(const char *id) override
    {
        if (same(id, "more")) turn(1);
        else if (same(id, "back")) turn(-1);
        else if (same(id, "save")) report();
    }

    // The same list as text, for sending or comparing.
    void report()
    {
        hal_device d;
        csv[0] = '\0';
        for (unsigned i = 0; hal_->device(i, &d); ++i) {
            append(csv, sizeof csv, d.kind);
            append(csv, sizeof csv, d.working ? ": " : " (no driver): ");
            append(csv, sizeof csv, d.detail);
            append(csv, sizeof csv, "\n");
        }
        const bool good = hal_->write_file("D:\\DEVICES.TXT", csv, static_cast<size_t>(length(csv))) == HAL_FILE_OK;
        if (good) say("status", "Saved to D:\\DEVICES.TXT", "حُفظ في \u2066D:\\DEVICES.TXT\u2069");
        else say("status", "Not saved: the disk refused.", "لم يُحفظ: رفض القرص الكتابة.");
        hal_->log(good ? "DEVICES saved" : "DEVICES save failed");
    }

    void canvas(const Graphics &g, const Node &n, bool) override
    {
        const Box b = n.box;
        shown_ = b.h / device_height > 0 ? b.h / device_height : 1;
        g.draw_rectangle(b, HAL_BORDER);
        hal_device d;
        for (int k = 0; k < shown_ && hal_->device(static_cast<unsigned>(first_ + k), &d); ++k) {
            // Device names are Latin: the list reads left to right.
            const Box row{{b.x + 1, b.y + k * device_height, b.w - 2, device_height}};
            if (k) g.fill_rectangle({{row.x, row.y, row.w, 1}}, HAL_BORDER);
            g.set_clip(row);
            g.fill_rectangle({{row.x + 10, row.y + 10, 8, 8}}, d.working ? HAL_ACCENT : HAL_BORDER_STRONG);
            g.draw_string(d.kind, {{row.x + 28, row.y, kind_width, row.h}}, HAL_LEFT, HAL_MUTED);
            g.draw_string(d.detail, {{row.x + 28 + kind_width, row.y, row.w - kind_width - 28, row.h}}, HAL_LEFT,
                          d.working ? HAL_TEXT : HAL_MUTED);
            g.reset_clip();
        }
    }
};

// ---- pages of rows: memory and settings

class Rows final : public App {
public:
    static constexpr int most = 8;
    constexpr Rows(View &v, hal_row (&rows)[most], hal_page page) : App(v), rows_(rows), page_(page) {}
    void type(char) override {}
    bool key(ui_key) override { return false; }

private:
    hal_row (&rows_)[most];
    hal_page page_;

    void refresh() override
    {
        for (int i = 0; i < most; ++i) {
            hal_row &row = rows_[i];
            if (!hal_->row(page_, static_cast<unsigned>(i), arabic_, &row)) break;
            const char digit = static_cast<char>('0' + i);
            const char name[] = {'n', digit, '\0'}, value[] = {'v', digit, '\0'}, button[] = {'b', digit, '\0'};
            say(name, row.name, row.name);
            say(value, row.value, row.value);
            if (Node *n = view_.find(value)) n->ink = row.muted ? HAL_MUTED : HAL_TEXT;
            const char *const label = row.button ? row.button : "";
            say(button, label, label);
        }
    }

    void pressed(const char *id) override { hal_->press(page_, static_cast<unsigned>(id[1] - '0')); }
};

// ---- files

constexpr int entry_height = 26;

class Files final : public App {
public:
    constexpr explicit Files(View &v) : App(v) {}

    void type(char c) override
    {
        if (c == '\n' && selected_ >= 0) open(selected_);
        else if (c == '\b') browse(HAL_BROWSE_UP);
    }

    bool key(ui_key k) override
    {
        switch (k) {
        case UI_KEY_UP: select(selected_ - 1); return true;
        case UI_KEY_DOWN: select(selected_ + 1); return true;
        case UI_KEY_PAGE_UP: select(selected_ - shown_); return true;
        case UI_KEY_PAGE_DOWN: select(selected_ + shown_); return true;
        case UI_KEY_HOME: select(0); return true;
        case UI_KEY_END: select(folder_.count - 1); return true;
        default: return false;
        }
    }

private:
    hal_folder folder_{};
    int selected_ = -1, top_ = 0, shown_ = 1, over_ = -1;
    char path_[96] = {}, count_[HAL_TEXT_CHARS] = {};

    static void add_number(char *out, int size, int n)
    {
        char text[number_chars];
        write_number(Number{n} * number_one, text);
        append(out, size, "\u2066");
        append(out, size, text);
        append(out, size, "\u2069");
    }

    void refresh() override
    {
        hal_->folder(&folder_);
        // Another folder, opened here or by the terminal, starts at its top.
        char now[96];
        copy(now, sizeof now, "\u2066");
        append(now, sizeof now, folder_.path);
        append(now, sizeof now, "\u2069");
        if (!same(now, path_)) {
            copy(path_, sizeof path_, now);
            selected_ = -1;
            top_ = 0;
        }
        if (selected_ >= folder_.count) selected_ = folder_.count - 1;
        if (top_ >= folder_.count) top_ = 0;
        count_[0] = '\0';
        add_number(count_, sizeof count_, folder_.count);
        append(count_, sizeof count_, pick(" items", " عنصر"));
        if (folder_.skipped) {
            append(count_, sizeof count_, pick(", not shown: ", "، غير معروض: "));
            add_number(count_, sizeof count_, folder_.skipped);
        }
        say("path", path_, path_);
        say("count", count_, count_);
        enable("c", folder_.has_c);
        enable("d", folder_.has_d);
        enable("up", length(folder_.path) > 3);
        enable("back", top_ > 0);
        enable("more", top_ + shown_ < folder_.count);
        if (Node *n = view_.find("c")) n->accent = *folder_.path == 'C';
        if (Node *n = view_.find("d")) n->accent = *folder_.path == 'D';
    }

    void select(int i)
    {
        hal_->folder(&folder_);
        if (!folder_.count) return;
        selected_ = i < 0 ? 0 : i >= folder_.count ? folder_.count - 1 : i;
        if (selected_ < top_) top_ = selected_;
        if (selected_ >= top_ + shown_) top_ = selected_ - shown_ + 1;
    }

    void browse(hal_browse what) { hal_->browse(what, 0); }
    void open(int i) { hal_->browse(HAL_BROWSE_OPEN, static_cast<unsigned>(i)); }

    void pressed(const char *id) override
    {
        if (same(id, "c")) browse(HAL_BROWSE_C);
        else if (same(id, "d")) browse(HAL_BROWSE_D);
        else if (same(id, "up")) browse(HAL_BROWSE_UP);
        else if (same(id, "back")) top_ = top_ > shown_ ? top_ - shown_ : 0;
        else if (same(id, "more")) top_ += shown_;
    }

    int at(const Node &n, int y) const
    {
        const int row = y / entry_height;
        return row < n.box.h / entry_height && top_ + row < folder_.count ? top_ + row : -1;
    }

    // One click selects; a click on what is selected opens it.
    void canvas_click(const Node &n, int, int y) override
    {
        const int i = at(n, y);
        if (i >= 0 && i == selected_) open(i); else selected_ = i;
    }

    int canvas_hover(const Node &n, int, int y) override
    {
        over_ = at(n, y);
        return over_ + 1;
    }

    void canvas(const Graphics &g, const Node &n, bool) override
    {
        const Box b = n.box;
        shown_ = b.h / entry_height > 0 ? b.h / entry_height : 1;
        enable("more", top_ + shown_ < folder_.count); // the buttons under the list are drawn after it
        g.draw_rectangle(b, HAL_BORDER);
        const hal_align near = arabic_ ? HAL_RIGHT : HAL_LEFT, far = arabic_ ? HAL_LEFT : HAL_RIGHT;
        if (folder_.failed || !folder_.count)
            g.draw_string(folder_.failed ? pick("This drive has no mounted FAT32 volume.", "لا يوجد مجلد FAT32 مركّب على هذا القرص.")
                                         : pick("This folder is empty.", "هذا المجلد فارغ."),
                          {{b.x + 14, b.y + 6, b.w - 28, entry_height}}, near, HAL_MUTED);
        hal_entry e;
        for (int k = 0; k < shown_ && hal_->entry(static_cast<unsigned>(top_ + k), &e); ++k) {
            const Box row{{b.x + 1, b.y + k * entry_height + 1, b.w - 2, entry_height - 1}};
            const Box in{{row.x + 34, row.y, row.w - 48, row.h}};
            const Box name = arabic_ ? Box{{row.x + 14, in.y, in.w, in.h}} : in;
            g.set_clip(row);
            if (top_ + k == selected_) g.fill_rectangle(row, HAL_BORDER);
            else if (top_ + k == over_) g.fill_rectangle(row, HAL_PANEL);
            const Box mark{{arabic_ ? row.x + row.w - 24 : row.x + 14, row.y + 7, 10, 10}};
            if (e.folder) g.fill_rectangle(mark, HAL_ACCENT); else g.draw_rectangle(mark, HAL_BORDER_STRONG);
            char text[HAL_TEXT_CHARS];
            if (!e.folder) {
                char amount[number_chars];
                write_number(Number{e.size} * number_one, amount);
                copy(text, sizeof text, "\u2066");
                append(text, sizeof text, amount);
                append(text, sizeof text, " B\u2069");
                g.draw_string(text, name, far, HAL_MUTED);
            }
            copy(text, sizeof text, "\u2066");
            append(text, sizeof text, e.name);
            append(text, sizeof text, "\u2069");
            // A long name stops before the size.
            const Box room{{arabic_ ? name.x + 120 : name.x, name.y, name.w - 120, name.h}};
            g.set_clip(room);
            g.draw_string(text, room, near, HAL_TEXT);
            g.reset_clip();
        }
    }
};

View calculator_view, sheet_view, devices_view, memory_view, settings_view, files_view;
hal_row memory_rows[Rows::most], settings_rows[Rows::most];
constinit Calculator calculator(calculator_view);
constinit Sheet sheet(sheet_view);
constinit Devices devices(devices_view);
constinit Rows memory(memory_view, memory_rows, HAL_PAGE_MEMORY);
constinit Rows settings(settings_view, settings_rows, HAL_PAGE_SETTINGS);
constinit Files files(files_view);

void Sheet::now_fresh() { sheet.fresh_now(); }
void Sheet::now_open() { sheet.open_now(); }
void Sheet::now_save() { sheet.save_now(); }

App &app(ui_app which)
{
    switch (which) {
    case UI_CALCULATOR: return calculator;
    case UI_SHEET: return sheet;
    case UI_DEVICES: return devices;
    case UI_MEMORY: return memory;
    case UI_SETTINGS: return settings;
    case UI_VIEWER: return viewer_app();
    default: return files;
    }
}

} // namespace
} // namespace ui

int ui_start(const hal *h)
{
    static const char *const layouts[UI_APPS] = {layout_calculator, layout_sheet, layout_devices,
                                                 layout_memory, layout_settings, layout_files,
                                                 layout_viewer};
    for (int i = 0; i < UI_APPS; ++i)
        if (const char *wrong = ui::app(static_cast<ui_app>(i)).start(*h, layouts[i])) {
            h->log(wrong);
            return i + 1;
        }
    if (const char *wrong = ui::dialog.start(*h, layout_dialog)) {
        h->log(wrong);
        return UI_APPS + 1;
    }
    return 0;
}

const char *ui_title(ui_app which, int arabic)
{
    const ui::Node &w = ui::app(which).window();
    return arabic ? w.arabic : w.text;
}

void ui_size(ui_app which, int *w, int *h)
{
    *w = ui::app(which).window().width;
    *h = ui::app(which).window().height;
}

void ui_draw(ui_app which, hal_box area, int px, int py, int active, int arabic)
{
    ui::app(which).draw({area}, px, py, active != 0, arabic != 0);
}
void ui_click(ui_app which, hal_box area, int x, int y, int arabic) { ui::app(which).click({area}, x, y, arabic != 0); }
void ui_char(ui_app which, char c) { ui::app(which).type(c); }
int ui_command(ui_app which, ui_key key) { return ui::app(which).key(key); }
int ui_hover(ui_app which, hal_box area, int x, int y, int arabic) { return ui::app(which).hover({area}, x, y, arabic != 0); }
void ui_view(const char *path) { ui::viewer_open(path); }
int ui_unsaved(void) { return ui::sheet.unsaved(); }

void ui_ask(const ui_question *question, void (*yes)(void)) { ui::dialog.ask(*question, yes); }
int ui_asking(void) { return ui::dialog.open(); }

hal_box ui_question_box(int screen_w, int screen_h)
{
    const ui::Node &w = ui::dialog.window();
    return {(screen_w - w.width) / 2, (screen_h - w.height) / 3, w.width, w.height};
}

void ui_question_draw(hal_box area, int px, int py, int arabic)
{
    ui::dialog.panel({area});
    ui::dialog.draw({area}, px, py, true, arabic != 0);
}
void ui_question_click(hal_box area, int x, int y, int arabic) { ui::dialog.click({area}, x, y, arabic != 0); }
void ui_question_char(char c) { ui::dialog.type(c); }
void ui_question_command(ui_key key) { ui::dialog.key(key); }
int ui_question_hover(hal_box area, int x, int y, int arabic) { return ui::dialog.hover({area}, x, y, arabic != 0); }
