#!/home/user/router-venv/bin/python
#!/usr/bin/env python3
# router_full.py - راوتر NIYAH مع تحقق صارم قبل أي تنفيذ
import os, sys, json, re, subprocess, hashlib, pathlib

BASE = "/home/user/qwen-base"
ADAPTER = "/home/user/router-output-v17/niyah-run/adapter"
NATIVE = "/home/user/Projects/NATIVE"
TOK = f"{NATIVE}/build/engine/niyah_train_fixture.tok"
CKPT = "/home/user/niyah-local/checkpoints/niyah_cap128.ckpt"

ALLOWED_ALIGN = (1, 2, 4, 8, 16, 32, 64)
ARENA_CAP = 1024
ALLOWED_OPS = ("addmul", "range", "arena", "bits", "none", "check_sha256", "list", "run", "train")

_model = None
_tok = None

def _load_model():
    global _model, _tok
    if _model is not None:
        return _model, _tok
    import torch
    from transformers import AutoModelForCausalLM, AutoTokenizer
    from peft import PeftModel
    _tok = AutoTokenizer.from_pretrained(BASE)
    base = AutoModelForCausalLM.from_pretrained(BASE, dtype=torch.float32)
    _model = PeftModel.from_pretrained(base, ADAPTER)
    _model.eval()
    return _model, _tok

def _is_int(x):
    return isinstance(x, int) and not isinstance(x, bool)

def parse_tool_call(text):
    if not isinstance(text, str):
        return {"error": "NOT_STR"}
    m = re.search(r"<tool_call>(.*?)</tool_call>", text, re.S)
    if not m:
        return None
    try:
        j = json.loads(m.group(1))
    except Exception:
        return {"error": "BAD_JSON"}
    if not isinstance(j, dict):
        return {"error": "NOT_DICT"}
    op = j.get("op")
    if op not in ALLOWED_OPS:
        return {"error": "UNKNOWN_OP"}
    args = j.get("args")
    # --- ops الجديدة: تحقق صارم عدد + ترتيب + نوع ---
    if op == "addmul":
        if not isinstance(args, list) or len(args) != 3 or not all(_is_int(x) for x in args):
            return {"error": "ADDMUL_LEN"}
    elif op == "range":
        # [limit, step]
        if not isinstance(args, list) or len(args) != 2 or not all(_is_int(x) for x in args):
            return {"error": "RANGE_LEN"}
        limit, step = args
        if limit <= 0 or step <= 0:
            return {"error": "RANGE_NONPOSITIVE"}
        if limit <= step:
            return {"error": "RANGE_ORDER"}
    elif op == "arena":
        # [cursor, size, align, capacity]
        if not isinstance(args, list) or len(args) != 4 or not all(_is_int(x) for x in args):
            return {"error": "ARENA_LEN"}
        cursor, size, align, cap = args
        if align not in ALLOWED_ALIGN:
            return {"error": "ARENA_ALIGN"}
        if cap != ARENA_CAP:
            return {"error": "ARENA_CAP"}
        if not (0 <= cursor < cap):
            return {"error": "ARENA_CURSOR"}
        if size < 0:
            return {"error": "ARENA_SIZE"}
    elif op == "bits":
        if not isinstance(args, list) or len(args) != 3 or not all(_is_int(x) for x in args):
            return {"error": "BITS_LEN"}
    elif op == "none":
        if not isinstance(args, list) or len(args) != 0:
            return {"error": "NONE_LEN"}
    # --- ops القديمة: تحقق نوع فقط، بدون تنفيذ حر ---
    elif op == "check_sha256":
        if not (isinstance(args, str) or (isinstance(args, list) and len(args) == 1 and isinstance(args[0], str))):
            return {"error": "SHA_ARGS"}
    elif op == "list":
        if not (isinstance(args, str) or (isinstance(args, list) and len(args) == 1 and isinstance(args[0], str))):
            return {"error": "LIST_ARGS"}
    elif op == "run":
        if not isinstance(args, str) and not isinstance(args, list):
            return {"error": "RUN_ARGS"}
    elif op == "train":
        # train يقرأ ctx/embed/steps من الحقول، مو من args
        for k in ("ctx", "embed", "steps"):
            if k in j and not _is_int(j[k]):
                return {"error": f"TRAIN_{k}"}
    return {"op": op, "args": args, "ctx": j.get("ctx"), "embed": j.get("embed"), "steps": j.get("steps")}

