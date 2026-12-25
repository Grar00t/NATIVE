// Copyright (c) 2026 Sulaiman Alshammari. MIT; see ../desktop/LICENSE.
//
// ui/ on the host: decimal arithmetic against 128-bit integers, formulas,
// recalculation, CSV, damaged XML, and the three applications through a HAL
// made of memory, drawn with the kernel's own fonts. With a folder as
// argument it writes the frames there.
#include "sheet_model.hpp"
#include "ui.h"
extern "C" {
#include "text.h"
#include "atlas.h"
}
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

static int failures;
#define CHECK(x) do { if (!(x)) { ++failures; std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

// ---- the HAL in memory
static constexpr int W = 800, H = 540;
static std::vector<unsigned> screen(W * H);
static hal_box clip{0, 0, W, H};
static bool dark;
static int missing, outside, devices = 9;
static std::map<std::string, std::string> disk;
static hal_file disk_fault = HAL_FILE_OK;
static std::string last_log;

static unsigned color(hal_ink ink)
{
    static const unsigned light[] = {0xffffff, 0xf2f3f5, 0xd9dce1, 0x8a919e, 0x14161a, 0x5b6270, 0xc8281e, 0xffffff};
    static const unsigned night[] = {0x1c1f26, 0x262a33, 0x343a46, 0x7b8496, 0xe9ebef, 0xa3aab8, 0xe07a3a, 0x14161a};
    return (dark ? night : light)[ink];
}
static void pixel(int x, int y, unsigned c, unsigned a)
{
    if (x < clip.x || y < clip.y || x >= clip.x + clip.w || y >= clip.y + clip.h || x < 0 || y < 0 || x >= W || y >= H) return;
    unsigned &p = screen[y * W + x], out = 0;
    for (int s = 0; s < 24; s += 8) out |= ((c >> s & 255) * a + (p >> s & 255) * (255 - a)) / 255 << s;
    p = out;
}
static void fill(hal_box b, hal_ink ink)
{
    if (b.x < 0 || b.y < 0 || b.x + b.w > W || b.y + b.h > H) ++outside;
    for (int y = b.y; y < b.y + b.h; ++y) for (int x = b.x; x < b.x + b.w; ++x) pixel(x, y, color(ink), 255);
}
static void set_clip(const hal_box *b) { clip = b ? *b : hal_box{0, 0, W, H}; }
static const text_face *face(hal_font f) { return f == HAL_FONT_UI ? &face_ui : &face_mono; }
static int width(hal_font f, const char *s)
{
    static text_line line;
    CHECK(!text_layout(face(f), s, TEXT_AUTO, &line));
    return line.width;
}
static void plot(void *c, int x, int y, unsigned a) { pixel(x, y, *static_cast<unsigned *>(c), a); }
static std::string drawn; // every string drawn since a test cleared it
static void text(hal_font f, int x, int baseline, hal_align align, const char *s, hal_ink ink)
{
    static text_line line;
    CHECK(!text_layout(face(f), s, TEXT_AUTO, &line));
    drawn += s;
    drawn += '\n';
    if (line.missing) { ++missing; std::fprintf(stderr, "no glyph: %s\n", s); }
    unsigned c = color(ink);
    text_render(face(f), &line, align == HAL_LEFT ? x : align == HAL_RIGHT ? x - line.width : x - line.width / 2, baseline, plot, &c);
}
static hal_file read_file(const char *path, void *out, size_t cap, size_t *size)
{
    if (disk_fault != HAL_FILE_OK) return disk_fault;
    const auto f = disk.find(path);
    if (f == disk.end()) return HAL_FILE_MISSING;
    if (f->second.size() > cap) return HAL_FILE_TOO_LARGE;
    std::memcpy(out, f->second.data(), *size = f->second.size());
    return HAL_FILE_OK;
}
static hal_file write_file(const char *path, const void *bytes, size_t size)
{
    if (disk_fault == HAL_FILE_OK) disk[path].assign(static_cast<const char *>(bytes), size);
    return disk_fault;
}
static int device(unsigned i, hal_device *out)
{
    if (i >= static_cast<unsigned>(devices)) return 0;
    std::snprintf(out->kind, sizeof out->kind, "Kind %u", i);
    std::snprintf(out->detail, sizeof out->detail, "device number %u of the test", i);
    out->working = i % 3 != 1;
    return 1;
}
static void log_line(const char *s) { last_log = s; }
static unsigned now_ms = 5000, pressed_row = 99;
static int row(hal_page page, unsigned i, int arabic, hal_row *out)
{
    if (i >= (page == HAL_PAGE_MEMORY ? 4U : 8U)) return 0;
    out->name = arabic ? "الشبكة اللاسلكية" : "Usable pages";
    out->button = page == HAL_PAGE_SETTINGS && i % 2 == 0 ? (arabic ? "تبديل" : "Switch") : nullptr;
    out->muted = i == 3;
    std::snprintf(out->value, sizeof out->value, "\u2066%u MiB\u2069", i * 100);
    return 1;
}
static void press_row(hal_page, unsigned i) { pressed_row = i; }
static std::string folder_path = "D:\\";
static int entries = 45, opened = -1, last_browse = -1;
static void open_folder(hal_folder *out) { *out = {folder_path.c_str(), entries, 3, entries == 0, 0, 1}; }
static int entry(unsigned i, hal_entry *out)
{
    static char name[300];
    if (i >= static_cast<unsigned>(entries)) return 0;
    std::snprintf(name, sizeof name, i == 4 ? "A long name that goes on and on past the end of its row and over the size %u.TXT" : "FILE%u.TXT", i);
    *out = {name, i * 1234567U, i < 3};
    return 1;
}
static void browse(hal_browse what, unsigned i) { last_browse = what; opened = static_cast<int>(i); }
static unsigned milliseconds() { return now_ms; }
static int pictures_drawn, entry_reads;
static hal_box picture_box;
static void picture(hal_box b, const unsigned *p, int w, int h)
{
    ++pictures_drawn;
    picture_box = b;
    CHECK(w > 0 && h > 0 && p[0] == 0xff3264c8U);
    for (int y = b.y; y < b.y + b.h; ++y) for (int x = b.x; x < b.x + b.w; ++x) pixel(x, y, 0xc86432, 255);
}
static int decode_image(const void *bytes, size_t size, unsigned *out, size_t max, int *w, int *h)
{
    const std::string s(static_cast<const char *>(bytes), size);
    *w = *h = 0;
    if (s.find("HUGE") != std::string::npos) return -2;
    if (s.find("FULL") != std::string::npos) return -3;
    if (s.find("BAD") != std::string::npos) return -1;
    *w = 640; *h = 100;
    CHECK(static_cast<size_t>(*w) * *h <= max);
    for (int i = 0; i < *w * *h; ++i) out[i] = 0xff3264c8U;
    return 0;
}
static long html_text(const void *bytes, size_t size, char *out, size_t capacity)
{
    if (std::string(static_cast<const char *>(bytes), size).find("BAD") != std::string::npos) return -1;
    std::string lines = "hA heading\nlfirst item\np\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7\n";
    lines += "p";
    for (int i = 0; i < 400; ++i) lines += "word ";
    lines += "\np" + std::string(700, 'x') + "\n";
    lines += "pbidi \xe2\x80\xae and \x01 control \xff bytes\n";
    CHECK(lines.size() <= capacity);
    std::memcpy(out, lines.data(), lines.size());
    return static_cast<long>(lines.size());
}
static const char *const zipped[][2] = {
    {"word/", ""},
    {"word/document.xml", "<w:document><w:p><w:t>Fish &amp; chips</w:t></w:p><w:p><w:t>second</w:t></w:p></w:document>"},
    {"notes.txt", "one\r\ntwo\n\nfour"},
    {"blob.bin", "BINARY"},
    {"\xe2\x80\xae\xff name that is very long, longer than the row can possibly be wide, and then some.txt", "x"}};
