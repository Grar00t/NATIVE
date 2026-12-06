"""Conservative, offline record validation. Content is never rewritten silently."""
import hashlib
import json
import math
import re
import unicodedata
from collections import Counter


def strict_json(text):
    def pairs(items):
        result = {}
        for key, value in items:
            if key in result:
                raise ValueError("duplicate_json_key")
            result[key] = value
        return result
    def constant(value):
        raise ValueError("nonfinite_json_number:" + value)
    def finite_float(value):
        number = float(value)
        if not math.isfinite(number):
            constant(value)
        return number
    return json.loads(text, object_pairs_hook=pairs, parse_constant=constant,
                      parse_float=finite_float)


def identity(text):
    return unicodedata.normalize("NFC", text.replace("\r\n", "\n").replace("\r", "\n"))


def digest(value):
    return hashlib.sha256(value.encode("utf-8", errors="strict")).hexdigest()


def content_issues(text):
    issues = []
    if not isinstance(text, str):
        return ["non_string_content"]
    if not text.strip():
        return ["empty_content"]
    try:
        text.encode("utf-8", errors="strict")
    except UnicodeEncodeError:
        return ["invalid_unicode_scalar"]
    if "\ufffd" in text:
        issues.append("replacement_character")
    if re.search(r"[\x00-\x08\x0b\x0c\x0e-\x1f\x7f]", text):
        issues.append("control_character")
    if re.search(r"([^\s\d])\1{31,}", text):
        issues.append("repeated_character_run")
    words = text.split()
    if len(words) >= 24 and Counter(words).most_common(1)[0][1] / len(words) >= .75:
        issues.append("dominant_repeated_token")
    for width in (2, 3, 4, 5, 6):
        if len(words) < width * 8:
            continue
        repeats = 1
        previous = None
        for start in range(0, len(words) - width + 1, width):
            group = tuple(words[start:start + width])
            repeats = repeats + 1 if group == previous else 1
            previous = group
            if repeats >= 8:
                issues.append("repeated_token_sequence")
                break
        if "repeated_token_sequence" in issues:
            break
    if sum(text.count(x) for x in ("╪", "┘", "Ã", "Â", "Ø", "Ù")) >= 6:
        issues.append("possible_mojibake")
    return sorted(set(issues))


def lower_fields(record):
    """Resolve supported field aliases without silently replacing a field."""
    if not isinstance(record, dict):
        raise ValueError("record_not_object")
    lower = {}
    for key, value in record.items():
        if not isinstance(key, str):
            raise ValueError("non_string_field_name")
        name = key.lower()
        if name in lower:
            raise ValueError("ambiguous_case_alias")
        lower[name] = value
    return lower


def protection_prompts(record):
    """Read task prompts even when gold answers or SFT schemas are absent.

    User turns are protected independently of wrappers and assistant answers.
    Returned strings retain whitespace; callers validate before retaining text.
    """
    lower = lower_fields(record)
    found = []
    messages = lower.get("messages")
    if isinstance(messages, list):
        found.extend(m["content"] for m in messages if isinstance(m, dict)
                     and m.get("role") == "user" and isinstance(m.get("content"), str))
    for key in ("prompt", "inputs", "problem", "question"):
        if isinstance(lower.get(key), str):
            found.append(lower[key])
    if isinstance(lower.get("instruction"), str):
        prompt = lower["instruction"]
        if "input" in lower:
            if not isinstance(lower["input"], str):
                raise ValueError("non_string_input")
            if lower["input"]:
                prompt += "\n" + lower["input"]
        found.append(prompt)
    if not found:
        for key in ("input", "text", "cleantext"):
            if isinstance(lower.get(key), str):
                found.append(lower[key])
    return list(dict.fromkeys(found))


def canonical(record):
    """Return canonical messages/text, retaining all supported turns and wording."""
    lower = lower_fields(record)
    if "messages" in lower:
        messages = lower["messages"]
        if not isinstance(messages, list) or not messages:
            raise ValueError("empty_messages")
        clean = []
        for message in messages:
            if not isinstance(message, dict):
                raise ValueError("invalid_message")
            if set(message) - {"role", "content"}:
                raise ValueError("message_extra_fields_require_adapter")
            role = message.get("role")
            if role not in {"system", "user", "assistant"}:
                raise ValueError("unsupported_message_role")
            if not isinstance(message.get("content"), str):
                raise ValueError("non_string_content")
            clean.append({"role": role, "content": message["content"]})
        roles = [m["role"] for m in clean]
        dialog = roles[1:] if roles[0] == "system" else roles
        if not dialog or len(dialog) % 2 or dialog != ["user", "assistant"] * (len(dialog) // 2):
            raise ValueError("incomplete_or_misordered_conversation")
        return {"messages": clean}
    choices = [("instruction", "output"), ("instruction", "solution"),
               ("instruction", "answer"), ("prompt", "answer"),
               ("prompt", "response"), ("prompt", "completion"),
               ("inputs", "targets"), ("problem", "solution"),
               ("question", "answer"), ("question", "response")]
    for prompt_key, answer_key in choices:
        if prompt_key in lower and answer_key in lower:
            prompt, answer = lower[prompt_key], lower[answer_key]
            if not isinstance(prompt, str) or not isinstance(answer, str):
                raise ValueError("non_string_pair")
            if prompt_key == "instruction" and "input" in lower:
                if not isinstance(lower["input"], str):
                    raise ValueError("non_string_input")
                if lower["input"]:
                    prompt += "\n" + lower["input"]
            return {"messages": [{"role": "user", "content": prompt},
                                 {"role": "assistant", "content": answer}]}
    if "arabic" in lower and "english" in lower:
        if not isinstance(lower["arabic"], str) or not isinstance(lower["english"], str):
            raise ValueError("non_string_translation")
        return {"messages": [{"role": "user", "content": "ترجم إلى الإنجليزية:\n" + lower["arabic"]},
                             {"role": "assistant", "content": lower["english"]}]}
    for key in ("text", "cleantext"):
        if key in lower and isinstance(lower[key], str):
            return {"text": lower[key]}
    if "description_ar" in lower and "title_ar" in lower:
        # Audit identity only. Do not invent supervised labels for ticket records.
        return {"text": str(lower["title_ar"]) + "\n" + str(lower["description_ar"])}
    raise ValueError("unsupported_schema")


def texts(record):
    return [record["text"]] if "text" in record else [m["content"] for m in record["messages"]]


def canonical_keys(record):
    norm = ({"text": identity(record["text"])} if "text" in record else
            {"messages": [{"role": m["role"], "content": identity(m["content"])}
                          for m in record["messages"]]})
    key = digest(json.dumps(norm, sort_keys=True, ensure_ascii=False, separators=(",", ":")))
    prompts = (norm["messages"][:-1]
               if "messages" in norm else norm)
    prompt_key = digest(json.dumps(prompts, sort_keys=True, ensure_ascii=False, separators=(",", ":")))
    return key, prompt_key


def native_pair(record):
    messages = record.get("messages", [])
    if len(messages) != 2 or [m["role"] for m in messages] != ["user", "assistant"]:
        return None, "not_single_pair"
    prompt, answer = [m["content"] for m in messages]
    framed = "س: " + prompt + "\nج: " + answer
    if framed.count("ج: ") != 1:
        return None, "delimiter_collision"
    if "\n\n" in framed or "\n\r\n" in framed or framed.endswith(("\n", "\r")):
        return None, "blank_line_format_unrepresentable"
    return {"prompt": prompt, "answer": answer}, None
