# Crawl and cleaning policy (NiyahBot)

## Crawling
- Obeys robots.txt (RFC 9309) and Crawl-delay. One connection per host, at least 1 s apart.
- http and https only. Never connects to private, loopback or link-local addresses.
- Skips media and binary files, tracker and social hosts, sign-in and cart paths, and
  links marked nofollow. Limits pages per host, link depth and body size.
- To block it: `User-agent: NiyahBot` and `Disallow: /`.

## Cleaning
- Menus, headers, footers, sidebars, buttons, scripts and styles are left out of the
  stored text; `<main>` or `<article>` is used when it holds enough text.
- Leftover markup is removed. Pages with the same address or the same title and text are
  stored once.

## Removal and updates
- Ask for removal in the project's GitHub issues. Each re-crawl replaces the index.
