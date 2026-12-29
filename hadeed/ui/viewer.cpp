// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
//
// Everything a file says is untrusted: it is told apart by its bytes, decoded
// into buffers of a fixed size, and its text is made printable UTF-8 before
// anything draws it.
#include "viewer.hpp"
#include "number.hpp"

namespace ui {
namespace {

constexpr size_t file_capacity = 192 * 1024;
constexpr size_t text_capacity = 64 * 1024;
constexpr size_t picture_capacity = 512 * 384;
constexpr int line_capacity = 4096;
constexpr int line_height = 22, row_height = 26, margin = 10;
// A drawn line holds 128 characters; a direction isolate takes two.
constexpr int line_characters = 100;

struct Line { uint32_t at; uint16_t length; char style; };

// Outside the objects, so that they take no room in the kernel's file.
unsigned char file[file_capacity];
unsigned char entry_bytes[text_capacity];
char document[text_capacity]; // lines: a style byte, the text, '\n'
unsigned pixels[picture_capacity];
Line lines[line_capacity];
bool document_cut; // the document holds the first part of the text only

enum class Kind : uint8_t { nothing, message, picture, document, archive, entry };

bool continuation(unsigned char c) { return (c & 0xc0) == 0x80; }

// The bytes of the well-formed character at s, or 0.
int character(const unsigned char *s, size_t left)
{
    const unsigned char c = s[0];
    if (c < 0x80) return 1;
    const int n = c >= 0xc2 && c <= 0xdf ? 2 : (c & 0xf0) == 0xe0 ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
    if (!n || static_cast<size_t>(n) > left) return 0;
    for (int i = 1; i < n; ++i)
        if (!continuation(s[i])) return 0;
    if ((c == 0xe0 && s[1] < 0xa0) || (c == 0xed && s[1] > 0x9f) || (c == 0xf0 && s[1] < 0x90) ||
        (c == 0xf4 && s[1] > 0x8f))
        return 0;
    return n;
}

// The direction marks and isolates U+200E..U+202E and U+2066..U+2069: a name
// or a line may not reorder what is around it.
bool steers(const unsigned char *s, int n)
{
    return n == 3 && s[0] == 0xe2 &&
           ((s[1] == 0x80 && ((s[2] >= 0x8e && s[2] <= 0x8f) || (s[2] >= 0xaa && s[2] <= 0xae))) ||
            (s[1] == 0x81 && s[2] >= 0xa6 && s[2] <= 0xa9));
}

// Appends the bytes as printable UTF-8: '?' for what is not a character,
// nothing for controls and direction marks. The new length.
size_t printable(char *out, size_t used, size_t capacity, const unsigned char *s, size_t size)
{
    for (size_t i = 0; i < size;) {
        const int n = character(s + i, size - i);
        const unsigned char c = s[i];
        if (!n) {
            if (used + 1 < capacity) out[used++] = '?';
            ++i;
            continue;
        }
        if (c == '\t') { if (used + 1 < capacity) out[used++] = ' '; }
        else if (c >= 0x20 && c != 0x7f && !steers(s + i, n)) {
            if (used + static_cast<size_t>(n) >= capacity) { document_cut = true; break; }
            for (int k = 0; k < n; ++k) out[used++] = static_cast<char>(s[i + static_cast<size_t>(k)]);
        }
        i += static_cast<size_t>(n);
    }
    return used;
}

bool begins(const unsigned char *s, size_t size, const char *what)
{
    size_t i = 0;
    for (; what[i]; ++i) {
        if (i >= size) return false;
        const char c = static_cast<char>(s[i]);
        if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != what[i]) return false;
    }
    return true;
}

bool picture_magic(const unsigned char *s, size_t n)
{
    return (n > 8 && s[0] == 0x89 && s[1] == 'P' && s[2] == 'N' && s[3] == 'G') ||
           (n > 3 && s[0] == 0xff && s[1] == 0xd8 && s[2] == 0xff) ||
           (n > 6 && s[0] == 'G' && s[1] == 'I' && s[2] == 'F' && s[3] == '8') ||
           (n > 26 && s[0] == 'B' && s[1] == 'M');
}

bool html_start(const unsigned char *s, size_t n)
{
    if (n >= 3 && s[0] == 0xef && s[1] == 0xbb && s[2] == 0xbf) { s += 3; n -= 3; }
    while (n && (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t')) { ++s; --n; }
    return begins(s, n, "<!doctype html") || begins(s, n, "<html") || begins(s, n, "<head") ||
           begins(s, n, "<body") || begins(s, n, "<!--");
}

bool ends(const char *name, const char *suffix)
{
    const int n = length(name), k = length(suffix);
    if (n < k) return false;
    for (int i = 0; i < k; ++i) {
        const char c = name[n - k + i];
        if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != suffix[i]) return false;
    }
    return true;
}

class Viewer final : public App {
public:
    constexpr explicit Viewer(View &v) : App(v) {}

    void open(const char *path)
    {
        if (!hal_) return;
        kind_ = Kind::message;
        top_ = 0;
        selected_ = entries_ = 0;
        size_ = used_ = 0;
        name_[0] = '\0';
        append(name_, sizeof name_, "\u2066");
        const size_t at = printable(name_, 3, sizeof name_ - 3,
                                    reinterpret_cast<const unsigned char *>(path),
                                    static_cast<size_t>(length(path)));
        name_[at] = '\0';
        append(name_, sizeof name_, "\u2069");
        const hal_file got = hal_->read_file(path, file, sizeof file, &size_);
        if (got != HAL_FILE_OK) {
            size_ = 0;
            fail(got == HAL_FILE_MISSING ? "The file is not there." : got == HAL_FILE_TOO_LARGE
                     ? "The file is larger than 192 KiB." : "The file could not be read.",
                 got == HAL_FILE_MISSING ? "الملف غير موجود." : got == HAL_FILE_TOO_LARGE
                     ? "الملف أكبر من 192 KiB." : "تعذرت قراءة الملف.");
            return;
        }
        if (size_ >= 4 && file[0] == 'P' && file[1] == 'K' && (file[2] == 3 || file[2] == 5)) {
            open_archive();
        } else if (picture_magic(file, size_)) {
            open_picture();
        } else if (html_start(file, size_) || ends(path, ".htm") || ends(path, ".html")) {
            const long n = hal_->html_text(file, size_, reinterpret_cast<char *>(entry_bytes), sizeof entry_bytes);
            if (n < 0) { fail("This document is damaged or too complex to show.", "هذا المستند تالف أو أعقد من أن يُعرض."); return; }
            take_lines(static_cast<size_t>(n));
            kind_ = Kind::document;
            hal_->log("viewer document");
        } else {
            show_text(file, size_, false);
            if (kind_ == Kind::entry) kind_ = Kind::document;
        }
        wrapped_ = -1;
    }

    void type(char c) override
    {
        if (c == '\n' && kind_ == Kind::archive) open_entry(selected_);
        else if (c == '\b' && kind_ == Kind::entry) contents();
    }

    bool key(ui_key k) override
    {
        const int last = rows() - 1;
        int step = 0;
        switch (k) {
        case UI_KEY_UP: step = -1; break;
        case UI_KEY_DOWN: step = 1; break;
        case UI_KEY_PAGE_UP: step = -shown_; break;
        case UI_KEY_PAGE_DOWN: step = shown_; break;
        case UI_KEY_HOME: step = -line_capacity; break;
        case UI_KEY_END: step = line_capacity; break;
        case UI_KEY_ESCAPE:
            if (kind_ != Kind::entry) return false;
            contents();
            return true;
        default: return false;
        }
        if (kind_ == Kind::archive && last >= 0) {
            selected_ = clamp(selected_ + step, last);
            if (selected_ < top_) top_ = selected_;
            if (selected_ >= top_ + shown_) top_ = selected_ - shown_ + 1;
        } else {
            scroll(step);
        }
        return true;
    }

private:
    Kind kind_ = Kind::nothing;
    size_t size_ = 0, used_ = 0;
    int top_ = 0, shown_ = 1, selected_ = 0, entries_ = 0, over_ = -1;
    int count_ = 0, wrapped_ = -1, width_ = 0, height_ = 0;
    bool lines_cut_ = false;
    const char *message_ = nullptr, *message_ar_ = nullptr;
    char name_[HAL_TEXT_CHARS] = {}, entry_name_[HAL_TEXT_CHARS] = {}, info_[HAL_TEXT_CHARS] = {};

    static int clamp(int value, int last) { return value < 0 ? 0 : value > last ? last : value; }
    bool is_text() const { return kind_ == Kind::document || kind_ == Kind::entry; }
    int rows() const { return kind_ == Kind::archive ? entries_ : is_text() ? count_ : 0; }

    void scroll(int step)
    {
        const int last = rows() - shown_;
        top_ = clamp(top_ + step, last > 0 ? last : 0);
    }

    void fail(const char *english, const char *arabic)
    {
        kind_ = Kind::message;
        message_ = english;
        message_ar_ = arabic;
        hal_->log("viewer refused");
    }

    void open_picture()
    {
        const int result = hal_->decode_image(file, size_, pixels, picture_capacity, &width_, &height_);
        if (result == -2) fail("The picture is larger than 512 x 384.", "الصورة أكبر من 512 × 384.");
        else if (result == -3) fail("There is not enough memory for this picture.", "لا توجد ذاكرة كافية لهذه الصورة.");
        else if (result || width_ <= 0 || height_ <= 0) fail("The picture is damaged.", "الصورة تالفة.");
        else { kind_ = Kind::picture; hal_->log("viewer picture"); }
    }

    void open_archive()
    {
        const int count = hal_->zip_entry(file, size_, 0, nullptr);
        if (count < 0) { fail("The archive is damaged.", "الأرشيف تالف."); return; }
        entries_ = count;
        kind_ = Kind::archive;
        hal_->log("viewer archive");
    }

    void contents()
    {
        kind_ = Kind::archive;
        top_ = clamp(selected_ - shown_ + 1, entries_ > 0 ? entries_ - 1 : 0);
    }

    // The decoder's lines from entry_bytes, their text made printable: a page
    // may hold direction marks and bytes that are no character.
    void take_lines(size_t size)
    {
        size_t out = 0, at = 0;
        document_cut = false;
        while (at < size && out + 3 < sizeof document) {
            size_t end = at + 1;
            while (end < size && entry_bytes[end] != '\n') ++end;
            document[out++] = static_cast<char>(entry_bytes[at]);
            out = printable(document, out, sizeof document - 1, entry_bytes + at + 1, end - at - 1);
            document[out++] = '\n';
            at = end + 1;
        }
        // The decoder leaves out what its own buffer cannot hold.
        document_cut |= at < size || size + 3 > sizeof entry_bytes;
        used_ = out;
    }

    // Plain text, or for XML the words between its tags, one line for every
    // paragraph, row or shared string.
    void show_text(const unsigned char *s, size_t size, bool xml)
    {
        for (size_t i = 0; i < size; ++i)
            if (!s[i]) { fail("This is not text.", "هذا ليس نصًا."); return; }
        size_t out = 0, start = 0;
        document_cut = false;
        bool open = false;
        const auto end_line = [&] {
            if (open) document[out++] = '\n';
            open = false;
        };
        const auto run = [&](size_t from, size_t to) {
            if (from >= to) return;
            if (out + 3 >= sizeof document) { document_cut = true; return; }
            if (!open) { document[out++] = 'p'; open = true; }
            out = printable(document, out, sizeof document - 1, s + from, to - from);
        };
        for (size_t i = 0; i < size; ++i) {
            const unsigned char c = s[i];
            if (xml && c == '<') {
                run(start, i);
                const unsigned char *const tag = s + i;
                const size_t left = size - i;
                size_t end = i;
                while (end < size && s[end] != '>') ++end;
                if (begins(tag, left, "</w:p>") || begins(tag, left, "</a:p>") || begins(tag, left, "</si>") ||
                    begins(tag, left, "</row>") || begins(tag, left, "</p>")) end_line();
                i = end;
                start = end + 1;
            } else if (xml && c == '&') {
                static const struct { const char *name; char is; } named[] = {
                    {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
                for (const auto &e : named)
                    if (begins(s + i, size - i, e.name)) {
                        run(start, i);
                        const unsigned char decoded = static_cast<unsigned char>(e.is);
                        if (out + 3 < sizeof document) {
                            if (!open) { document[out++] = 'p'; open = true; }
                            out = printable(document, out, sizeof document - 1, &decoded, 1);
                        }
                        i += static_cast<size_t>(length(e.name)) - 1;
                        start = i + 1;
                        break;
                    }
            } else if (c == '\n') {
                run(start, i);
                if (!open && !xml && out + 3 < sizeof document) { document[out++] = 'p'; open = true; }
                end_line();
                start = i + 1;
            }
        }
        if (start < size) run(start, size);
        end_line();
        used_ = out;
        kind_ = Kind::entry;
        wrapped_ = -1;
    }

    void open_entry(int i)
    {
        hal_zip_entry e;
        if (i < 0 || i >= entries_ || hal_->zip_entry(file, size_, static_cast<unsigned>(i), &e) < 0 ||
            e.folder)
            return;
        const size_t at = printable(entry_name_, 0, sizeof entry_name_ - 8,
                                    reinterpret_cast<const unsigned char *>(e.name),
                                    static_cast<size_t>(length(e.name)));
        entry_name_[at] = '\0';
        const long n = hal_->zip_read(file, size_, static_cast<unsigned>(i), entry_bytes, sizeof entry_bytes);
        selected_ = i;
        top_ = 0;
        if (n < 0) {
            fail("This entry is damaged, encrypted or larger than 64 KiB.",
                 "هذا العنصر تالف أو مشفّر أو أكبر من 64 KiB.");
            return;
        }
        show_text(entry_bytes, static_cast<size_t>(n), ends(e.name, ".xml") || ends(e.name, ".rels"));
    }

    // Cuts the document into lines that fit, at a space where there is one.
    void wrap(const Graphics &g, int width)
    {
        count_ = 0;
        lines_cut_ = false;
        wrapped_ = width;
        const unsigned char *const s = reinterpret_cast<const unsigned char *>(document);
        char word[512];
        size_t at = 0;
        while (at < used_ && count_ < line_capacity) {
            const char style = document[at++];
            size_t end = at;
            while (end < used_ && document[end] != '\n') ++end;
            do {
                size_t i = at, cut = at;
                int characters = 0, wide = 0;
                while (i < end && characters < line_characters) {
                    size_t next = i;
                    int in_word = 0;
                    // One word with the space after it, or a piece of a long one.
                    while (next < end && characters + in_word < line_characters && next - i < 120) {
                        const int n = character(s + next, end - next);
                        next += static_cast<size_t>(n ? n : 1);
                        ++in_word;
                        if (document[next - 1] == ' ') break;
                    }
                    size_t k = 0;
                    for (; i + k < next; ++k) word[k] = document[i + k];
                    word[k] = '\0';
                    const int w = g.measure_string(word);
                    if (wide + w > width && i > at) break;
                    wide += w;
                    characters += in_word;
                    i = cut = next;
                }
                if (cut == at && at < end) cut = end; // nothing measurable
                lines[count_++] = {static_cast<uint32_t>(at), static_cast<uint16_t>(cut - at), style};
                at = cut;
            } while (at < end && count_ < line_capacity);
            lines_cut_ = at < end;
            at = end + 1;
        }
        lines_cut_ |= at < used_;
        scroll(0);
    }

    void number(char *out, int size, unsigned long long n) const
    {
        char text[number_chars];
        write_number(Number{static_cast<int64_t>(n)} * number_one, text);
        append(out, size, "\u2066");
        append(out, size, text);
        append(out, size, "\u2069");
    }

    void describe()
    {
        info_[0] = '\0';
        if (kind_ == Kind::picture) {
            number(info_, sizeof info_, static_cast<unsigned long long>(width_));
            append(info_, sizeof info_, " × ");
            number(info_, sizeof info_, static_cast<unsigned long long>(height_));
        } else if (kind_ == Kind::archive) {
            number(info_, sizeof info_, static_cast<unsigned long long>(entries_));
            append(info_, sizeof info_, pick(" entries", " عنصر"));
        } else if (kind_ == Kind::entry) {
            append(info_, sizeof info_, "\u2066");
            append(info_, sizeof info_, entry_name_);
            append(info_, sizeof info_, "\u2069");
        } else if (kind_ == Kind::document) {
            number(info_, sizeof info_, static_cast<unsigned long long>(count_));
            append(info_, sizeof info_, pick(" lines", " سطر"));
            if (document_cut || lines_cut_) append(info_, sizeof info_, pick(", the rest does not fit", "، والباقي لا يتسع"));
        }
    }

    void refresh() override
    {
        describe();
        say("name", name_, name_);
        say("info", info_, info_);
        enable("list", kind_ == Kind::entry || (kind_ == Kind::message && entries_ > 0));
        enable("back", top_ > 0);
        enable("more", top_ + shown_ < rows());
    }

    void pressed(const char *id) override
    {
        if (same(id, "list")) contents();
        else if (same(id, "back")) scroll(-shown_);
        else if (same(id, "more")) scroll(shown_);
    }

    int at(const Node &n, int y) const
    {
        const int row = y / row_height;
        return kind_ == Kind::archive && row < n.box.h / row_height && top_ + row < entries_ ? top_ + row : -1;
    }

    // One click selects; a click on what is selected opens it.
    void canvas_click(const Node &n, int, int y) override
    {
        const int i = at(n, y);
        if (i < 0) return;
        if (i == selected_) open_entry(i); else selected_ = i;
    }

    int canvas_hover(const Node &n, int, int y) override
    {
        over_ = at(n, y);
        return over_ + 1;
    }

    void say_in(const Graphics &g, Box b, const char *s, hal_ink ink) const
    {
        g.draw_string(s, {{b.x + margin, b.y + 6, b.w - 2 * margin, line_height}},
                      arabic_ ? HAL_RIGHT : HAL_LEFT, ink);
    }

    void draw_picture(Box b) const
    {
        const int room_w = b.w - 2 * margin, room_h = b.h - 2 * margin;
        if (room_w <= 0 || room_h <= 0) return;
        int w = width_, h = height_;
        // Never larger than it is; smaller keeps its shape.
        if (w > room_w) { h = h * room_w / w; w = room_w; }
        if (h > room_h) { w = w * room_h / h; h = room_h; }
        if (w > 0 && h > 0)
            hal_->picture({b.x + (b.w - w) / 2, b.y + (b.h - h) / 2, w, h}, pixels, width_, height_);
    }

    void draw_lines(const Graphics &g, Box b)
    {
        if (wrapped_ != b.w - 2 * margin) wrap(g, b.w - 2 * margin);
        shown_ = (b.h - 8) / line_height > 0 ? (b.h - 8) / line_height : 1;
        scroll(0);
        describe(); // the line count is under the page and known only now
        if (!count_) say_in(g, b, pick("There is no text here.", "لا يوجد نص هنا."), HAL_MUTED);
        char text[512];
        for (int k = 0; k < shown_ && top_ + k < count_; ++k) {
            const Line &line = lines[top_ + k];
            size_t used = 0;
            if (line.style == 'l' && (line.at == 0 || document[line.at - 1] == 'l')) {
                text[used++] = '-';
                text[used++] = ' ';
            }
            for (int i = 0; i < line.length && used + 1 < sizeof text; ++i)
                text[used++] = document[line.at + static_cast<uint32_t>(i)];
            text[used] = '\0';
            // Arabic text starts on the right, whatever the desktop speaks.
            bool right = false;
            for (size_t i = 0; i < used; ++i) {
                const unsigned char c = static_cast<unsigned char>(text[i]);
                if (c >= 0xd6 && c <= 0xdd) { right = true; break; }
                if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) break;
            }
            g.draw_string(text, {{b.x + margin, b.y + 4 + k * line_height, b.w - 2 * margin, line_height}},
                          right ? HAL_RIGHT : HAL_LEFT, line.style == 'h' ? HAL_ACCENT : HAL_TEXT);
        }
    }

    void draw_entries(const Graphics &g, Box b)
    {
        shown_ = b.h / row_height > 0 ? b.h / row_height : 1;
        const hal_align near = arabic_ ? HAL_RIGHT : HAL_LEFT, far = arabic_ ? HAL_LEFT : HAL_RIGHT;
        if (!entries_) say_in(g, b, pick("The archive is empty.", "الأرشيف فارغ."), HAL_MUTED);
        hal_zip_entry e;
        for (int k = 0; k < shown_ && top_ + k < entries_; ++k) {
            if (hal_->zip_entry(file, size_, static_cast<unsigned>(top_ + k), &e) < 0) break;
            const Box row{{b.x + 1, b.y + k * row_height + 1, b.w - 2, row_height - 1}};
            g.set_clip(row);
            if (top_ + k == selected_) g.fill_rectangle(row, HAL_BORDER);
            else if (top_ + k == over_) g.fill_rectangle(row, HAL_PANEL);
            const Box in{{row.x + margin, row.y, row.w - 2 * margin, row.h}};
            char text[HAL_TEXT_CHARS + 8];
            if (!e.folder) {
                text[0] = '\0';
                number(text, sizeof text, e.size);
                append(text, sizeof text, " B");
                g.draw_string(text, in, far, HAL_MUTED);
            }
            copy(text, sizeof text, "\u2066");
            const size_t end = printable(text, 3, sizeof text - 4,
                                         reinterpret_cast<const unsigned char *>(e.name),
                                         static_cast<size_t>(length(e.name)));
            text[end] = '\0';
            append(text, sizeof text, "\u2069");
            // A long name stops before the size.
            const Box room{{arabic_ ? in.x + 110 : in.x, in.y, in.w - 110, in.h}};
            g.set_clip(room);
            // One that does not fit shows its beginning in both directions.
            g.draw_string(text, room, g.measure_string(text) > room.w ? HAL_LEFT : near,
                          e.folder ? HAL_MUTED : HAL_TEXT);
            g.reset_clip();
        }
    }

    void canvas(const Graphics &g, const Node &n, bool) override
    {
        const Box b = n.box;
        g.draw_rectangle(b, HAL_BORDER);
        g.set_clip(b.inset(1));
        if (kind_ == Kind::nothing)
            say_in(g, b, pick("Open a picture, document or archive from Files.",
                              "افتح صورة أو مستندًا أو أرشيفًا من الملفات."), HAL_MUTED);
        else if (kind_ == Kind::message) say_in(g, b, pick(message_, message_ar_), HAL_TEXT);
        else if (kind_ == Kind::picture) draw_picture(b.inset(1));
        g.reset_clip();
        if (is_text()) {
            g.set_clip(b.inset(1));
            draw_lines(g, b);
            g.reset_clip();
        } else if (kind_ == Kind::archive) {
            draw_entries(g, b);
        }
        // The buttons under the page are drawn after it.
        enable("more", top_ + shown_ < rows());
    }
};

View viewer_view;
Viewer viewer(viewer_view);

} // namespace

App &viewer_app() { return viewer; }
void viewer_open(const char *path) { viewer.open(path); }

} // namespace ui
