#!/usr/bin/env python3
"""Audit an Arabic training corpus against its held-out sets with DuckDB and
write a cleaned, leak-free copy.

  corpus_audit.py --train arabic.txt --heldout heldout_arabic.txt \
      --heldout eval_arabic.txt --out-train arabic_train.txt \
      --out-heldout heldout_arabic_clean.txt --report audit.json

Every non-empty training line gets exactly one verdict, checked in this order:
  leak_exact   the raw line also appears in a held-out file
  leak_norm    same after normalization (tashkeel/tatweel removed, alef forms,
               ta marbuta, alef maqsura, Persian kaf/yeh unified, spaces collapsed)
  mojibake     U+FFFD, C0 control bytes, or UTF-8-read-as-Latin-1 Arabic (Ø§ Ù…)
  html         tags or character entities
  code         code-looking lines (comment/preprocessor starts, braces and
               semicolons, Latin-dominant lines with code punctuation)
  other_lang   Persian, Urdu, Pashto, Sindhi, Uyghur or Kurdish written in Arabic script:
               any letter Arabic does not use (ی ک ے ہ ھ ں ٹ ڈ ڑ ٽ ڳ ڍ ځ څ ډ ړ ږ
               ښ ګ ڼ ې ۍ ە ۆ ێ ڵ ڕ ۊ ۀ ڪ ڏ ڻ ڭ ۇ ۈ ۋ), ZWNJ, Persian digits (۰-۹), combining
               hamza, two or more of پ چ ژ گ, or two or more Persian function
               words (است این را برای شده نیز های بود کرد که از می در).
               One پ چ ژ گ alone is allowed (names such as چه قوارا).
  short_or_latin  fewer than 3 Arabic words, or under half the letters Arabic
  duplicate    normalized text already kept earlier
  kept         written out unchanged
Empty lines are document breaks: kept, but never more than one in a row.
The held-out file gets the same filters except the leak check, and is
deduplicated against itself, so bits-per-byte is measured on clean text.
"""
import argparse
import json
import os
import sys

import duckdb

NORM_SQL = r"""
CREATE OR REPLACE MACRO norm(x) AS trim(regexp_replace(translate(
    regexp_replace(x, '[\x{064B}-\x{065F}\x{0670}\x{0640}]', '', 'g'),
    'أإآٱةىکی', 'ااااهيكي'), '\s+', ' ', 'g'));
CREATE OR REPLACE MACRO arabic_letters(x) AS
    length(regexp_replace(x, '[^\x{0621}-\x{064A}\x{0671}-\x{06D3}]', '', 'g'));
CREATE OR REPLACE MACRO latin_letters(x) AS length(regexp_replace(x, '[^A-Za-z]', '', 'g'));
CREATE OR REPLACE MACRO arabic_words(x) AS
    len(regexp_extract_all(x, '[\x{0621}-\x{064A}\x{0671}-\x{06D3}]{2,}'));
CREATE OR REPLACE MACRO persian_count(x) AS length(regexp_replace(x, '[^پچژگ]', '', 'g'));
CREATE OR REPLACE MACRO verdict_base(line) AS CASE
    WHEN line LIKE '%' || chr(65533) || '%'
      OR regexp_matches(line, '[\x00-\x08\x0B\x0C\x0E-\x1F]')
      OR regexp_matches(line, 'Ø[§¨ª«¬\x{00AD}®¯°±²³´µ¶·¸¹º»¼½¾¿]|Ù[\x{0080}-\x{008A}…„†‡ˆ‰Š‹ŒŽ]|Ã[\x{0080}-\x{00BF}]')
        THEN 'mojibake'
    WHEN regexp_matches(line, '</?[A-Za-z][A-Za-z0-9]*[^>]*>|&[a-zA-Z]{2,8};|&#[0-9]{2,6};')
        THEN 'html'
    WHEN regexp_matches(line, '^\s*(//|/\*|\*/|#\s*(include|define|if|ifdef|ifndef|endif|pragma)\b|import\s|from\s+\S+\s+import|def\s|class\s|return\b|[{}]\s*$)')
      OR (regexp_matches(line, '[{};]') AND regexp_matches(line, '[()=]') AND latin_letters(line) > 0)
      OR (latin_letters(line) > arabic_letters(line) AND regexp_matches(line, '[{}();=<>\[\]]'))
        THEN 'code'
    WHEN regexp_matches(line, '[\x{06CC}\x{06A9}\x{06D2}\x{06C1}\x{06BE}\x{06BA}\x{0679}\x{0688}\x{0691}\x{067D}\x{06B3}\x{068D}\x{0681}\x{0685}\x{0689}\x{0693}\x{0696}\x{069A}\x{06AB}\x{06BC}\x{06D0}\x{06CD}\x{06D5}\x{06C6}\x{06CE}\x{06B5}\x{0695}\x{06CA}\x{06C0}\x{06AA}\x{068F}\x{06BB}\x{06AD}\x{06C7}\x{06C8}\x{06CB}\x{0672}\x{0675}\x{0676}\x{0677}\x{200C}\x{06F0}-\x{06F9}\x{0654}]')
      OR persian_count(line) >= 2
      OR len(list_distinct(regexp_extract_all(' ' || line || ' ',
             '\s(است|این|را|برای|شده|نیز|های|بود|کرد|که|از|می|در)\s', 1))) >= 2
        THEN 'other_lang'
    WHEN arabic_words(line) < 3 OR arabic_letters(line) * 2 < arabic_letters(line) + latin_letters(line)
        THEN 'short_or_latin'
    ELSE NULL END;
"""


