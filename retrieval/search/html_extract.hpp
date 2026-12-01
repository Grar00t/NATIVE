#pragma once

#include <string>
#include <vector>

namespace niyah::search {

struct HtmlDocument {
    std::string title;
    std::string text;
    std::vector<std::string> links;
};

// Links are the href values of the document. When base_url or a "base" element
// gives a base, they are resolved against it and only http and https targets
// are returned; otherwise they are returned as written. Character references
// are decoded for numeric forms and amp, lt, gt, quot, apos and nbsp only.
// Input is read as UTF-8.
HtmlDocument extract_html(const std::string& html,
                          const std::string& base_url);

}  // namespace niyah::search
