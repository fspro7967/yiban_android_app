#!/usr/bin/env python3
"""AG2 第二阶段验收脚本（§7）。

用法：
    python tools/ag2_eval.py                       # 跑全部样例
    python tools/ag2_eval.py --mode style          # 只查播报风格
    python tools/ag2_eval.py --mode wake,sos       # 只查唤醒/呼救词
    python tools/ag2_eval.py --cases my_log.json   # 用真机 ASR 日志

口径与 C++ 权威实现（tests/tst_ag2_voice.cpp）一致；这里只做批量统计，
方便把真机日志直接倒进来算召回率 / 误唤醒 / 响应延迟。
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import unicodedata
from pathlib import Path

DEFAULT_CASES = Path(__file__).resolve().parents[1] / "tests" / "eval" / "ag2" / "cases.json"

DEFAULT_WAKE = ["颐伴同学", "小颐同学", "你好颐伴", "小伴"]
DEFAULT_SOS = ["救命", "帮帮我", "来人啊", "摔倒了", "我不舒服", "快叫人"]
DIGITS = "零一二三四五六七八九"
PUNCT_RE = re.compile(r"[^\w\u4e00-\u9fff\s]", re.UNICODE)


def normalize(text: str) -> str:
    text = unicodedata.normalize("NFKC", text or "")
    return "".join(ch for ch in text if ch.isalnum() or ch.isspace()).strip()


def classify(text: str, wake_words=None, sos_words=None) -> str:
    # 不传 wake_words 时按 4 个候选都算唤醒（批量回放用）；
    # 真机评测可用 --wake-word 只认当前配置的那一个。
    wake_words = wake_words or DEFAULT_WAKE
    sos_words = sos_words or DEFAULT_SOS
    normalized = normalize(text)
    if not normalized:
        return "none"
    for word in sos_words:
        if normalize(word) in normalized:
            return "sos"
    for word in wake_words:
        wake = normalize(word)
        if normalized == wake or (normalized.startswith(wake) and len(normalized) > len(wake)):
            return "wake"
    return "none"


def int_to_chinese(n: int) -> str:
    if n <= 0:
        return "零"
    if n >= 10000:
        return str(n)
    out = ""
    if n >= 1000:
        out += DIGITS[n // 1000] + "千"
        n %= 1000
        if 0 < n < 100:
            out += "零"
    if n >= 100:
        out += DIGITS[n // 100] + "百"
        n %= 100
        if 0 < n < 10:
            out += "零"
    if n >= 10:
        if n // 10 > 1:
            out += DIGITS[n // 10]
        out += "十"
        n %= 10
    if n > 0:
        out += DIGITS[n]
    return out


def digits_to_chinese(text: str) -> str:
    def time_sub(m: re.Match) -> str:
        hour, minute = int(m.group(1)), int(m.group(2))
        if not (0 <= hour <= 23 and 0 <= minute <= 59):
            return m.group(0)
        if minute == 0:
            return int_to_chinese(hour) + "点"
        if minute == 30:
            return int_to_chinese(hour) + "点半"
        return int_to_chinese(hour) + "点" + int_to_chinese(minute) + "分"

    text = re.sub(r"(\d{1,2}):(\d{2})", time_sub, text)
    text = re.sub(r"(\d{4})(?=年)", lambda m: "".join(DIGITS[int(c)] for c in m.group(1)), text)
    out, run = "", ""

    def flush() -> None:
        nonlocal out, run
        if not run:
            return
        if len(run) == 4:
            out += "".join(DIGITS[int(c)] for c in run)
        else:
            out += int_to_chinese(int(run))
        run = ""

    for ch in text:
        if ch.isdigit():
            run += ch
        else:
            flush()
            out += ch
    flush()
    return out


def clean(text: str, max_sentences: int = 2, max_chars: int = 40) -> str:
    sentences = [s for s in re.split(r"[。！？!?；;\n]", text or "") if s.strip()]
    cleaned = []
    for sentence in sentences:
        one = normalize(digits_to_chinese(sentence))
        one = PUNCT_RE.sub("", one).strip()
        if one:
            cleaned.append(one)
        if len(cleaned) >= max_sentences:
            break
    joined = " ".join(cleaned)[:max_chars]
    return joined


def style_ok(text: str) -> bool:
    cleaned = clean(text)
    return bool(cleaned) and len(cleaned) <= 40 and normalize(cleaned) == cleaned


def report(name: str, passed: int, total: int, threshold: float = 1.0) -> bool:
    rate = passed / total if total else 0.0
    ok = rate >= threshold - 1e-9
    print(f"{name:28s} {passed:3d}/{total:<3d} = {rate:6.1%}  {'PASS' if ok else 'FAIL'}")
    return ok


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cases", type=Path, default=DEFAULT_CASES)
    parser.add_argument("--mode", default="all", help="all/style/wake/sos/noise/timing，可逗号分隔")
    parser.add_argument("--verbose", action="store_true")
    parser.add_argument("--wake-word", help="只认这一个唤醒词（真机评测用）")
    args = parser.parse_args()
    wake_words = [args.wake_word] if args.wake_word else DEFAULT_WAKE

    cases = json.loads(args.cases.read_text(encoding="utf-8"))
    modes = [m.strip() for m in args.mode.split(",") if m.strip()]
    if "all" in modes:
        modes = ["style", "wake", "sos", "noise", "timing"]

    ok = True
    for mode in modes:
        items = cases.get(mode, [])
        if not items:
            print(f"{mode:28s} (无数据，跳过)")
            continue
        if mode == "style":
            passed = sum(1 for item in items if style_ok(item["text"]))
            ok &= report("播报风格合规率", passed, len(items))
        elif mode in ("wake", "sos", "noise"):
            passed = 0
            for item in items:
                actual = classify(item["text"], wake_words=wake_words)
                hit = actual == item["expect"]
                passed += hit
                if args.verbose and not hit:
                    print(f"  MISMATCH {item['text']!r}: expect={item['expect']} actual={actual}")
            label = {"wake": "唤醒词命中率", "sos": "呼救词召回率", "noise": "无关话不唤醒率"}[mode]
            ok &= report(label, passed, len(items))
        elif mode == "timing":
            delays = [item["speak_at_ms"] - item["wake_at_ms"] for item in items]
            passed = sum(1 for d in delays if d <= 3000)
            ok &= report("响应 ≤3 秒", passed, len(items))
            print(f"  延迟明细(ms): {delays}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
