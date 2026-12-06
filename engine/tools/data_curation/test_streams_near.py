import json
import pytest
from streams import records, sha256_file
from near import NearIndex


def test_bom_jsonl_and_bad_records(tmp_path):
    path = tmp_path / "input.jsonl"
    path.write_bytes(b'\xef\xbb\xbf{"prompt":"a","answer":"0"}\n\n{"a":1,"a":2}\n\xff\n')
    info = {}
    items = list(records(path, info))
    assert info["utf8_bom"] is True
    assert items[0][1]["answer"] == "0"
    assert items[1][2] == "blank_record"
    assert items[2][2].startswith("invalid_json:")
    assert items[3][2] == "invalid_utf8"
    assert len(sha256_file(path)) == 64


def test_disguised_array_is_explicit(tmp_path):
    path = tmp_path / "input.jsonl"
    path.write_text('[{"prompt":"one","answer":"two"}]', encoding="utf-8")
    info = {}
    assert len(list(records(path, info))) == 1
    assert info["container"] == "json_array_despite_jsonl_extension"


@pytest.mark.parametrize("prefix", [b"     ", b"\xef\xbb\xbf \r\n\t", b" " * 20000])
def test_array_after_bom_and_leading_whitespace(tmp_path, prefix):
    path = tmp_path / "input.jsonl"
    path.write_bytes(prefix + b'[{"prompt":"one","answer":"two"}]')
    info = {}
    rows = list(records(path, info))
    assert len(rows) == 1 and rows[0][1]["prompt"] == "one"
    assert info["container"] == "json_array_despite_jsonl_extension"
    assert info["utf8_bom"] is prefix.startswith(b"\xef\xbb\xbf")


def test_csv_embedded_newlines_and_empty_input(tmp_path):
    path = tmp_path / "input.csv"
    path.write_text('instruction,input,solution\n"a\nb",,0\n', encoding="utf-8", newline="")
    row = list(records(path, {}))[0]
    assert row[1] == {"instruction": "a\nb", "input": "", "solution": "0"}
    assert row[2] is None


def test_csv_preserves_embedded_crlf(tmp_path):
    path = tmp_path / "crlf.csv"
    path.write_bytes(b'instruction,input,solution\r\n"a\r\nb",,0\r\n')
    row = list(records(path, {}))[0]
    assert row[1]["instruction"] == "a\r\nb"


def test_near_does_not_merge_different_numbers():
    index = NearIndex()
    prefix = "Describe the allocation for the following network and give the exact address and prefix "
    assert index.add(1, prefix + "10.0.0.1 24") == []
    assert index.add(2, prefix + "10.0.0.2 24") == []
    assert index.add(3, prefix + "10.0.0.1 24") == [(1, 1.0)]


def test_near_preserves_diacritic_difference():
    from near import sketch
    assert sketch("عَلَم " * 20) != sketch("علم " * 20)
