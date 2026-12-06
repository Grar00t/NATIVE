import pytest
from array_reader import array_records


def test_array_streams_unicode_across_small_chunks(tmp_path):
    path = tmp_path / "large.json"
    path.write_text('\ufeff   [ {"a":"عَلَم"}, {"b":10}, 12345 ]  ', encoding="utf-8")
    assert list(array_records(path, chunk_chars=3)) == [{"a": "عَلَم"}, {"b": 10}, 12345]


@pytest.mark.parametrize("text", ['[{"a":1,"a":2}]', '[NaN]', '[{}', '[{},]', '[{}]garbage', '[{} {}]'])
def test_array_rejects_corruption(tmp_path, text):
    path = tmp_path / "broken.json"
    path.write_text(text, encoding="utf-8")
    with pytest.raises(ValueError):
        list(array_records(path, chunk_chars=2))


def test_record_memory_limit(tmp_path):
    path = tmp_path / "large.json"
    path.write_text('["' + 'x' * 100 + '"]', encoding="utf-8")
    with pytest.raises(ValueError, match="limit"):
        list(array_records(path, chunk_chars=7, max_record_chars=50))
