// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
//
// Windowless controls in the manner of DirectUI: one window, one tree of
// nodes read from XML, no operating system object behind any of them.
// Nothing is allocated; a view has room for a fixed number of nodes.
//
//   <window title="Sheet" title-ar="جدول" width="720" height="440">
//     <column pad="8" gap="6"> <row> <grid columns="4">   containers
//     <label> <button> <edit> <canvas> <space/>           controls
//
// Every element takes id, width, height and grow; labels and buttons take
// text and text-ar, ink (text, muted, accent) and align; a button takes
// style="accent". dir="ltr" keeps a container unmirrored in Arabic.
#pragma once
#include "hal.h"
#include "ui.h"
#include <stdint.h>

namespace ui {

bool same(const char *a, const char *b);
int length(const char *s);
// Copies at most size - 1 bytes, never half a UTF-8 character. The length.
int copy(char *out, int size, const char *s);
int append(char *out, int size, const char *s);

struct Box : hal_box {
    bool has(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    Box inset(int d) const { return {{x + d, y + d, w - 2 * d, h - 2 * d}}; }
};

// Drawing in the manner of GDI+: shapes, lines and strings through the HAL.
class Graphics {
public:
    explicit Graphics(const hal &h) : hal_(h) {}
    void fill_rectangle(Box b, hal_ink ink) const { if (b.w > 0 && b.h > 0) hal_.fill(b, ink); }
    void draw_rectangle(Box b, hal_ink ink) const;
    void draw_string(const char *s, Box b, hal_align align, hal_ink ink, hal_font font = HAL_FONT_UI) const;
    int measure_string(const char *s, hal_font font = HAL_FONT_UI) const { return hal_.text_width(font, s); }
    void set_clip(const Box &b) const { hal_.clip(&b); }
    void reset_clip() const { hal_.clip(nullptr); }
private:
    const hal &hal_;
};

// One line of text with a caret, for ASCII typing over UTF-8 content.
class TextField {
public:
    static constexpr int capacity = 64;
    const char *text() const { return text_; }
    int caret() const { return caret_; }
    void set(const char *s) { length_ = caret_ = copy(text_, capacity, s); }
    bool insert(char c);
    void backspace();
    void erase();
    void move(int step); // -1 or 1 character
    void home() { caret_ = 0; }
    void end() { caret_ = length_; }
private:
    char text_[capacity] = {};
    int length_ = 0, caret_ = 0;
};

enum class Type : uint8_t { window, column, row, grid, label, button, edit, canvas, space };

// No member initializers: a view that was not loaded yet is all zero and
// takes no room in the kernel's file. View::load fills every node.
struct Node {
    Type type;
    int16_t child, next; // -1: none
    int16_t width, height, grow, pad, gap, columns;
    hal_ink ink;
    hal_align align;
    bool accent, fixed_direction, disabled, focus;
    const char *id, *text, *arabic;
    Box box;
};

class View {
public:
    static constexpr int max_nodes = 48, max_depth = 8, text_bytes = 2048;

    // Reads a layout. nullptr, or what is wrong with it.
    const char *load(const char *xml);
    void arrange(const Graphics &g, Box area, bool arabic);
    const Node &root() const { return nodes_[0]; }
    int count() const { return count_; }
    const Node &node(int i) const { return nodes_[i]; }
    Node *find(const char *id);
    // The button, edit or canvas at a point, or -1. A button that is disabled
    // or has no text is not there.
    int hit(int x, int y) const;

private:
    Node nodes_[max_nodes];
    char text_[text_bytes];
    int count_, used_;

    int preferred_height(const Graphics &g, int i) const;
    int preferred_width(const Graphics &g, int i, bool arabic) const;
    void place(const Graphics &g, int i, Box b, bool arabic, bool mirrored);
};

// An application: its view and what it does. Subclasses are constant
// initialized, because the kernel runs no constructors at start.
class App {
public:
    const char *start(const hal &h, const char *xml);
    void draw(Box area, int px, int py, bool active, bool arabic);
    void click(Box area, int x, int y, bool arabic);
    int hover(Box area, int x, int y, bool arabic);
    const Node &window() const { return view_.root(); }
    virtual void type(char c) = 0;
    virtual bool key(ui_key key) = 0;

protected:
    // The view is a separate object: this one holds pointers and is stored
    // in the kernel's file.
    constexpr explicit App(View &view) : view_(view) {}
    View &view_;
    const hal *hal_ = nullptr;
    bool arabic_ = false;

    void enable(const char *id, bool on) { if (Node *n = view_.find(id)) n->disabled = !on; }
    void say(const char *id, const char *english, const char *arabic);
    const char *pick(const char *english, const char *arabic) const { return arabic_ ? arabic : english; }
    virtual void ready() {}
    // Before every layout: brings the nodes in line with the machine.
    virtual void refresh() {}
    virtual void pressed(const char *id) = 0;
    virtual void canvas(const Graphics &, const Node &, bool) {}
    virtual void canvas_click(const Node &, int, int) {}
    virtual int canvas_hover(const Node &, int, int) { return 0; }
    virtual const TextField *field(const char *) const { return nullptr; }
    virtual bool focused(const char *) const { return false; }

private:
    void arrange(const Graphics &g, Box area, bool arabic);
    void draw_field(const Graphics &g, const Node &n, bool active);
};

} // namespace ui