static int zip_entry(const void *, size_t, unsigned index, hal_zip_entry *out)
{
    if (out && index < 5) {
        std::snprintf(out->name, sizeof out->name, "%s", zipped[index][0]);
        out->size = static_cast<unsigned>(std::strlen(zipped[index][1]));
        out->folder = index == 0;
    }
    return 5;
}
static long zip_read(const void *, size_t, unsigned index, void *out, size_t capacity)
{
    ++entry_reads;
    if (index == 3) return -1;
    const size_t n = std::strlen(zipped[index][1]);
    CHECK(n <= capacity);
    std::memcpy(out, zipped[index][1], n);
    return static_cast<long>(n);
}
static const hal machine = {fill, set_clip, width, text, read_file, write_file, device,
                            row, press_row, open_folder, entry, browse, milliseconds, log_line,
                            picture, decode_image, html_text, zip_entry, zip_read};

static std::string folder;
static void shot(const char *name, ui_app app, int px = -1, int py = -1, int arabic = 0)
{
    int w, h;
    ui_size(app, &w, &h);
    std::fill(screen.begin(), screen.end(), color(HAL_SURFACE));
    outside = 0;
    ui_draw(app, {0, 0, w, h}, px, py, 1, arabic);
    CHECK(!outside && !missing);
    CHECK(clip.w == W);
    if (folder.empty()) return;
    std::FILE *f = std::fopen((folder + "/ui-" + name + ".ppm").c_str(), "wb");
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { const unsigned c = screen[y * W + x]; std::fputc(c >> 16 & 255, f); std::fputc(c >> 8 & 255, f); std::fputc(c & 255, f); }
    std::fclose(f);
}