NOTES = []


def utf8_path(path):
    """Return a path DuckDB's read_text accepts. A file cut mid-character (for
    example a byte-length prefix) is repaired in a temp copy, and noted."""
    raw = open(path, "rb").read()
    try:
        raw.decode("utf-8")
        return path
    except UnicodeDecodeError as e:
        tail_only = e.start >= len(raw) - 3
    text = raw.decode("utf-8", errors="ignore" if tail_only else "replace")
    NOTES.append(f"{os.path.basename(path)}: invalid UTF-8 "
                 + ("only in the last bytes (cut mid-character); dropped them"
                    if tail_only else "inside the file; replaced with U+FFFD"))
    tmp = os.path.join(os.environ.get("TMPDIR", "/tmp"), "audit_" + os.path.basename(path))
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(text)
    return tmp


def load_lines(con, table, path):
    path = utf8_path(path)
    con.execute(f"""
        CREATE OR REPLACE TABLE {table} AS
        WITH f AS (SELECT string_split(content, chr(10)) AS l FROM read_text(?))
        SELECT i::BIGINT AS ln, rtrim(l[i], chr(13)) AS line
        FROM f, LATERAL (SELECT unnest(generate_series(1, len(f.l))) AS i)
    """, [path])
    # read_text gives a trailing empty element when the file ends with a newline
    con.execute(f"DELETE FROM {table} WHERE ln = (SELECT max(ln) FROM {table}) AND line = ''")


def stats(con, table):
    r = con.execute(f"""
        WITH ne AS (SELECT line, octet_length(encode(line)) AS b FROM {table} WHERE line <> '')
        SELECT count(*), sum(b),
               quantile_cont(b, 0.5), quantile_cont(b, 0.9), quantile_cont(b, 0.99), max(b),
               count(*) - count(DISTINCT line), count(*) - count(DISTINCT norm(line))
        FROM ne""").fetchone()
    n = r[0] or 0
    chars = con.execute(rf"""
        SELECT
          sum(CASE WHEN regexp_matches(line, '[ەۆێڵڕۊ]') THEN 1 ELSE 0 END),
          sum(CASE WHEN regexp_matches(line, '[پچژگ]') THEN 1 ELSE 0 END),
          sum(CASE WHEN regexp_matches(line, '[کی]') THEN 1 ELSE 0 END),
          sum(CASE WHEN regexp_matches(line, '^\s*//') THEN 1 ELSE 0 END),
          sum(CASE WHEN line LIKE '%' || chr(65533) || '%' THEN 1 ELSE 0 END)
        FROM {table} WHERE line <> ''""").fetchone()
    return {
        "nonempty_lines": n, "bytes": int(r[1] or 0),
        "line_bytes_p50": r[2], "line_bytes_p90": r[3], "line_bytes_p99": r[4], "line_bytes_max": r[5],
        "exact_duplicate_lines": r[6], "exact_duplicate_ratio": (r[6] / n) if n else 0.0,
        "normalized_duplicate_lines": r[7], "normalized_duplicate_ratio": (r[7] / n) if n else 0.0,
        "lines_with_kurdish_letters": chars[0], "lines_with_persian_letters": chars[1],
        "lines_with_persian_kaf_or_yeh": chars[2], "lines_starting_with_slashslash": chars[3],
        "lines_with_replacement_char": chars[4],
    }