def do_bits(args):
    val, mask, shift = int(args[0]), int(args[1]), int(args[2])
    if shift < 0 or shift > 64:
        return {"error": "BITS_SHIFT"}
    return (val & mask) << shift

def do_addmul(args):
    a, b, c = args
    return a * b + c

def do_range(args):
    limit, step = args
    return (limit + step - 1) // step

def do_arena(args):
    cursor, size, align, cap = args
    aligned = ((cursor + align - 1) // align) * align
    if aligned + size > cap:
        return {"error": "ARENA_OVERFLOW", "aligned": aligned}
    return aligned

def dispatch(call):
    if call is None:
        return {"error": "NO_TOOL_CALL"}
    if "error" in call:
        print(f"REJECT {call['error']} call={call}")
        return call
    op, args = call["op"], call.get("args")
    print(f"DISPATCH op={op} call={call}")
    if op == "addmul":
        r = do_addmul(args)
        print(r)
        return {"op": op, "args": args, "result": r}
    if op == "range":
        r = do_range(args)
        print(r)
        return {"op": op, "args": args, "result": r}
    if op == "arena":
        r = do_arena(args)
        print(r)
        return {"op": op, "args": args, "result": r} if not (isinstance(r, dict) and "error" in r) else {"op": op, "args": args, **r}
    if op == "bits":
        r = do_bits(args)
        print(r)
        return {"op": op, "args": args, "result": r} if not (isinstance(r, dict) and "error" in r) else {"op": op, "args": args, **r}
    if op == "none":
        print("NO_TOOL")
        return {"op": op, "args": [], "result": "NO_TOOL"}
    if op == "check_sha256":
        p = args[0] if isinstance(args, list) else args
        h = hashlib.sha256(pathlib.Path(p).read_bytes()).hexdigest()
        print(h, p)
        return {"op": op, "args": p, "result": h}
    if op == "list":
        p = args if isinstance(args, str) else args[0]
        out = subprocess.run(["ls", "-lh", p], capture_output=True, text=True).stdout
        print(out)
        return {"op": op, "args": p, "result": out}
    if op == "run":
        parts = str(args).split() if isinstance(args, str) else [str(x) for x in args]
        prompt = parts[1] if len(parts) > 1 else "Read"
        n = parts[2] if len(parts) > 2 else "32"
        if not n.isdigit():
            return {"error": "RUN_N"}
        cmd = [f"{NATIVE}/build/engine/niyah", "run", "--tokenizer", TOK, "--checkpoint", CKPT, "--prompt", prompt, "--max-new-tokens", n, "--seed", "1", "--temperature", "0"]
        print("CMD:", " ".join(cmd))
        out = subprocess.run(cmd, capture_output=True, text=True, cwd=NATIVE).stdout
        print(out)
        return {"op": op, "result": out}
    if op == "train":
        ctx = str(call.get("ctx") or 128); embed = str(call.get("embed") or 32); steps = str(call.get("steps") or 200)
        if not (ctx.isdigit() and embed.isdigit() and steps.isdigit()):
            return {"error": "TRAIN_NUM"}
        cmd = [f"{NATIVE}/build/engine/niyah-train", "new", "--tokenizer", TOK, "--shard", f"{NATIVE}/build/engine/niyah_train_fixture.srd", "--checkpoint-out", "/home/user/niyah-local/checkpoints/niyah_router_train.ckpt", "--cursor-out", "/home/user/niyah-local/checkpoints/niyah_router_train.cursor", "--updates", steps, "--batch-size", "1", "--accumulation-steps", "1", "--model-seed", "42", "--data-seed", "7", "--context-length", ctx, "--embedding-dim", embed, "--layers", "1", "--heads", "2", "--kv-heads", "1", "--ffn-hidden-dim", "16", "--rms-norm-eps", "0.00001", "--tie-word-embeddings", "1", "--learning-rate", "0.001", "--beta1", "0.9", "--beta2", "0.999", "--epsilon", "0.00000001", "--weight-decay", "0.0", "--max-grad-norm", "1.0", "--backend", "cpu"]
        print("CMD:", " ".join(cmd))
        out = subprocess.run(cmd, capture_output=True, text=True, cwd=NATIVE).stdout
        print(out)
        return {"op": op, "result": out}
    return {"error": "UNKNOWN_OP"}

def route(text, has_source_chunks=False):
    call = parse_tool_call(text)
    if call is not None:
        if "error" in call:
            return {"reject": True, "reason": call["error"], "call": call}
        return {"tool_call": call, "exec": dispatch(call)}
    if "UNVERIFIED_IN_SOURCE_CHUNKS" in text and not has_source_chunks:
        return {"reject": True, "reason": "UNVERIFIED_WITHOUT_SOURCE"}
    if has_source_chunks:
        return {"answer": text, "mode": "retrieved"}
    return {"answer": text, "mode": "free"}

def router(prompt):
    import torch
    model, tok = _load_model()
    msgs = [{"role": "system", "content": "SYSTEM You are NIYAH ENGINE. No thinking loops. Direct responses. Cold, technical. English + Gulf Arabic. If a fact is not in the input, output UNVERIFIED_IN_SOURCE_CHUNKS. For tool routing, output valid JSON only. No marketing language."}, {"role": "user", "content": prompt}]
    text = tok.apply_chat_template(msgs, tokenize=False, add_generation_prompt=True)
    inputs = tok(text, return_tensors="pt").to(model.device)
    with torch.no_grad():
        out = model.generate(**inputs, max_new_tokens=128, do_sample=False, pad_token_id=tok.eos_token_id)
    gen = tok.decode(out[0][inputs["input_ids"].shape[1]:], skip_special_tokens=True)
    print(f"RAW: {gen}")
    call = parse_tool_call(gen)
    if call is None:
        print("no tool_call")
        return None
    return dispatch(call)

def selftest():
    cases = [
        ('<tool_call>{"op":"range","args":[1,99]}</tool_call>', "RANGE_ORDER"),
        ('<tool_call>{"op":"range","args":[9,250]}</tool_call>', "RANGE_ORDER"),
        ('<tool_call>{"op":"range","args":[999,11]}</tool_call>', 91),
        ('<tool_call>{"op":"arena","args":[1024,50]}</tool_call>', "ARENA_LEN"),
        ('<tool_call>{"op":"arena","args":[200,16,1024,16]}</tool_call>', "ARENA_ALIGN"),
        ('<tool_call>{"op":"arena","args":[777,33,4,1024]}</tool_call>', 780),
        ('<tool_call>{"op":"addmul","args":[3,4,5]}</tool_call>', 17),
        ('<tool_call>{"op":"bits","args":[317,39914,5]}</tool_call>', 9472),
        ('<tool_call>{"op":"bits","args":[36265,47233,0]}</tool_call>', 34945),
        ('<tool_call>{"op":"none","args":[]}</tool_call>', "NO_TOOL"),
        ('<tool_call>{"op":"bits","args":[52407,20249,1]}</tool_call>', 38946),
        ('<tool_call>{"op":"bits","args":[317,39914,5]}</tool_call>', 9472),
        ('UNVERIFIED_IN_SOURCE_CHUNKS', "UNVERIFIED_WITHOUT_SOURCE"),
    ]
    ok = 0
    for text, exp in cases:
        r = route(text, has_source_chunks=False)
        got = r.get("reason") or (r.get("exec", {}).get("result") if "exec" in r else None)
        # route تستدعي dispatch وتطبع - النتيجة في exec
        status = "PASS" if got == exp else "FAIL"
        if status == "PASS":
            ok += 1
        print(f"{status} IN={text} GOT={got} EXP={exp}")
    print(f"SELFTEST {ok}/{len(cases)}")

if __name__ == "__main__":
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--text", default=None)
    ap.add_argument("--has-source", action="store_true")
    ap.add_argument("prompt", nargs="*", help="prompt حر")
    a = ap.parse_args()
    if a.selftest:
        selftest()
    elif a.text is not None:
        print(json.dumps(route(a.text, has_source_chunks=a.has_source), ensure_ascii=False, indent=2))
    else:
        prompt = " ".join(a.prompt) if a.prompt else sys.stdin.read().strip()
        call = router(prompt)
        if call:
            print(json.dumps(call, ensure_ascii=False))