// ---- helpers
static std::string show(const ui::Value &v)
{
    if (v.kind == ui::Value::fault) return ui::fault_text(v.why);
    if (v.kind != ui::Value::number) return v.kind == ui::Value::text ? "text" : "";
    char t[ui::number_chars];
    ui::write_number(v.amount, t);
    return t;
}
static bool gives(const char *formula, const char *want, const ui::Cells *cells = nullptr)
{
    const std::string got = show(ui::evaluate(formula, cells));
    if (got == want) return true;
    std::fprintf(stderr, "%s -> %s, not %s\n", formula, got.c_str(), want);
    return false;
}
static void keys(ui_app app, const char *s) { while (*s) ui_char(app, *s++); }
static void press(ui_app app, int x, int y, int arabic = 0) { int w, h; ui_size(app, &w, &h); ui_click(app, {0, 0, w, h}, x, y, arabic); }

int main(int argc, char **argv)
{
    if (argc > 1) folder = argv[1];
    std::mt19937_64 random(20261222);

    // multiply_divide against __int128.
    for (int i = 0; i < 2000000; ++i) {
        const auto pick = [&] { const ui::Number v = static_cast<ui::Number>(random()) >> random() % 64; return v == INT64_MIN ? v + 1 : v; };
        const ui::Number a = pick(), b = pick(), c = pick();
        ui::Number got = 0;
        const bool ok = ui::multiply_divide(a, b, c, got);
        if (!c) { CHECK(!ok); continue; }
        const __int128 p = static_cast<__int128>(a) * b, size = p < 0 ? -p : p, d = c < 0 ? -static_cast<__int128>(c) : c;
        __int128 want = (size + d / 2) / d;
        if ((p < 0) != (c < 0)) want = -want;
        const bool fits = want <= INT64_MAX && want >= -static_cast<__int128>(INT64_MAX);
        if (ok != fits || (ok && got != static_cast<ui::Number>(want))) { CHECK(!"multiply_divide"); break; }
    }
    // A number written out reads back the same.
    for (int i = 0; i < 200000; ++i) {
        const ui::Number v = static_cast<ui::Number>(random() >> (1 + random() % 62));
        char t[ui::number_chars];
        ui::write_number(v, t);
        const char *p = t;
        ui::Number back;
        if (!ui::read_number(p, back) || *p || back != v) { CHECK(!"number text"); break; }
    }

    CHECK(gives("1+2*3", "7") && gives("(1+2)*3", "9") && gives("0.1+0.2", "0.3") && gives("10/4", "2.5"));
    CHECK(gives("1/3", "0.333333") && gives("2/3", "0.666667") && gives("-2/3", "-0.666667") && gives("7--3", "10"));
    CHECK(gives("200*15%", "30") && gives("50%%", "0.005") && gives("-5%", "-0.05") && gives(" 4 - 6 ", "-2"));
    CHECK(gives("1/0", "#DIV/0!") && gives("1/(2-2)+foo", "#DIV/0!") && gives("9999999999999*10", "#NUM!"));
    CHECK(gives("9223372036854.775807+0.000001", "#NUM!") && gives("99999999999999999999", "#NUM!"));
    for (const char *s : {"", "1+", "*2", "(1", "1)", "1 2", "1..2", ".", "()", "SUM", "SUM(", "SUM()", "ROUND(1)", "A1:B2", "SUM(A1:)", "1,2"})
        CHECK(show(ui::evaluate(s, nullptr))[0] == '#');
    CHECK(gives("ROUND(2.345,2)", "2.35") && gives("ROUND(-2.5,0)", "-3") && gives("ABS(-4)", "4") && gives("round(1/3;9)", "0.333333"));
    CHECK(gives("SUM(1,2,3*4)", "15") && gives("MAX(1,-7,3)", "3") && gives("ROUND(1,0.5)", "#VALUE!") && gives("ROUND(1,-1)", "#VALUE!"));
    CHECK(gives("A1", "#NAME?") && gives("PRINT(1)", "#NAME?"));

    static ui::SheetModel::Storage storage;
    static ui::SheetModel m(storage);
    m.clear();
    const auto put = [&](const char *where, const char *s) { m.set(where[0] - 'A', std::atoi(where + 1) - 1, s); };
    const auto is = [&](const char *where, const char *want) {
        const std::string got = show(m.at(where[0] - 'A', std::atoi(where + 1) - 1));
        if (got != want) std::fprintf(stderr, "%s is %s, not %s\n", where, got.c_str(), want);
        return got == want;
    };
    put("A1", "10"); put("A2", "-2.5"); put("A3", "note"); put("B1", "=SUM(A1:A9)"); put("B2", "=B1*2+$");
    CHECK(is("A2", "-2.5") && is("A3", "text") && is("B1", "7.5") && is("B2", "#ERROR!"));
    put("B2", "=b1*2"); put("B3", "=A3+1"); put("B4", "=AVERAGE(A1:A3)"); put("B5", "=COUNT(A1:B4)"); put("B6", "=AVERAGE(D1:D9)");
    CHECK(is("B2", "15") && is("B3", "#VALUE!") && is("B4", "3.75") && is("B5", "#VALUE!") && is("B6", "#DIV/0!"));
    put("A1", "20"); CHECK(is("B2", "35"));
    put("C1", "=C2"); put("C2", "=C3+1"); put("C3", "=C1"); put("C4", "=C1+1"); put("C5", "=C5"); put("C6", "=1/0+C1");
    CHECK(is("C1", "#CYCLE!") && is("C3", "#CYCLE!") && is("C4", "#CYCLE!") && is("C5", "#CYCLE!") && is("C6", "#DIV/0!"));
    put("C3", "4"); CHECK(is("C1", "5") && is("C4", "6"));
    put("D1", "=Q1"); put("D2", "=A101"); put("D3", "=A0"); put("D4", "=1/C1");
    CHECK(is("D1", "#REF!") && is("D2", "#REF!") && is("D3", "#REF!") && is("D4", "0.2"));
    // The longest chain against the reading order.
    m.clear();
    for (int r = 0; r < 99; ++r) { char s[16]; std::snprintf(s, sizeof s, "=A%d+1", r + 2); for (int c = 0; c < 1; ++c) m.set(c, r, s); }
    m.set(0, 99, "1"); CHECK(is("A1", "100"));
    // A cell worked out later is never taken as 0 in the meantime.
    m.clear();
    put("A1", "=ROUND(1.26,A2-1)"); put("A2", "=1+1"); CHECK(is("A1", "1.3"));
    put("A1", "=B1+9000000000000+9000000000000"); put("B1", "=0-9000000000000"); CHECK(is("A1", "9000000000000"));
    // The most work a sheet can ask for: half a chain, half sums over it all.
    m.clear();
    std::string heavy;
    for (int i = 0; i < 1600; ++i) {
        const int next = i + 1;
        heavy += i < 799 ? "=" + std::string(1, static_cast<char>('A' + next % 16)) + std::to_string(next / 16 + 1)
                 : i == 799 ? "=1" : "\"=SUM(A1:P50,A1:P50,A1:P50,A1:P50,A1:P50,A1:P50,A1:P50)\"";
        heavy += i % 16 == 15 ? '\n' : ',';
    }
    const auto begun = std::chrono::steady_clock::now();
    CHECK(!m.read_csv(heavy.data(), static_cast<int>(heavy.size())) && is("A1", "1") && is("P100", "5600"));
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begun).count();
    std::printf("ui-test: the heaviest sheet took %lld ms\n", static_cast<long long>(took));
    CHECK(took < 3000);

    // CSV: what is written reads back, whatever the cells hold.
    static char bytes[ui::SheetModel::csv_bytes];
    for (int round = 0; round < 300; ++round) {
        m.clear();
        std::map<std::pair<int, int>, std::string> want;
        for (int i = 0; i < 40; ++i) {
            const int c = random() % 16, r = random() % 100;
            std::string s;
            for (int k = random() % 20; k > 0; --k) s += "ab,\"= 1.;"[random() % 9];
            want[{c, r}] = s;
            m.set(c, r, s.c_str());
        }
        const int size = m.write_csv(bytes, sizeof bytes);
        CHECK(size > 0 && !m.read_csv(bytes, size));
        for (const auto &[at, s] : want) CHECK(s == m.text(at.first, at.second));
    }
    CHECK(m.write_csv(bytes, 5) == -1);
    const auto reads = [&](const std::string &s) { const char *w = m.read_csv(s.data(), static_cast<int>(s.size())); return std::string(w ? w : "ok"); };
    CHECK(reads("\xef\xbb\xbf" "1,\"a \"\"b\"\", c\"\r\n=A1*2,\xd8\xb3\n") == "ok" && !std::strcmp(m.text(1, 0), "a \"b\", c") && is("A2", "2"));
    CHECK(reads(std::string(15, ',') + "x") == "ok" && reads(std::string(16, ',') + "x") == "size" && reads(std::string(100, '\n')) == "ok");
    CHECK(reads(std::string(100, '\n') + "x") == "size" && reads(std::string(64, 'x')) == "cell" && reads("\"open") == "content" && reads(std::string("a\0b", 3)) == "content");
    CHECK(reads("") == "ok" && m.write_csv(bytes, sizeof bytes) == 0);

    // XML: errors are named, and no damaged file reads outside its buffers.
    static ui::View v;
    CHECK(!v.load("<window width='1'/>") == false && v.load("") && v.load("<row/>") && v.load("<window width=\"9\" height=\"9\"><row></window></row>"));
    CHECK(v.load("<window width=\"9\" height=\"9\"/><window/>") && v.load("<window width=\"9\" height=\"9\" colour=\"1\"/>") && v.load("<window width=\"9\" height=\"9\">x</window>"));
    CHECK(!v.load("<!-- a --><window width=\"9\" height=\"9\"><label text=\"&lt;&amp;&quot;\"/></window>") && !std::strcmp(v.node(1).text, "<&\""));
    std::string good;
    for (const char *file : {"ui/sheet.xml", "ui/calculator.xml", "ui/devices.xml"}) {
        std::FILE *f = std::fopen(file, "rb");
        CHECK(f);
        for (int c; f && (c = std::fgetc(f)) != EOF;) good += static_cast<char>(c);
        if (f) std::fclose(f);
        CHECK(!v.load(good.c_str()));
        for (int i = 0; i < 20000; ++i) {
            std::string bad = good;
            for (int k = 1 + random() % 4; k; --k) {
                const size_t at = random() % bad.size();
                if (random() % 3 == 0) bad.erase(at, random() % 30);
                else if (random() % 2) bad.insert(at, good.substr(random() % good.size(), random() % 40));
                else bad[at] = "<>/\"&= \0x"[random() % 9];
                if (bad.empty()) bad = "<";
            }
            const std::vector<char> exact(bad.c_str(), bad.c_str() + std::strlen(bad.c_str()) + 1); // for the address checker
            if (!v.load(exact.data())) v.arrange(ui::Graphics(machine), {{0, 0, 300, 200}}, i & 1);
        }
        good.clear();
    }

    // ---- the applications
    CHECK(ui_start(&machine) == 0);
    CHECK(!std::strcmp(ui_title(UI_SHEET, 0), "Sheet") && ui_title(UI_SHEET, 1)[0] == '\xd8');
    keys(UI_CALCULATOR, "12*(3+4.5)"); shot("calculator", UI_CALCULATOR, 60, 120);
    ui_char(UI_CALCULATOR, '\n'); CHECK(last_log == "90");
    keys(UI_CALCULATOR, "/4\n"); CHECK(last_log == "22.5");
    keys(UI_CALCULATOR, "7+x1\n"); CHECK(last_log == "8");
    keys(UI_CALCULATOR, "\b5/0\n"); CHECK(last_log == "5/0 #DIV/0!");
    // Two operators in a row: the later one stands; a minus may be a sign.
    const auto works_out = [&](const char *typed, const char *want) {
        press(UI_CALCULATOR, 30, 120); // C
        keys(UI_CALCULATOR, typed); keys(UI_CALCULATOR, "\n");
        if (last_log != want) std::fprintf(stderr, "typed %s: %s, not %s\n", typed, last_log.c_str(), want);
        return last_log == want;
    };
    CHECK(works_out("77*+3", "80") && works_out("6+*7", "42") && works_out("8*/2", "4") && works_out("9--4", "5"));
    CHECK(works_out("7*-3", "-21") && works_out("7*-+3", "10") && works_out("-4+1", "-3") && works_out("*/+5", "5"));
    CHECK(works_out("2*(*3)", "6") && works_out("2*(-3)", "-6") && works_out("50%+1", "1.5") && works_out("5+%2", "7"));
    CHECK(works_out("77*", "77* #ERROR!") && works_out("9999999999999*9999999", "9999999999999*9999999 #NUM!"));
    CHECK(works_out("0-9999999999999", "0-9999999999999 #NUM!") && works_out("1/(2-2)", "1/(2-2) #DIV/0!"));
    // Taking out what stood between two operators leaves them for "=" to refuse.
    press(UI_CALCULATOR, 30, 120); keys(UI_CALCULATOR, "2+5*3");
    for (int i = 0; i < 3; ++i) ui_command(UI_CALCULATOR, UI_KEY_LEFT);
    ui_command(UI_CALCULATOR, UI_KEY_DELETE); keys(UI_CALCULATOR, "\n"); CHECK(last_log == "2+*3 #ERROR!");
    ui_command(UI_CALCULATOR, UI_KEY_END); keys(UI_CALCULATOR, "\b\b2\n"); CHECK(last_log == "4");
    press(UI_CALCULATOR, 30, 120);
    shot("calculator-ar", UI_CALCULATOR, -1, -1, 1);
    keys(UI_CALCULATOR, "111111111111111111111111111111"); shot("calculator-long", UI_CALCULATOR);
    // The first button clears; the last row is 0 . % =.
    press(UI_CALCULATOR, 30, 120); press(UI_CALCULATOR, 40, 180); press(UI_CALCULATOR, 260, 180); press(UI_CALCULATOR, 120, 180);
    press(UI_CALCULATOR, 260, 355); CHECK(last_log == "56");
    int w, h;
    ui_size(UI_CALCULATOR, &w, &h);
    CHECK(ui_hover(UI_CALCULATOR, {0, 0, w, h}, 30, 120, 0) && !ui_hover(UI_CALCULATOR, {0, 0, w, h}, 30, 30, 0));

    shot("sheet-empty", UI_SHEET);
    keys(UI_SHEET, "Item\nPaper\nInk\nTotal\n"); CHECK(last_log == "A4 Total");
    for (int i = 0; i < 4; ++i) ui_command(UI_SHEET, UI_KEY_UP);
    ui_command(UI_SHEET, UI_KEY_RIGHT);
    keys(UI_SHEET, "Price\n12.50\n40\n=SUM(B2:B3)\n"); CHECK(last_log == "B4 52.5");
    keys(UI_SHEET, "=B4*15%\n=B4/0\n123456789.123456\n"); CHECK(last_log == "B7 123456789.123456");
    keys(UI_SHEET, "=A1"); shot("sheet", UI_SHEET);
    ui_command(UI_SHEET, UI_KEY_ESCAPE);
    CHECK(!ui_command(UI_SHEET, UI_KEY_ESCAPE)); // the desktop closes the window
    dark = true; shot("sheet-ar", UI_SHEET, -1, -1, 1); dark = false;
    ui_command(UI_SHEET, UI_KEY_SAVE); CHECK(last_log == "SHEET saved" && disk["SHEET.CSV"].substr(0, 20) == "Item,Price\nPaper,12.");
    keys(UI_SHEET, "9\n");
    // Changes go only after a "yes" that comes late enough.
    CHECK(ui_unsaved());
    ui_command(UI_SHEET, UI_KEY_NEW); CHECK(ui_asking() && last_log == "ASK Start an empty sheet?");
    ui_question_char('\n'); CHECK(!ui_asking() && last_log == "ANSWER no" && ui_unsaved());
    ui_command(UI_SHEET, UI_KEY_NEW); now_ms += 1000;
    ui_question_command(UI_KEY_TAB); ui_question_char('\n'); CHECK(!ui_asking() && last_log == "SHEET new" && !ui_unsaved());
    // A new sheet under the name of a file that is there does not replace it unasked.
    ui_command(UI_SHEET, UI_KEY_SAVE); CHECK(ui_asking() && last_log == "ASK Replace the file?");
    ui_question_command(UI_KEY_ESCAPE); CHECK(!ui_asking() && disk["SHEET.CSV"].substr(0, 4) == "Item");
    // A disk that cannot be read is an error at once, not a question whose
    // "yes" fails and is asked again.
    disk_fault = HAL_FILE_FAILED; ui_command(UI_SHEET, UI_KEY_SAVE);
    CHECK(!ui_asking() && last_log == "SHEET save failed"); disk_fault = HAL_FILE_OK;
    // "Yes" once: the name is then this sheet's own.
    ui_command(UI_SHEET, UI_KEY_SAVE); CHECK(ui_asking()); ui_question_command(UI_KEY_ESCAPE);
    const std::string kept = disk["SHEET.CSV"];
    ui_command(UI_SHEET, UI_KEY_SAVE); now_ms += 1000; ui_question_command(UI_KEY_TAB); ui_question_char('\n');
    CHECK(!ui_asking() && last_log == "SHEET saved");
    keys(UI_SHEET, "3\n"); ui_command(UI_SHEET, UI_KEY_SAVE); CHECK(!ui_asking() && last_log == "SHEET saved");
    disk["SHEET.CSV"] = kept;
    press(UI_SHEET, 130, 20); CHECK(last_log == "SHEET opened");
    ui_command(UI_SHEET, UI_KEY_DOWN); ui_command(UI_SHEET, UI_KEY_DELETE); CHECK(last_log == "A2 ");
    disk_fault = HAL_FILE_FAILED; ui_command(UI_SHEET, UI_KEY_SAVE); CHECK(last_log == "SHEET save failed"); disk_fault = HAL_FILE_OK;
    ui_command(UI_SHEET, UI_KEY_SAVE);
    press(UI_SHEET, 500, 20); // the file name
    for (int i = 0; i < 9; ++i) ui_char(UI_SHEET, '\b');
    keys(UI_SHEET, "NONE.CSV\n"); press(UI_SHEET, 130, 20); CHECK(last_log == "SHEET open failed");
    for (int i = 0; i < 300; ++i) ui_command(UI_SHEET, i % 2 ? UI_KEY_DOWN : UI_KEY_RIGHT);
    keys(UI_SHEET, "1\n"); CHECK(last_log == "P100 1"); shot("sheet-corner", UI_SHEET);
    press(UI_SHEET, 60, 120); keys(UI_SHEET, "2\n"); CHECK(last_log.size() > 3 && last_log.substr(last_log.size() - 2) == " 2");

    shot("devices", UI_DEVICES, 60, 370); shot("devices-ar", UI_DEVICES, -1, -1, 1);
    ui_command(UI_DEVICES, UI_KEY_SAVE); CHECK(disk["D:\\DEVICES.TXT"].find("Kind 1 (no driver): device number 1") != std::string::npos);
    devices = 40; for (int i = 0; i < 9; ++i) ui_command(UI_DEVICES, UI_KEY_DOWN); shot("devices-last", UI_DEVICES);

    // The question: nothing is taken in the first moments but "no".
    static int agreed;
    static const ui_question question = {{"Power off the machine?", "إيقاف تشغيل الجهاز؟"},
        {"There are changes that were not saved. They will be lost.", "توجد تغييرات لم تُحفظ، وستُفقد."},
        {"Restart without saving", "إعادة التشغيل بلا حفظ"}};
    static void (*const yes)() = [] { ++agreed; };
    const hal_box q = ui_question_box(W, H);
    const auto draw_question = [&](const char *name, int arabic) {
        std::fill(screen.begin(), screen.end(), 0x808080);
        ui_question_draw(q, 0, 0, arabic);
        CHECK(!missing && screen[(q.y - 1) * W + q.x] == 0x808080 && clip.w == W);
        if (folder.empty()) return;
        std::FILE *f = std::fopen((folder + "/ui-" + name + ".ppm").c_str(), "wb");
        std::fprintf(f, "P6\n%d %d\n255\n", W, H);
        for (const unsigned c : screen) { std::fputc(c >> 16 & 255, f); std::fputc(c >> 8 & 255, f); std::fputc(c & 255, f); }
        std::fclose(f);
    };
    const int yes_x = q.x + q.w - 40, no_x = q.x + 40, y = q.y + q.h - 30;
    ui_ask(&question, yes); draw_question("question", 0);
    ui_question_click(q, yes_x, y, 0); CHECK(ui_asking() && !agreed); // the second click of a double click
    ui_question_command(UI_KEY_TAB); ui_question_char('\n'); CHECK(ui_asking() && !agreed);
    now_ms += UI_QUESTION_GUARD_MS;
    ui_question_click(q, q.x + 30, q.y + 30, 0); CHECK(ui_asking() && !agreed);
    ui_question_click(q, yes_x, y, 0); CHECK(!ui_asking() && agreed == 1);
    ui_question_char('\n'); ui_question_click(q, yes_x, y, 0); CHECK(agreed == 1);
    ui_ask(&question, yes); draw_question("question-ar", 1); now_ms += 1000;
    ui_question_char('\n'); CHECK(!ui_asking() && agreed == 1); // Enter alone is "no"
    ui_ask(&question, yes); now_ms += 1000;
    ui_question_click(q, no_x, y, 1); CHECK(!ui_asking() && agreed == 2); // mirrored
    ui_ask(&question, [] { ui_ask(&question, yes); }); now_ms += 1000;
    ui_question_command(UI_KEY_RIGHT); ui_question_char(' '); CHECK(ui_asking() && agreed == 2); // a second question
    ui_question_char(' '); CHECK(!ui_asking() && agreed == 2);

    shot("memory", UI_MEMORY); shot("memory-ar", UI_MEMORY, -1, -1, 1);
    shot("settings", UI_SETTINGS, 500, 30); shot("settings-ar", UI_SETTINGS, -1, -1, 1);
    press(UI_SETTINGS, 510, 34); CHECK(pressed_row == 0);
    press(UI_SETTINGS, 510, 78); CHECK(pressed_row == 0); // a row without a button
    press(UI_SETTINGS, 60, 122, 1); CHECK(pressed_row == 2);

    shot("files", UI_FILES, 200, 90);
    press(UI_FILES, 200, 60 + 26); CHECK(opened == -1); // selects
    press(UI_FILES, 200, 60 + 52); CHECK(opened == -1);
    press(UI_FILES, 200, 60 + 52); CHECK(opened == 2 && last_browse == HAL_BROWSE_OPEN);
    ui_command(UI_FILES, UI_KEY_DOWN); ui_char(UI_FILES, '\n'); CHECK(opened == 3);
    ui_command(UI_FILES, UI_KEY_END); ui_char(UI_FILES, '\n'); CHECK(opened == 44);
    shot("files-end", UI_FILES); shot("files-ar", UI_FILES, -1, -1, 1);
    last_browse = -1;
    press(UI_FILES, 20, 20); press(UI_FILES, 120, 20); CHECK(last_browse == -1); // no C:, and D:\ has nothing above
    folder_path = "D:\\SUB\\"; press(UI_FILES, 120, 20); CHECK(last_browse == HAL_BROWSE_UP);
    opened = -1; ui_char(UI_FILES, '\n'); CHECK(opened == -1); // another folder has nothing selected
    ui_command(UI_FILES, UI_KEY_HOME); ui_char(UI_FILES, '\b'); CHECK(last_browse == HAL_BROWSE_UP);
    entries = 0; shot("files-none", UI_FILES); ui_command(UI_FILES, UI_KEY_DOWN); entries = 45;

    // The Viewer tells files apart by their bytes. Its page is below the
    // title row: entries are 26 px high; the second one is at y = 84.
    shot("viewer-empty", UI_VIEWER); shot("viewer-empty-ar", UI_VIEWER, -1, -1, 1);
    ui_view("D:\\NONE.PNG"); CHECK(last_log == "viewer refused"); shot("viewer-missing", UI_VIEWER);
    disk["D:\\A.PNG"] = "\x89PNG\r\n....";
    ui_view("D:\\A.PNG"); CHECK(last_log == "viewer picture");
    pictures_drawn = 0; shot("viewer-picture", UI_VIEWER);
    CHECK(pictures_drawn == 1 && picture_box.w < 600 && picture_box.w * 100 / 640 == picture_box.h);
    disk["D:\\B.PNG"] = "\x89PNG HUGE..."; ui_view("D:\\B.PNG"); CHECK(last_log == "viewer refused"); shot("viewer-huge", UI_VIEWER, -1, -1, 1);
    disk["D:\\C.PNG"] = "\x89PNG BAD...."; ui_view("D:\\C.PNG"); CHECK(last_log == "viewer refused");
    disk["D:\\P.HTM"] = "<p>page"; ui_view("D:\\P.HTM"); CHECK(last_log == "viewer document");
    shot("viewer-html", UI_VIEWER); shot("viewer-html-ar", UI_VIEWER, -1, -1, 1);
    ui_command(UI_VIEWER, UI_KEY_END); shot("viewer-html-end", UI_VIEWER);
    disk["D:\\Q.HTM"] = "<p>BAD"; ui_view("D:\\Q.HTM"); CHECK(last_log == "viewer refused");
    disk["D:\\T.TXT"] = "plain\r\ntext\n"; ui_view("D:\\T.TXT"); shot("viewer-text", UI_VIEWER);
    drawn.clear(); shot("viewer-text", UI_VIEWER); CHECK(drawn.find("does not fit") == std::string::npos);
    std::string many; for (int i = 0; i < 5000; ++i) many += "x\n";
    disk["D:\\L.TXT"] = many; ui_view("D:\\L.TXT"); drawn.clear(); shot("viewer-cut-lines", UI_VIEWER);
    CHECK(drawn.find("the rest does not fit") != std::string::npos);
    disk["D:\\M.TXT"] = std::string(70000, 'y'); ui_view("D:\\M.TXT"); drawn.clear(); shot("viewer-cut-text", UI_VIEWER);
    CHECK(drawn.find("the rest does not fit") != std::string::npos);
    disk["D:\\F.PNG"] = "\x89PNG FULL..."; ui_view("D:\\F.PNG"); drawn.clear(); shot("viewer-full", UI_VIEWER);
    CHECK(drawn.find("not enough memory") != std::string::npos);
    disk["D:\\N.DAT"] = std::string("a\0b", 3); ui_view("D:\\N.DAT"); CHECK(last_log == "viewer refused");
    disk["D:\\Z.DOCX"] = "PK\x03\x04....";
    ui_view("D:\\Z.DOCX"); CHECK(last_log == "viewer archive");
    shot("viewer-zip", UI_VIEWER); shot("viewer-zip-ar", UI_VIEWER, -1, -1, 1);
    entry_reads = 0;
    press(UI_VIEWER, 200, 84); CHECK(!entry_reads); // selects
    press(UI_VIEWER, 200, 84); CHECK(entry_reads == 1); // opens
    shot("viewer-entry", UI_VIEWER); shot("viewer-entry-ar", UI_VIEWER, -1, -1, 1);
    CHECK(ui_command(UI_VIEWER, UI_KEY_ESCAPE) == 1 && ui_command(UI_VIEWER, UI_KEY_ESCAPE) == 0);
    ui_command(UI_VIEWER, UI_KEY_DOWN); ui_char(UI_VIEWER, '\n'); CHECK(entry_reads == 2);
    ui_char(UI_VIEWER, '\b');
    ui_command(UI_VIEWER, UI_KEY_DOWN); ui_char(UI_VIEWER, '\n'); CHECK(last_log == "viewer refused");
    shot("viewer-entry-refused", UI_VIEWER);
    press(UI_VIEWER, 50, 20); shot("viewer-zip-again", UI_VIEWER); // "Contents"
    ui_command(UI_VIEWER, UI_KEY_HOME); ui_char(UI_VIEWER, '\n'); CHECK(entry_reads == 3); // a folder does not open

    // Random keys, clicks and sizes never draw outside or read outside.
    for (int i = 0; i < 30000; ++i) {
        const auto app = static_cast<ui_app>(random() % UI_APPS);
        const hal_box area{0, 0, 200 + static_cast<int>(random() % 600), 150 + static_cast<int>(random() % 390)};
        if (ui_asking() && random() % 2) { ui_question_command(UI_KEY_ESCAPE); }
        if (random() % 50 == 0) entries = random() % 60;
        switch (random() % 4) {
        case 0: ui_char(app, "0123456789+-*/()%=A1B2:,\n\b."[random() % 26]); break;
        case 1: ui_command(app, static_cast<ui_key>(random() % (UI_KEY_NEW + 1))); break;
        case 2: ui_click(app, area, random() % 800, random() % 540, random() & 1); break;
        default: if (i % 40 == 0) ui_draw(app, area, 5, 5, 1, random() & 1);
        }
    }
    CHECK(!missing);
    std::printf("ui-test: %s\n", failures ? "FAILED" : "passed");
    return failures != 0;
}
