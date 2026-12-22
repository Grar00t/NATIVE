// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
#include "view.hpp"

namespace ui {
namespace {

constexpr int label_height = 24, control_height = 32, text_inset = 10, baseline_drop = 5;

bool space(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }
bool name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}
bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xc0U) == 0x80U; }

constexpr struct { const char *name; Type type; bool holds; } elements[] = {
    {"window", Type::window, true}, {"column", Type::column, true}, {"row", Type::row, true},
    {"grid", Type::grid, true}, {"label", Type::label, false}, {"button", Type::button, false},
    {"edit", Type::edit, false}, {"canvas", Type::canvas, false}, {"space", Type::space, false}};

// The part of XML the layouts use: elements, attributes, comments and the
// five named entities. Anything else is an error, not a guess.
class Reader {
public:
    explicit Reader(const char *s) : at_(s) {}
    const char *at_;

    bool take(const char *word)
    {
        int n = 0;
        while (word[n] && at_[n] == word[n]) ++n;
        if (word[n]) return false;
        at_ += n;
        return true;
    }
    void blank() { while (space(*at_)) ++at_; }
    bool skip_comments()
    {
        for (blank(); take("<!--"); blank()) {
            while (*at_ && !take("-->")) ++at_;
            if (!*at_) return false;
        }
        return true;
    }
    template <int N> bool name(char (&out)[N])
    {
        int n = 0;
        while (name_char(*at_)) {
            if (n + 1 >= N) return false;
            out[n++] = *at_++;
        }
        out[n] = '\0';
        return n > 0;
    }
};

bool number(const char *s, int16_t &out)
{
    int v = 0;
    if (!*s) return false;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return false;
        v = v * 10 + *s - '0';
        if (v > 4096) return false;
    }
    out = static_cast<int16_t>(v);
    return true;
}

} // namespace

