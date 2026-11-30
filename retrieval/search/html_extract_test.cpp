#include "html_extract.hpp"

#include <iostream>

namespace {

int failures = 0;

void expect_links(const std::string& html, const std::string& base,
                  const std::vector<std::string>& expected) {
    const auto links = niyah::search::extract_html(html, base).links;
    if (links == expected) return;
    std::cerr << "links of " << html << " base=" << base << ":\n";
    for (const auto& link : links) std::cerr << "  [" << link << "]\n";
    ++failures;
}

void expect_text(const std::string& html, const std::string& expected) {
    const auto text = niyah::search::extract_html(html, "").text;
    if (text == expected) return;
    std::cerr << "text of " << html << ": [" << text << "]\n";
    ++failures;
}

}  // namespace

int main() {
    using niyah::search::extract_html;
    auto doc = extract_html("<!doctype html><TITLE lang='ar'> البحث &amp; النص </title>"
        "<!-- <a href='hidden'> --> <script>href='hidden'</sCriPt ><style>a{}</style>"
        "<p title='a>b'>نص <a data-href='ignore' HREF='/a?x=1&amp;y=2'>مفيد</a></p>"
        "<a href=#part>هنا</a> 3 < 4 &amp;lt;", "");
    if (doc.title != "البحث & النص" || doc.text != "البحث & النص نص مفيد هنا 3 < 4 &lt;" ||
        doc.links != std::vector<std::string>{"/a?x=1&y=2"}) {
        std::cerr << doc.title << '\n' << doc.text << '\n';
        return 1;
    }
    // With a document URL, links come back resolved against it.
    const char *page_url = "https://example.test/docs/page.html";
    expect_links("<a href=a>x</a><a href='/b?q=1#f'>y</a><a href='//other.test/c'>z</a>",
                 page_url,
                 {"https://example.test/docs/a", "https://example.test/b?q=1",
                  "https://other.test/c"});
    // Links that are not http or https are not crawl targets.
    expect_links("<a href='mailto:a@example.test'>m</a><a href=javascript:void(0)>j</a>"
                 "<a href=ok>o</a>", page_url, {"https://example.test/docs/ok"});

    // HTML "base" element: the first one with an href sets the base for every
    // link in the document, including earlier ones. It is not a link itself.
    expect_links("<a href=early>e</a><base target=_top><base href='/other/dir/'>"
                 "<base href='https://ignored.test/'><a href=late>l</a>", page_url,
                 {"https://example.test/other/dir/early", "https://example.test/other/dir/late"});
    expect_links("<head><BASE HREF=\"https://cdn.test/root/\"></head><a href='x'>x</a>"
                 "<a href='https://abs.test/y'>y</a>", page_url,
                 {"https://cdn.test/root/x", "https://abs.test/y"});
    expect_links("<base href='https://cdn.test/root/'><a href=x>x</a>", "",
                 {"https://cdn.test/root/x"});
    expect_links("<!-- <base href='https://hidden.test/'> --><script><base href=/s/></script>"
                 "<a href=x>x</a>", page_url, {"https://example.test/docs/x"});
    // A data or javascript base is ignored; another scheme leaves nothing to crawl.
    expect_links("<base href='javascript:0'><a href=x>x</a>", page_url,
                 {"https://example.test/docs/x"});
    expect_links("<base href='ftp://files.test/'><a href=x>x</a>"
                 "<a href='https://abs.test/y'>y</a>", page_url, {"https://abs.test/y"});

    // Numeric character references, in links and in text.
    expect_links("<a href='/s?a=1&#38;b=2&#x26;c=3&#X26;d=4'>x</a>", page_url,
                 {"https://example.test/s?a=1&b=2&c=3&d=4"});
    expect_text("&#1576;&#x62D;&#1579; a&#32;b &#x1F600; c&apos;s x&nbsp;y",
                "\xd8\xa8\xd8\xad\xd8\xab a b \xf0\x9f\x98\x80 c's x\xc2\xa0y");
    // Values outside Unicode scalar values become U+FFFD; bare text stays.
    expect_text("&#0; &#xD800; &#99999999999; &# &#x; &#12a",
                "\xef\xbf\xbd \xef\xbf\xbd \xef\xbf\xbd &# &#x; a");

    // The URL parser strips surrounding spaces and removes tabs and newlines.
    expect_links("<a href='  /a\n/b\t.html  '>x</a><a href='  '>y</a><a href=' #top'>z</a>",
                 page_url, {"https://example.test/a/b.html"});

    // "<!-->" and "<!--->" are complete empty comments.
    expect_links("<!--><a href=/a>a</a><!---><a href=/b>b</a>-->", "", {"/a", "/b"});

    if (failures) return 1;

    std::string page = "<script>" + std::string(256 * 1024, 'x') + "</script>visible";
    for (int i = 0; i < 2050; ++i) page += "<a href=/index></a>";
    doc = extract_html(page, "");
    if (doc.text != "visible" || doc.links.size() != 2048) return 1;
    return extract_html(" a <style> unfinished", "").text == "a" ? 0 : 1;
}