def write_lines(con, query, path):
    rows = con.execute(query).fetchall()
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        prev_empty = True
        for (line,) in rows:
            if line == "":
                if prev_empty:
                    continue
                prev_empty = True
            else:
                prev_empty = False
            f.write(line + "\n")
    os.replace(tmp, path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--train", required=True)
    ap.add_argument("--heldout", action="append", required=True,
                    help="held-out file; repeat for more. The first one is also cleaned.")
    ap.add_argument("--extra-audit", action="append", default=[], help="audit only, e.g. train.txt")
    ap.add_argument("--out-train", required=True)
    ap.add_argument("--out-heldout", required=True)
    ap.add_argument("--report", required=True)
    a = ap.parse_args()
    for p in [a.out_train, a.out_heldout]:
        if os.path.exists(p):
            sys.exit(f"refusing to overwrite {p}")

    con = duckdb.connect()
    con.execute(NORM_SQL)
    load_lines(con, "tr", a.train)
    for k, p in enumerate(a.heldout):
        load_lines(con, f"h{k}", p)
    con.execute("CREATE TABLE held AS " + " UNION ALL ".join(
        f"SELECT line FROM h{k} WHERE line <> ''" for k in range(len(a.heldout))))
    con.execute("CREATE TABLE held_exact AS SELECT DISTINCT line FROM held")
    con.execute("CREATE TABLE held_norm AS SELECT DISTINCT norm(line) AS n FROM held")

    report = {"files": {}, "overlap": {}, "train_verdicts": {}, "heldout_verdicts": {}}
    report["files"][os.path.basename(a.train)] = stats(con, "tr")
    for k, p in enumerate(a.heldout):
        report["files"][os.path.basename(p)] = stats(con, f"h{k}")
        ov = con.execute(f"""
            WITH t AS (SELECT DISTINCT line, norm(line) AS n FROM tr WHERE line <> ''),
                 h AS (SELECT DISTINCT line, norm(line) AS n FROM h{k} WHERE line <> '')
            SELECT (SELECT count(*) FROM h),
                   (SELECT count(*) FROM h WHERE line IN (SELECT line FROM t)),
                   (SELECT count(*) FROM h WHERE n IN (SELECT n FROM t)),
                   (SELECT count(*) FROM h WHERE n IN (SELECT n FROM t) AND line NOT IN (SELECT line FROM t))
        """).fetchone()
        report["overlap"][os.path.basename(p)] = {
            "distinct_heldout_lines": ov[0], "also_in_train_exact": ov[1],
            "also_in_train_normalized": ov[2], "normalized_only_matches": ov[3],
            "exact_overlap_ratio": ov[1] / ov[0] if ov[0] else 0.0,
            "normalized_overlap_ratio": ov[2] / ov[0] if ov[0] else 0.0,
        }
    for p in a.extra_audit:
        load_lines(con, "ex", p)
        report["files"][os.path.basename(p)] = stats(con, "ex")
        con.execute("DROP TABLE ex")

    con.execute("""
        CREATE TABLE trv AS
        WITH v AS (
          SELECT ln, line, norm(line) AS n,
                 CASE WHEN line = '' THEN 'empty'
                      WHEN line IN (SELECT line FROM held_exact) THEN 'leak_exact'
                      WHEN norm(line) IN (SELECT n FROM held_norm) THEN 'leak_norm'
                      ELSE coalesce(verdict_base(line), 'candidate') END AS v
          FROM tr)
        SELECT ln, line, CASE WHEN v = 'candidate' AND
                 row_number() OVER (PARTITION BY v, n ORDER BY ln) > 1 THEN 'duplicate'
                 WHEN v = 'candidate' THEN 'kept' ELSE v END AS v
        FROM v""")
    report["train_verdicts"] = dict(con.execute(
        "SELECT v, count(*) FROM trv WHERE v <> 'empty' GROUP BY v ORDER BY 2 DESC").fetchall())
    write_lines(con, """SELECT CASE WHEN v = 'empty' THEN '' ELSE line END
                        FROM trv WHERE v IN ('kept', 'empty') ORDER BY ln""", a.out_train)

    con.execute("""
        CREATE TABLE hv AS
        WITH v AS (SELECT ln, line, norm(line) AS n,
                     CASE WHEN line = '' THEN 'empty' ELSE coalesce(verdict_base(line), 'candidate') END AS v
                   FROM h0)
        SELECT ln, line, CASE WHEN v = 'candidate' AND
                 row_number() OVER (PARTITION BY v, n ORDER BY ln) > 1 THEN 'duplicate'
                 WHEN v = 'candidate' THEN 'kept' ELSE v END AS v
        FROM v""")
    report["heldout_verdicts"] = dict(con.execute(
        "SELECT v, count(*) FROM hv WHERE v <> 'empty' GROUP BY v ORDER BY 2 DESC").fetchall())
    write_lines(con, """SELECT CASE WHEN v = 'empty' THEN '' ELSE line END
                        FROM hv WHERE v IN ('kept', 'empty') ORDER BY ln""", a.out_heldout)

    for p in [a.out_train, a.out_heldout]:
        load_lines(con, "o", p)
        report["files"][os.path.basename(p)] = stats(con, "o")
        con.execute("DROP TABLE o")
    load_lines(con, "o1", a.out_train)
    load_lines(con, "o2", a.out_heldout)
    report["clean_overlap_check"] = {
        "heldout_clean_lines_in_train_clean_normalized": con.execute(
            "SELECT count(*) FROM (SELECT DISTINCT norm(line) n FROM o2 WHERE line <> '') "
            "WHERE n IN (SELECT norm(line) FROM o1 WHERE line <> '')").fetchone()[0]}
    report["examples"] = {v: [r[0][:160] for r in con.execute(
        "SELECT line FROM trv WHERE v = ? ORDER BY hash(ln) LIMIT 4", [v]).fetchall()]
        for v in report["train_verdicts"]}
    report["duckdb_version"] = duckdb.__version__
    report["notes"] = NOTES
    with open(a.report, "w", encoding="utf-8") as f:
        json.dump(report, f, ensure_ascii=False, indent=1)
    json.dump({k: report[k] for k in ("overlap", "train_verdicts", "heldout_verdicts",
                                      "clean_overlap_check", "notes")},
              sys.stdout, ensure_ascii=False, indent=1)
    print()


if __name__ == "__main__":
    main()
