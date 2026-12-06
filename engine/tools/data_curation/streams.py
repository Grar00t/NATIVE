"""Local dataset readers with per-record errors and explicit container reporting."""
import csv
import hashlib
from pathlib import Path
from array_reader import array_records
from quality import strict_json


def sha256_file(path):
    h = hashlib.sha256()
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(4 * 1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def records(path, info):
    path = Path(path)
    if path.suffix.lower() == ".parquet":
        import pyarrow.parquet as pq
        source = pq.ParquetFile(path)
        info["container"] = "parquet"
        info["declared_rows"] = source.metadata.num_rows
        info["columns"] = source.schema_arrow.names
        row = 0
        for batch in source.iter_batches(batch_size=128):
            for item in batch.to_pylist():
                row += 1
                yield row, item, None
        return
    if path.suffix.lower() == ".csv":
        csv.field_size_limit(32 * 1024 * 1024)
        info["container"] = "csv"
        with path.open(encoding="utf-8-sig", errors="strict", newline="") as stream:
            reader = csv.DictReader(stream, strict=True)
            info["columns"] = reader.fieldnames
            for index, item in enumerate(reader, 1):
                error = "csv_column_count" if None in item or None in item.values() else None
                yield index, item, error
        return
    with path.open("rb") as stream:
        info["utf8_bom"] = stream.read(3) == b"\xef\xbb\xbf"
        stream.seek(3 if info["utf8_bom"] else 0)
        first = b""
        for block in iter(lambda: stream.read(8192), b""):
            nonspace = block.lstrip(b" \r\n\t")
            if nonspace:
                first = nonspace[:1]
                break
    if first == b"[":
        info["container"] = "json_array_despite_jsonl_extension" if path.suffix.lower() == ".jsonl" else "json_array"
        info["array_reader"] = "bounded_incremental_strict_json"
        for row, item in enumerate(array_records(path), 1):
            yield row, item, None
        return
    info["container"] = "jsonl"
    with path.open("rb") as stream:
        for row, raw in enumerate(stream, 1):
            try:
                line = raw.decode("utf-8-sig" if row == 1 else "utf-8", errors="strict")
                if not line.strip():
                    yield row, None, "blank_record"
                elif len(raw) > 32 * 1024 * 1024:
                    yield row, None, "record_exceeds_reader_limit"
                else:
                    yield row, strict_json(line), None
            except (ValueError, UnicodeError) as exc:
                yield row, None, "invalid_utf8" if isinstance(exc, UnicodeError) else "invalid_json:" + str(exc)[:100]