bool same(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

int length(const char *s)
{
    int n = 0;
    while (s[n]) ++n;
    return n;
}

int copy(char *out, int size, const char *s)
{
    int n = 0;
    while (s[n] && n + 1 < size) { out[n] = s[n]; ++n; }
    if (s[n]) while (n && continuation(s[n])) --n;
    out[n] = '\0';
    return n;
}

int append(char *out, int size, const char *s)
{
    const int n = length(out);
    return n + copy(out + n, size - n, s);
}

// ---- drawing

void Graphics::draw_rectangle(Box b, hal_ink ink) const
{
    fill_rectangle({{b.x, b.y, b.w, 1}}, ink);
    fill_rectangle({{b.x, b.y + b.h - 1, b.w, 1}}, ink);
    fill_rectangle({{b.x, b.y, 1, b.h}}, ink);
    fill_rectangle({{b.x + b.w - 1, b.y, 1, b.h}}, ink);
}

void Graphics::draw_string(const char *s, Box b, hal_align align, hal_ink ink, hal_font font) const
{
    if (!*s) return;
    const int x = align == HAL_LEFT ? b.x : align == HAL_RIGHT ? b.x + b.w : b.x + b.w / 2;
    hal_.text(font, x, b.y + b.h / 2 + baseline_drop, align, s, ink);
}

// ---- the text field

bool TextField::insert(char c)
{
    if (c < ' ' || c > '~' || length_ + 1 >= capacity) return false;
    for (int i = length_; i >= caret_; --i) text_[i + 1] = text_[i];
    text_[caret_++] = c;
    ++length_;
    return true;
}

void TextField::move(int step)
{
    if (step < 0 && caret_) do --caret_; while (caret_ && continuation(text_[caret_]));
    if (step > 0 && caret_ < length_) do ++caret_; while (continuation(text_[caret_]));
}

void TextField::backspace()
{
    if (!caret_) return;
    move(-1);
    erase();
}

void TextField::erase()
{
    const int from = caret_;
    move(1);
    const int n = caret_ - from;
    caret_ = from;
    for (int i = from; i + n <= length_; ++i) text_[i] = text_[i + n];
    length_ -= n;
}

// ---- XML to nodes

const char *View::load(const char *xml)
{
    count_ = used_ = 0;
    Reader in(xml);
    int open[max_depth], last[max_depth];
    int depth = 0;
    if (in.take("<?xml")) {
        while (*in.at_ && !in.take("?>")) ++in.at_;
    }
    for (;;) {
        if (!in.skip_comments()) return "a comment is not closed";
        if (!*in.at_) break;
        char element[16];
        if (in.take("</")) {
            if (!depth) return "a closing tag without an element";
            const char *want = "";
            for (const auto &e : elements) if (e.type == nodes_[open[depth - 1]].type) want = e.name;
            if (!in.name(element) || !same(element, want)) return "a closing tag does not match";
            in.blank();
            if (!in.take(">")) return "a closing tag is not closed";
            --depth;
            continue;
        }
        if (!in.take("<")) return "text outside an attribute";
        if (!in.name(element)) return "an element without a name";
        if (count_ == max_nodes) return "too many elements";
        const auto *kind = &elements[0];
        kind = nullptr;
        for (const auto &e : elements) if (same(e.name, element)) kind = &e;
        if (!kind) return "an unknown element";
        if ((kind->type == Type::window) != (count_ == 0)) return "one window, on the outside";
        if (count_ && !depth) return "an element after the window";
        const int me = count_++;
        Node &n = nodes_[me] = Node{};
        n.type = kind->type;
        n.child = n.next = -1;
        n.columns = 1;
        n.ink = HAL_TEXT;
        n.id = n.text = n.arabic = "";
        if (depth) {
            (last[depth - 1] < 0 ? nodes_[open[depth - 1]].child : nodes_[last[depth - 1]].next) = static_cast<int16_t>(me);
            last[depth - 1] = me;
        }
        for (;;) {
            char attribute[16];
            in.blank();
            if (in.take("/>")) break;
            if (in.take(">")) {
                if (!kind->holds) return "this element holds no others";
                if (depth == max_depth) return "too deep";
                open[depth] = me;
                last[depth++] = -1;
                break;
            }
            if (!in.name(attribute)) return "an attribute without a name";
            in.blank();
            if (!in.take("=")) return "an attribute without a value";
            in.blank();
            if (!in.take("\"")) return "a value without quotes";
            const char *const value = text_ + used_;
            while (*in.at_ != '"') {
                char c = *in.at_;
                if (!c || c == '<') return "a value is not closed";
                if (c == '&') {
                    if (in.take("&amp;")) c = '&';
                    else if (in.take("&lt;")) c = '<';
                    else if (in.take("&gt;")) c = '>';
                    else if (in.take("&quot;")) c = '"';
                    else if (in.take("&apos;")) c = '\'';
                    else return "an unknown entity";
                } else ++in.at_;
                if (used_ + 1 >= text_bytes) return "too much text";
                text_[used_++] = c;
            }
            ++in.at_;
            if (used_ + 1 >= text_bytes) return "too much text";
            text_[used_++] = '\0';
            bool good = true;
            if (same(attribute, "id")) n.id = value;
            else if (same(attribute, "text") || same(attribute, "title")) n.text = value;
            else if (same(attribute, "text-ar") || same(attribute, "title-ar")) n.arabic = value;
            else if (same(attribute, "width")) good = number(value, n.width);
            else if (same(attribute, "height")) good = number(value, n.height);
            else if (same(attribute, "grow")) good = number(value, n.grow);
            else if (same(attribute, "pad")) good = number(value, n.pad);
            else if (same(attribute, "gap")) good = number(value, n.gap);
            else if (same(attribute, "columns")) good = number(value, n.columns) && n.columns > 0;
            else if (same(attribute, "style")) good = n.accent = same(value, "accent");
            else if (same(attribute, "dir")) good = n.fixed_direction = same(value, "ltr");
            else if (same(attribute, "ink")) {
                if (same(value, "muted")) n.ink = HAL_MUTED;
                else if (same(value, "accent")) n.ink = HAL_ACCENT;
                else good = same(value, "text");
            } else if (same(attribute, "align")) {
                if (same(value, "center")) n.align = HAL_CENTER;
                else if (same(value, "end")) n.align = HAL_RIGHT;
                else good = same(value, "start");
            } else return "an unknown attribute";
            if (!good) return "a value that is not allowed";
        }
    }
    if (depth) return "an element is not closed";
    if (!count_ || !nodes_[0].width || !nodes_[0].height) return "a window with a width and a height";
    return nullptr;
}

Node *View::find(const char *id)
{
    for (int i = 0; i < count_; ++i) if (same(nodes_[i].id, id)) return &nodes_[i];
    return nullptr;
}

int View::hit(int x, int y) const
{
    for (int i = 0; i < count_; ++i) {
        const Type t = nodes_[i].type;
        if (t == Type::button && (nodes_[i].disabled || !*nodes_[i].text)) continue;
        if ((t == Type::button || t == Type::edit || t == Type::canvas) && nodes_[i].box.has(x, y)) return i;
    }
    return -1;
}

// ---- layout

int View::preferred_height(const Graphics &g, int i) const
{
    const Node &n = nodes_[i];
    if (n.height) return n.height;
    int total = 0, most = 0, children = 0;
    for (int c = n.child; c >= 0; c = nodes_[c].next, ++children) {
        const int h = preferred_height(g, c);
        total += h;
        if (h > most) most = h;
    }
    switch (n.type) {
    case Type::label: return label_height;
    case Type::button: case Type::edit: return control_height;
    case Type::canvas: case Type::space: return 0;
    case Type::row: return most + 2 * n.pad;
    case Type::grid: {
        const int rows = (children + n.columns - 1) / n.columns;
        return rows * most + (rows ? rows - 1 : 0) * n.gap + 2 * n.pad;
    }
    default: return total + (children ? children - 1 : 0) * n.gap + 2 * n.pad;
    }
}

int View::preferred_width(const Graphics &g, int i, bool arabic) const
{
    const Node &n = nodes_[i];
    if (n.width) return n.width;
    if (n.type != Type::label && n.type != Type::button) return 0;
    return g.measure_string(arabic && *n.arabic ? n.arabic : n.text) + (n.type == Type::button ? 2 * text_inset : 0);
}

void View::place(const Graphics &g, int i, Box b, bool arabic, bool mirrored)
{
    Node &n = nodes_[i];
    n.box = b;
    if (n.child < 0) return;
    if (n.fixed_direction) mirrored = false;
    if (n.type == Type::window) { // its one container fills it
        for (int c = n.child; c >= 0; c = nodes_[c].next) place(g, c, b, arabic, mirrored);
        return;
    }
    const Box in = b.inset(n.pad);
    int children = 0, grow = 0, used = 0;
    const bool across = n.type == Type::row;
    for (int c = n.child; c >= 0; c = nodes_[c].next, ++children) {
        grow += nodes_[c].grow;
        if (!nodes_[c].grow) used += across ? preferred_width(g, c, arabic) : preferred_height(g, c);
    }
    if (n.type == Type::grid) {
        const int rows = (children + n.columns - 1) / n.columns, w = (in.w - (n.columns - 1) * n.gap) / n.columns,
                  h = (in.h - (rows - 1) * n.gap) / rows;
        int k = 0;
        for (int c = n.child; c >= 0; c = nodes_[c].next, ++k) {
            const int column = mirrored ? n.columns - 1 - k % n.columns : k % n.columns;
            place(g, c, {{in.x + column * (w + n.gap), in.y + k / n.columns * (h + n.gap), w, h}}, arabic, mirrored);
        }
        return;
    }
    int spare = (across ? in.w : in.h) - used - (children - 1) * n.gap, at = 0;
    if (spare < 0) spare = 0;
    for (int c = n.child; c >= 0; c = nodes_[c].next) {
        int size = across ? preferred_width(g, c, arabic) : preferred_height(g, c);
        if (nodes_[c].grow) {
            size = spare * nodes_[c].grow / grow; // the last one takes what rounding left
            spare -= size;
            grow -= nodes_[c].grow;
        }
        place(g, c, across ? Box{{mirrored ? in.x + in.w - at - size : in.x + at, in.y, size, in.h}}
                           : Box{{in.x, in.y + at, in.w, size}}, arabic, mirrored);
        at += size + n.gap;
    }
}

void View::arrange(const Graphics &g, Box area, bool arabic) { if (count_) place(g, 0, area, arabic, arabic); }

// ---- the application

const char *App::start(const hal &h, const char *xml)
{
    hal_ = &h;
    if (const char *wrong = view_.load(xml)) return wrong;
    ready();
    return nullptr;
}

void App::say(const char *id, const char *english, const char *arabic)
{
    if (Node *n = view_.find(id)) { n->text = english; n->arabic = arabic; }
}

void App::draw_field(const Graphics &g, const Node &n, bool active)
{
    const TextField *f = field(n.id);
    const bool focus = active && focused(n.id);
    g.fill_rectangle(n.box, HAL_PANEL);
    g.draw_rectangle(n.box, focus ? HAL_ACCENT : HAL_BORDER_STRONG);
    if (!f) return;
    char before[TextField::capacity];
    copy(before, f->caret() + 1, f->text());
    Box in = n.box.inset(1);
    in.x += text_inset - 1;
    in.w -= 2 * (text_inset - 1);
    const int caret = g.measure_string(before, HAL_FONT_MONO);
    const int shift = caret + 2 > in.w ? caret + 2 - in.w : 0;
    g.set_clip(in);
    g.draw_string(f->text(), {{in.x - shift, in.y, in.w, in.h}}, HAL_LEFT, HAL_TEXT, HAL_FONT_MONO);
    if (focus) g.fill_rectangle({{in.x - shift + caret, in.y + 6, 2, in.h - 12}}, HAL_TEXT);
    g.reset_clip();
}

void App::arrange(const Graphics &g, Box area, bool arabic)
{
    arabic_ = arabic;
    refresh();
    view_.arrange(g, area, arabic);
}

void App::draw(Box area, int px, int py, bool active, bool arabic)
{
    const Graphics g(*hal_);
    arrange(g, area, arabic);
    for (int i = 0; i < view_.count(); ++i) {
        const Node &n = view_.node(i);
        const char *const text = arabic && *n.arabic ? n.arabic : n.text;
        if (n.type == Type::label) {
            const hal_align align = n.align == HAL_CENTER ? HAL_CENTER
                                  : (n.align == HAL_RIGHT) != arabic ? HAL_RIGHT : HAL_LEFT;
            g.set_clip(n.box);
            g.draw_string(text, n.box, align, n.ink);
            g.reset_clip();
        } else if (n.type == Type::button) {
            if (!*n.text) continue;
            const bool over = !n.disabled && n.box.has(px, py);
            g.fill_rectangle(n.box, n.accent ? HAL_ACCENT : over ? HAL_BORDER : HAL_PANEL);
            g.draw_rectangle(n.box, n.accent && !over ? HAL_ACCENT : HAL_BORDER_STRONG);
            if (n.focus) g.draw_rectangle(n.box.inset(3), n.accent ? HAL_ACCENT_TEXT : HAL_ACCENT);
            g.draw_string(text, n.box, HAL_CENTER, n.accent ? HAL_ACCENT_TEXT : n.disabled ? HAL_MUTED : HAL_TEXT);
        } else if (n.type == Type::edit) draw_field(g, n, active);
        else if (n.type == Type::canvas) canvas(g, n, active);
    }
}

void App::click(Box area, int x, int y, bool arabic)
{
    arrange(Graphics(*hal_), area, arabic);
    const int i = view_.hit(x, y);
    if (i < 0) return;
    const Node &n = view_.node(i);
    if (n.type == Type::canvas) canvas_click(n, x - n.box.x, y - n.box.y);
    else pressed(n.id);
}

int App::hover(Box area, int x, int y, bool arabic)
{
    arrange(Graphics(*hal_), area, arabic);
    const int i = view_.hit(x, y);
    if (i < 0) return 0;
    const Node &n = view_.node(i);
    const int inside = n.type == Type::canvas ? canvas_hover(n, x - n.box.x, y - n.box.y) : 0;
    return n.type == Type::button ? i + 1 : inside ? View::max_nodes + inside : 0;
}

} // namespace ui
