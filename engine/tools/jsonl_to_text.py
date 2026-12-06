"""Export audit JSONL without normalization, silent skips, or overwriting files.

Flat {text} records are preserved exactly. Rich {prompt, answer} and complete
two-turn {messages} records use the same framing and validation as
sft_to_corpus.py so overlap audits compare equivalent text across both schemas.
This validates representation, not factual accuracy or training permission.
"""

import argparse
import json
from pathlib import Path
import sys

from sft_to_corpus import publish_records, render_pair, valid_content


def extract_text(obj):
    if not isinstance(obj, dict):
        raise ValueError("JSONL record must be an object")
    if "text" in obj:
        if any(key in obj for key in ("messages", "prompt", "answer")):
            raise ValueError("ambiguous text and supervised schemas")
        return valid_content(obj["text"], "text")
    return render_pair(obj)


def convert(input_path, output_path, limit=None):
    return publish_records(input_path, output_path, limit, extract_text,
                           lambda text: json.dumps({"text": text}, ensure_ascii=False) + "\n")


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--limit", type=int, help="Convert only the first N records; later records are not validated")
    args = parser.parse_args()
    try:
        count = convert(args.input, args.output, args.limit)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"TEXT_CONVERSION_FAILED: {exc}\n")
    print(f"wrote={count} skipped=0 output={args.output}")


if __name__ == "__main__":
    main()
