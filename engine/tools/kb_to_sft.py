import argparse
import json
from pathlib import Path


def format_evidence(evidence_list: list) -> tuple[str, str]:
    ar_lines = []
    en_lines = []
    for item in evidence_list:
        ref = item.get("reference", "").strip()
        txt = item.get("text", "").strip()
        if ref and txt:
            ar_lines.append(f"- [{ref}]: {txt}")
            en_lines.append(f"- [{ref}]: {txt}")
        elif txt:
            ar_lines.append(f"- {txt}")
            en_lines.append(f"- {txt}")
    return "\n".join(ar_lines), "\n".join(en_lines)


def convert_records(records: list) -> list[dict]:
    sft_rows = []
    for rec in records:
        if not isinstance(rec, dict):
            continue

        kid = rec.get("knowledge_id", "").strip()
        en_title = rec.get("title", "").strip()
        ar_title = rec.get("arabic_title", "").strip()
        impl = rec.get("ruling", {}).get("implementation", "").strip()
        ar_ev, en_ev = format_evidence(rec.get("evidence", []))
        mapping = rec.get("assembly_mapping", {})
        rel = mapping.get("relation", "")
        weight = mapping.get("weight", "")

        # 1. سجل عربي (Arabic SFT pair)
        if ar_title:
            ar_answer_parts = []
            if ar_ev:
                ar_answer_parts.append(f"الأدلة والمراجع:\n{ar_ev}")
            if impl:
                ar_answer_parts.append(f"أمر التحقق التنفيذي:\n{impl}")
            if rel:
                ar_answer_parts.append(f"التصنيف البنيوي: {rel} (الوزن: {weight}) | المعرّف: {kid}")

            sft_rows.append({
                "messages": [
                    {"role": "user", "content": f"استخرج البيانات الموثقة حول: {ar_title}"},
                    {"role": "assistant", "content": "\n\n".join(ar_answer_parts)}
                ]
            })

        # 2. سجل إنجليزي (English SFT pair)
        if en_title:
            en_answer_parts = []
            if en_ev:
                en_answer_parts.append(f"Verified Evidence:\n{en_ev}")
            if impl:
                en_answer_parts.append(f"Verification Command:\n{impl}")
            if rel:
                en_answer_parts.append(f"Mapping: {rel} (weight: {weight}) | ID: {kid}")

            sft_rows.append({
                "messages": [
                    {"role": "user", "content": f"Extract documented timeline and logs for: {en_title}"},
                    {"role": "assistant", "content": "\n\n".join(en_answer_parts)}
                ]
            })

    return sft_rows


def main():
    parser = argparse.ArgumentParser(description="Convert structured knowledge JSON arrays to SFT messages JSONL.")
    parser.add_argument("--input", required=True, help="Input JSON file or directory containing .json files")
    parser.add_argument("--output", required=True, help="Output JSONL file path")
    parser.add_argument("--append", action="store_true", help="Append to output JSONL instead of overwriting")
    args = parser.parse_args()

    in_path = Path(args.input)
    files = sorted(in_path.glob("*.json")) if in_path.is_dir() else [in_path]

    all_rows = []
    for f in files:
        raw = f.read_text(encoding="utf-8-sig").strip()
        if not raw:
            continue
        data = json.loads(raw)
        if isinstance(data, dict):
            data = [data]
        if isinstance(data, list):
            all_rows.extend(convert_records(data))

    out_path = Path(args.output)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    mode = "a" if args.append else "w"
    with out_path.open(mode, encoding="utf-8", newline="\n") as out_f:
        for row in all_rows:
            out_f.write(json.dumps(row, ensure_ascii=False) + "\n")

    print(f"Done. files={len(files)} sft_records_written={len(all_rows)} -> {out_path}")


if __name__ == "__main__":
    main()
