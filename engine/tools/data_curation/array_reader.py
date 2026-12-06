"""Bounded incremental reader for local top-level JSON arrays."""
import json
from pathlib import Path
from quality import strict_json


def array_records(path, chunk_chars=1024 * 1024, max_record_chars=32 * 1024 * 1024):
    decoder = json.JSONDecoder()
    with Path(path).open(encoding="utf-8-sig", errors="strict") as stream:
        buffer = ""
        eof = False

        def fill():
            nonlocal buffer, eof
            text = stream.read(chunk_chars)
            eof = not text
            buffer += text

        def whitespace():
            nonlocal buffer
            while True:
                buffer = buffer.lstrip(" \t\r\n")
                if buffer or eof:
                    return
                fill()

        whitespace()
        if not buffer.startswith("["):
            raise ValueError("expected_json_array")
        buffer = buffer[1:]
        whitespace()
        first = True
        while not buffer.startswith("]"):
            if not first:
                if not buffer.startswith(","):
                    raise ValueError("json_array_missing_comma")
                buffer = buffer[1:]
                whitespace()
                if buffer.startswith("]"):
                    raise ValueError("json_array_trailing_comma")
            while True:
                try:
                    _, end = decoder.raw_decode(buffer)
                    # A scalar ending exactly at a chunk edge may continue.
                    if end == len(buffer) and not eof:
                        fill()
                        continue
                    item = strict_json(buffer[:end])
                    break
                except json.JSONDecodeError:
                    if eof:
                        raise ValueError("json_array_truncated_or_invalid")
                    if len(buffer) > max_record_chars:
                        raise ValueError("json_array_record_exceeds_limit")
                    fill()
            if end > max_record_chars:
                raise ValueError("json_array_record_exceeds_limit")
            yield item
            buffer = buffer[end:]
            first = False
            whitespace()
            if eof and not buffer:
                raise ValueError("json_array_missing_close")
        buffer = buffer[1:]
        whitespace()
        if buffer:
            raise ValueError("json_array_trailing_content")
