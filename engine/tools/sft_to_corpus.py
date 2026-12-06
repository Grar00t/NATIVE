"""Export complete supervised pairs without changing their Unicode content.

Supported schemas are {prompt, answer} or exactly two messages with roles
user, assistant. The existing س: / ج: text markers are retained;
build shards with --record-mode blank-line --response-delimiter "ج: ".
Multi-turn/system/tool messages and content that this record format cannot
represent unambiguously fail before publication. No records are silently
skipped, no normalization is performed, and existing outputs are never replaced.
"""

import argparse
import json
import os
from pathlib import Path
import sys

from corpus_common import publish_files, sha256_file
from prep_kaggle_ar import strict_json_loads

PROMPT_PREFIX = "س: "
RESPONSE_DELIMITER = "ج: "
PROMPT_SUFFIX = "\n" + RESPONSE_DELIMITER


def valid_content(value, field):
    """Validate, but never strip or normalize, a content string."""
    if not isinstance(value, str) or not value.strip():
        raise ValueError(f"{field} must be a nonempty string")
    if "\x00" in value:
        raise ValueError(f"{field} contains a NUL character")
    try:
        value.encode("utf-8", errors="strict")
    except UnicodeEncodeError as exc:
        raise ValueError(f"{field} contains an invalid Unicode scalar") from exc
    return value


def render_pair(obj):
    """Use identical framing for rich records and two-turn message records."""
    if not isinstance(obj, dict):
        raise ValueError("JSONL record must be an object")
    if "text" in obj or ("messages" in obj and ("prompt" in obj or "answer" in obj)):
        raise ValueError("ambiguous or unsupported supervised schema")
    if "messages" in obj:
        messages = obj["messages"]
        if (not isinstance(messages, list) or len(messages) != 2
                or any(not isinstance(message, dict) for message in messages)
                or [message.get("role") for message in messages] != ["user", "assistant"]):
            raise ValueError("only a complete two-turn user/assistant pair is supported; "
                             "system, tool and multi-turn conversations are unsupported")
        prompt = valid_content(messages[0].get("content"), "user content")
        answer = valid_content(messages[1].get("content"), "assistant content")
    elif "prompt" in obj and "answer" in obj:
        prompt = valid_content(obj["prompt"], "prompt")
        answer = valid_content(obj["answer"], "answer")
    else:
        raise ValueError("expected messages user/assistant or prompt/answer")

    record = PROMPT_PREFIX + prompt + PROMPT_SUFFIX + answer
    if record.count(RESPONSE_DELIMITER) != 1:
        raise ValueError("response delimiter 'ج: ' also occurs in message content")
    # Match the CLI's blank_line_records boundaries. In particular a prompt
    # ending in LF creates a blank line before the answer; a trailing answer
    # CR/LF would be discarded by the CLI, so reject rather than change it.
    if "\n\n" in record or "\n\r\n" in record or record.endswith(("\r", "\n")):
        raise ValueError("content cannot preserve one record with --record-mode blank-line; "
                         "embedded blank lines or trailing answer newlines are unsupported")
    return record


def publish_records(input_path, output_path, limit, extract, serialize):
    """Validate the selected input completely, then publish bytes exclusively."""
    if limit is not None and (type(limit) is not int or limit <= 0):
        raise ValueError("limit must be a positive integer when supplied")
    input_path, output_path = Path(input_path), Path(output_path)
    if os.path.lexists(output_path):
        raise FileExistsError(f"refusing to overwrite output: {output_path}")
    before = sha256_file(input_path)
    count = 0
    payload = bytearray()
    # Accept an explicit UTF-8 file BOM, including PowerShell-created JSONL.
    # newline='' avoids changing source line endings; JSON string data is exact.
    with input_path.open(encoding="utf-8-sig", errors="strict", newline="") as stream:
        for line_no, raw in enumerate(stream, 1):
            if not raw.strip():
                raise ValueError(f"{input_path}:{line_no}: blank JSONL record")
            try:
                text = extract(strict_json_loads(raw))
                payload.extend(serialize(text).encode("utf-8", errors="strict"))
            except (ValueError, UnicodeError) as exc:
                raise ValueError(f"{input_path}:{line_no}: {exc}") from exc
            count += 1
            if limit is not None and count == limit:
                break
    if count == 0:
        raise ValueError(f"{input_path}: empty input; no output published")
    if sha256_file(input_path) != before:
        raise ValueError("input changed during conversion; no output published")
    output_path.parent.mkdir(parents=True, exist_ok=True)
    publish_files([(output_path, bytes(payload))])
    return count


def build_corpus(input_path, output_path, limit=None):
    return publish_records(input_path, output_path, limit, render_pair,
                           lambda text: text + "\n\n")


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--limit", type=int, help="Convert only the first N records; later records are not validated")
    args = parser.parse_args()
    try:
        count = build_corpus(args.input, args.output, args.limit)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"SFT_CONVERSION_FAILED: {exc}\n")
    print(f"wrote={count} skipped=0 output={args.output}")
    print("record_mode=blank-line response_delimiter=" + json.dumps(RESPONSE_DELIMITER, ensure_ascii=False))


if __name__ == "__main__":
    main()
