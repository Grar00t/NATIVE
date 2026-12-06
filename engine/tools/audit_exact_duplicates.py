from __future__ import annotations

import argparse
import hashlib
from collections import Counter
from pathlib import Path


def normalize(line: str) -> str:
    return " ".join(line.strip().split())


def digest(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--top", type=int, default=30)
    args = parser.parse_args()

    if not args.input.is_file():
        raise SystemExit(f"input file not found: {args.input}")

    counts: Counter[str] = Counter()
    examples: dict[str, str] = {}
    total = 0
    empty = 0

    with args.input.open("r", encoding="utf-8", errors="strict") as handle:
        for raw in handle:
            text = normalize(raw)
            if not text:
                empty += 1
                continue
            key = digest(text)
            counts[key] += 1
            examples.setdefault(key, text)
            total += 1

    unique = len(counts)
    duplicate_occurrences = sum(n - 1 for n in counts.values() if n > 1)
    repeated_groups = sum(1 for n in counts.values() if n > 1)

    print(f"input={args.input}")
    print(f"nonempty_lines={total}")
    print(f"empty_lines={empty}")
    print(f"unique_normalized_lines={unique}")
    print(f"duplicate_occurrences={duplicate_occurrences}")
    print(f"repeated_groups={repeated_groups}")

    if total:
        print(f"duplicate_occurrence_fraction={duplicate_occurrences / total:.8f}")

    print("\nmost_repeated_lines:")
    for rank, (key, count) in enumerate(counts.most_common(args.top), start=1):
        if count < 2:
            break
        example = examples[key].replace("\n", " ")
        print(f"rank={rank} count={count} sha256={key} text={example[:240]!r}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())