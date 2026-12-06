import json
import pytest
from quality import canonical, canonical_keys, content_issues, identity, native_pair, protection_prompts, strict_json


@pytest.mark.parametrize("text", ['{"a":1,"a":2}', '{"a":NaN}', '{"a":Infinity}', '{'])
def test_strict_json_rejects_corruption(text):
    with pytest.raises(ValueError):
        strict_json(text)


@pytest.mark.parametrize("answer", ["0", "10", "نعم", "false", "{}"])
def test_short_answers_are_not_empty(answer):
    data = canonical({"instruction": "أجب", "input": "", "output": answer})
    assert data["messages"][1]["content"] == answer
    assert content_issues(answer) == []


def test_unicode_and_content_preservation():
    answer = "آمَنَ إِنْسَانٌ"
    data = canonical({"prompt": "  سؤال؟", "answer": answer})
    assert data["messages"][0]["content"] == "  سؤال؟"
    assert data["messages"][1]["content"] == answer
    assert identity("ا\u0653") == "آ"
    assert identity("عَلَم") != identity("علم")
    assert identity("أ") != identity("ا")


def test_metadata_does_not_evade_dedup():
    first = canonical({"prompt": "سؤال", "answer": "نعم", "id": 1})
    second = canonical({"prompt": "سؤال", "answer": "نعم", "id": 9})
    assert canonical_keys(first) == canonical_keys(second)
    different = canonical({"prompt": "سؤال", "answer": "لا"})
    assert canonical_keys(first)[1] == canonical_keys(different)[1]
    assert canonical_keys(first)[0] != canonical_keys(different)[0]


def test_repetition_and_invalid_unicode():
    assert "dominant_repeated_token" in content_issues("كلمة " * 30)
    assert "repeated_token_sequence" in content_issues("هذا نص مكرر " * 12)
    assert "control_character" in content_issues("hello\x00world")
    assert "invalid_unicode_scalar" in content_issues("\ud800")
    assert "replacement_character" in content_issues("bad\ufffd")
    assert content_issues("111111111111111111111111111111111111") == []


def test_multiturn_retained_not_silently_flattened():
    data = {"messages": [{"role": "system", "content": "دقيق"},
                         {"role": "user", "content": "سؤال"},
                         {"role": "assistant", "content": "جواب"}]}
    assert canonical(data) == data
    assert native_pair(data)[1] == "not_single_pair"


@pytest.mark.parametrize("messages", [[], [{"role": "user", "content": "x"}],
    [{"role": "tool", "content": "x"}], [{"role": "assistant", "content": "x"},
    {"role": "user", "content": "y"}]])
def test_incomplete_conversations_rejected(messages):
    with pytest.raises(ValueError):
        canonical({"messages": messages})


def test_blank_lines_preserved_but_native_export_rejected():
    data = canonical({"prompt": "code", "answer": "def f():\n\n    return 0"})
    assert data["messages"][1]["content"] == "def f():\n\n    return 0"
    assert native_pair(data)[1] == "blank_line_format_unrepresentable"


def test_native_short_pair():
    data = canonical({"prompt": "كم؟", "answer": "0"})
    assert native_pair(data) == ({"prompt": "كم؟", "answer": "0"}, None)


def test_numina_uses_solution_not_unknown_answer():
    data = canonical({"problem": "p", "answer": "unknown", "solution": "proof"})
    assert data["messages"][1]["content"] == "proof"


@pytest.mark.parametrize("value", [0, False, [], None])
def test_falsey_nonstring_input_is_not_lost(value):
    with pytest.raises(ValueError, match="non_string_input"):
        canonical({"instruction": "p", "input": value, "output": "a"})


def test_multiturn_prior_answer_remains_part_of_prompt_identity():
    first = {"messages": [{"role": "user", "content": "x"},
                          {"role": "assistant", "content": "prior answer"},
                          {"role": "user", "content": "why"},
                          {"role": "assistant", "content": "final"}]}
    second = json.loads(json.dumps(first))
    second["messages"][1]["content"] = "different context"
    assert canonical_keys(first)[1] != canonical_keys(second)[1]


def test_identity_preserves_meaningful_whitespace():
    plain = canonical({"prompt": "complete", "answer": "return 0"})
    indented = canonical({"prompt": "complete", "answer": "    return 0"})
    trailing = canonical({"prompt": "complete", "answer": "return 0 "})
    assert identity("  a\r\nb\r") == "  a\nb\n"
    assert canonical_keys(plain)[0] != canonical_keys(indented)[0]
    assert canonical_keys(plain)[0] != canonical_keys(trailing)[0]


@pytest.mark.parametrize("record", [
    {"prompt": "first", "Prompt": "second", "answer": "a"},
    {"text": "first", "Text": "second"},
    {"messages": [], "Messages": []},
])
def test_case_alias_conflicts_are_rejected(record):
    with pytest.raises(ValueError, match="ambiguous_case_alias"):
        canonical(record)
    with pytest.raises(ValueError, match="ambiguous_case_alias"):
        protection_prompts(record)


def test_protection_prompts_do_not_require_gold_answers():
    assert protection_prompts({"prompt": "heldout", "instruction_id_list": []}) == ["heldout"]
    assert protection_prompts({"instruction": "solve", "input": "this"}) == ["solve\nthis"]
    assert protection_prompts({"messages": [{"role": "system", "content": "wrapper"},
                                             {"role": "user", "content": "heldout", "thinking": ""}]}) == ["heldout"]
