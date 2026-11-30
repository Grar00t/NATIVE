#include "html_extract.hpp"

#include "niyah_url.h"

#include <cstdint>
#include <string_view>
#include <utility>

namespace niyah::search {
namespace {

using View = std::string_view;
constexpr std::size_t link_limit = 2048;

bool space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

char lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool equal_name(View a, View b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (lower(a[i]) != b[i]) return false;
    return true;
}

bool letter(char c) { return lower(c) >= 'a' && lower(c) <= 'z'; }

void append_utf8(std::string& out, std::uint32_t c) {
    if (c < 0x80u) {
        out.push_back(static_cast<char>(c));
        return;
    }
    const int extra = c < 0x800u ? 1 : c < 0x10000u ? 2 : 3;
    const std::uint32_t lead = extra == 1 ? 0xC0u : extra == 2 ? 0xE0u : 0xF0u;
    out.push_back(static_cast<char>(lead | (c >> (6 * extra))));
    for (int shift = 6 * (extra - 1); shift >= 0; shift -= 6)
        out.push_back(static_cast<char>(0x80u | ((c >> shift) & 0x3Fu)));
}

// "&#...;" and "&#x...;" at pos. The semicolon is optional, as in HTML. Zero,
// surrogates and values above U+10FFFF become U+FFFD.
bool numeric_reference(View text, std::size_t& pos, std::string& out) {
    std::size_t i = pos + 2;
    if (pos + 1 >= text.size() || text[pos + 1] != '#') return false;
    const bool hex = i < text.size() && lower(text[i]) == 'x';
    if (hex) ++i;
    const std::size_t first = i;
    std::uint32_t value = 0;
    for (; i < text.size(); ++i) {
        const char c = lower(text[i]);
        std::uint32_t digit;
        if (c >= '0' && c <= '9') digit = static_cast<std::uint32_t>(c - '0');
        else if (hex && c >= 'a' && c <= 'f') digit = static_cast<std::uint32_t>(c - 'a' + 10);
        else break;
        if (value <= 0x10FFFFu) value = value * (hex ? 16u : 10u) + digit;
    }
    if (i == first) return false;
    if (i < text.size() && text[i] == ';') ++i;
    if (value == 0u || value > 0x10FFFFu || (value >= 0xD800u && value <= 0xDFFFu))
        value = 0xFFFDu;
    append_utf8(out, value);
    pos = i;
    return true;
}

// Appends the character at pos, decoding one reference, and advances pos.
void next_char(View text, std::size_t& pos, std::string& out) {
    if (text[pos] == '&') {
        struct Entity { View name; View value; };
        static constexpr Entity entities[] = {
            {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"},
            {"&nbsp;", "\xC2\xA0"}
        };
        for (const auto& e : entities) {
            if (text.compare(pos, e.name.size(), e.name) == 0) {
                pos += e.name.size();
                out.append(e.value);
                return;
            }
        }
        if (numeric_reference(text, pos, out)) return;
    }
    out.push_back(text[pos++]);
}

void append_text(std::string& out, bool& gap, View fragment) {
    std::string decoded;
    for (std::size_t i = 0; i < fragment.size();) {
        decoded.clear();
        next_char(fragment, i, decoded);
        if (decoded.size() == 1 && space(decoded[0])) { gap = true; continue; }
        if (gap && !out.empty()) out.push_back(' ');
        out.append(decoded);
        gap = false;
    }
}

// The URL parser of HTML strips leading and trailing C0 controls and spaces and
// removes every tab and newline.
std::string url_attribute(View value) {
    std::string decoded;
    for (std::size_t p = 0; p < value.size();) next_char(value, p, decoded);
    std::size_t first = 0, last = decoded.size();
    while (first < last && static_cast<unsigned char>(decoded[first]) <= 0x20) ++first;
    while (last > first && static_cast<unsigned char>(decoded[last - 1]) <= 0x20) --last;
    std::string url;
    for (std::size_t i = first; i < last; ++i)
        if (decoded[i] != '\t' && decoded[i] != '\n' && decoded[i] != '\r')
            url.push_back(decoded[i]);
    return url;
}

// A '>' inside a quoted attribute belongs to its value.
std::size_t tag_end(View html, std::size_t pos) {
    char quote = 0;
    for (; pos < html.size(); ++pos) {
        const char c = html[pos];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            return pos;
        }
    }
    return View::npos;
}

// Calls found(value) for each non-empty href attribute until it returns false.
template <typename Found>
void read_hrefs(View attrs, Found found) {
    for (std::size_t i = 0; i < attrs.size();) {
        if (space(attrs[i]) || attrs[i] == '/' || attrs[i] == '=') { ++i; continue; }
        const auto start = i;
        while (i < attrs.size() && !space(attrs[i]) && attrs[i] != '=' && attrs[i] != '/') ++i;
        const auto name = attrs.substr(start, i - start);
        while (i < attrs.size() && space(attrs[i])) ++i;
        if (i == attrs.size() || attrs[i] != '=') continue;
        do { ++i; } while (i < attrs.size() && space(attrs[i]));
        if (i == attrs.size()) break;
        char quote = attrs[i] == '\'' || attrs[i] == '"' ? attrs[i++] : 0;
        const auto first = i;
        while (i < attrs.size() && (quote ? attrs[i] != quote : !space(attrs[i]))) ++i;
        const auto value = attrs.substr(first, i - first);
        if (quote && i < attrs.size()) ++i;
        if (!equal_name(name, "href")) continue;
        std::string href = url_attribute(value);
        if (!found(std::move(href))) return;
    }
}

std::string lower_scheme(const std::string& url) {
    std::string scheme;
    for (const char c : url) {
        if (c == ':') return scheme;
        if (!letter(c) && (scheme.empty() || ((c < '0' || c > '9') && c != '+' && c != '-' && c != '.')))
            break;
        scheme.push_back(lower(c));
    }
    return {};
}

bool resolve(const std::string& base, const std::string& reference, std::string& out) {
    char buffer[8192];
    if (!niyah_url_resolve(base.c_str(), reference.c_str(), buffer, sizeof(buffer))) return false;
    out = buffer;
    return true;
}

// Turns the collected references into crawl targets. With neither a document
// URL nor a usable base element, they are left as written.
void resolve_links(const std::string& document_url, const std::string* base_href,
                   std::vector<std::string>& links) {
    std::string base = document_url;
    bool relative_usable = true;
    if (base_href) {
        const std::string scheme = lower_scheme(*base_href);
        std::string resolved;
        if (resolve(document_url.empty() ? *base_href : document_url, *base_href, resolved))
            base = std::move(resolved);
        else if (!scheme.empty() && scheme != "http" && scheme != "https" &&
                 scheme != "data" && scheme != "javascript")
            relative_usable = false;  // A base of another scheme leaves nothing to crawl.
    }
    if (base.empty() && relative_usable) return;
    std::vector<std::string> targets;
    for (const auto& link : links) {
        std::string target;
        if (!relative_usable && lower_scheme(link).empty()) continue;
        if (resolve(relative_usable ? base : link, link, target))
            targets.push_back(std::move(target));
    }
    links = std::move(targets);
}

std::size_t after_raw_text(View html, std::size_t pos, View name) {
    while ((pos = html.find("</", pos)) != View::npos) {
        pos += 2;
        const auto end = pos + name.size();
        if (end >= html.size() || !equal_name(html.substr(pos, name.size()), name) ||
            (!space(html[end]) && html[end] != '>' && html[end] != '/')) continue;
        const auto close = tag_end(html, end);
        return close == View::npos ? html.size() : close + 1;
    }
    return html.size();
}

} // namespace

HtmlDocument extract_html(const std::string& source, const std::string& base_url) {
    const View html(source);
    HtmlDocument doc;
    bool gap = false, title_gap = false, in_title = false, title_seen = false;
    bool base_seen = false;
    std::string base_href;
    const auto append = [&](View text) {
        append_text(doc.text, gap, text);
        if (in_title) append_text(doc.title, title_gap, text);
    };
    for (std::size_t pos = 0; pos < html.size();) {
        const auto open = html.find('<', pos);
        append(html.substr(pos, open == View::npos ? View::npos : open - pos));
        if (open == View::npos) break;
        if (html.compare(open, 4, "<!--") == 0) {
            // Searching from the dashes also closes "<!-->" and "<!--->".
            const auto close = html.find("-->", open + 2);
            if (close == View::npos) break;
            pos = close + 3;
            gap = title_gap = true;
            continue;
        }
        pos = open + 1;
        const bool closing = pos < html.size() && html[pos] == '/';
        const auto first = pos + (closing ? 1u : 0u);
        const bool declaration = pos < html.size() && (html[pos] == '!' || html[pos] == '?');
        if (!declaration && (first >= html.size() || !letter(html[first]))) {
            append("<");
            continue;
        }
        std::size_t end = first;
        while (end < html.size() && !space(html[end]) && html[end] != '/' && html[end] != '>') ++end;
        const auto close = tag_end(html, end);
        if (close == View::npos) break;
        pos = close + 1;
        gap = title_gap = true;
        if (declaration) continue;
        const auto name = html.substr(first, end - first);
        if (equal_name(name, "title")) {
            if (closing) in_title = false;
            else if (!title_seen) { title_seen = true; in_title = true; }
        }
        if (closing) continue;
        const auto attributes = html.substr(end, close - end);
        if (equal_name(name, "base")) {
            // The first base element with an href wins; it is not a link.
            read_hrefs(attributes, [&](std::string href) {
                if (!base_seen) { base_seen = true; base_href = std::move(href); }
                return false;
            });
            continue;
        }
        read_hrefs(attributes, [&](std::string href) {
            if (doc.links.size() >= link_limit) return false;
            if (!href.empty() && href.front() != '#') doc.links.push_back(std::move(href));
            return true;
        });
        if (equal_name(name, "script")) pos = after_raw_text(html, pos, "script");
        else if (equal_name(name, "style")) pos = after_raw_text(html, pos, "style");
    }
    resolve_links(base_url, base_seen ? &base_href : nullptr, doc.links);
    return doc;
}

} // namespace niyah::search
