# -*- coding: utf-8 -*-
"""把合成好的 WAV 拼成一个可以直接发给组员的试听页（音频内嵌，单文件）。

用法：python3 make_page.py <音频目录> <sentences.txt> <输出.html>
各声音先统一响度，免得谁响谁显得好听；名字先藏起来，听完再揭晓。
"""
import array
import base64
import csv
import io
import json
import math
import os
import random
import sys
import wave

NAMES = {
    "matcha": "Matcha 女声（App 在用）",
    "old-chat": "旧 · 聊天回话（aishell3，0 号）",
    "old-alarm": "旧 · 到点提醒（aishell3，34 号）",
    "kokoro-f1": "Kokoro 女声 1（3 号）",
    "kokoro-f2": "Kokoro 女声 2（20 号）",
    "kokoro-m1": "Kokoro 男声 1（58 号）",
    "kokoro-m2": "Kokoro 男声 2（70 号）",
}
TARGET_RMS = 0.08   # 约 -22 dBFS


def levelled(path):
    """统一响度后的 WAV 字节。只算有声部分，停顿多少不影响。"""
    with wave.open(path) as w:
        if w.getsampwidth() != 2 or w.getnchannels() != 1:
            raise SystemExit("不是 16 位单声道：" + path)
        rate = w.getframerate()
        pcm = array.array("h", w.readframes(w.getnframes()))
    step = max(1, rate // 50)
    powers = [sum(s * s for s in pcm[i:i + step]) / step for i in range(0, len(pcm) - step + 1, step)]
    top = max(powers, default=0)
    voiced = [p for p in powers if p > top * 0.001]
    if voiced and top > 0:
        rms = math.sqrt(sum(voiced) / len(voiced)) / 32768
        peak = max(abs(s) for s in pcm) / 32768
        gain = min(TARGET_RMS / rms, 0.98 / peak)
        pcm = array.array("h", (int(round(s * gain)) for s in pcm))
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm.tobytes())
    return buf.getvalue()


def main():
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    out_dir, sentences_path, html_path = sys.argv[1:4]
    with open(sentences_path, encoding="utf-8") as f:
        sentences = [l.strip() for l in f if l.strip()]
    with open(os.path.join(out_dir, "results.tsv"), encoding="utf-8") as f:
        rows = list(csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE))
    voices = {}
    for r in rows:
        v = voices.setdefault(r["voice"], {"name": NAMES.get(r["voice"], r["voice"]),
                                           "rate": int(r["sample_rate"]), "clips": {}})
        wav = levelled(os.path.join(out_dir, "%s_%s.wav" % (r["voice"], r["sentence"])))
        v["clips"][int(r["sentence"]) - 1] = {
            "src": "data:audio/wav;base64," + base64.b64encode(wav).decode(),
            "sec": float(r["audio_s"]), "ms": float(r["synth_ms"]), "asr": r["asr"]}
    order = list(voices.values())
    random.Random(20261226).shuffle(order)      # 固定顺序，大家手里的编号一致
    data = json.dumps({"sentences": sentences, "voices": order}, ensure_ascii=False).replace("</", "<\\/")
    here = os.path.dirname(os.path.abspath(__file__))
    with open(os.path.join(here, "page.html"), encoding="utf-8") as f:
        page = f.read().replace("/*DATA*/null", data)
    with open(html_path, "w", encoding="utf-8") as f:
        f.write(page)

    print("\n采样率(Hz)  合成耗时/音频时长  声音")
    for v in voices.values():
        clips = v["clips"].values()
        ratio = sum(c["ms"] for c in clips) / 1000 / sum(c["sec"] for c in clips)
        print("%9d  %17.2f  %s" % (v["rate"], ratio, v["name"]))
    print("\n试听页：%s（%.1f MB）" % (html_path, os.path.getsize(html_path) / 1e6))


if __name__ == "__main__":
    main()
