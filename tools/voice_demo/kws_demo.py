# -*- coding: utf-8 -*-
"""唤醒词 demo：只有喊「小伴小伴」才醒来（本地识别，不联网、不上传声音）。

用法：
  python 唤醒词.py              用麦克风，一直待机
  python 唤醒词.py test 1.wav   用一段录音验证（不用说话）
"""
import os
import sys

import numpy as np
import sherpa_onnx

HERE = os.path.dirname(os.path.abspath(__file__))
KWS_DIR = os.path.join(HERE, "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01-mobile")
SAMPLE_RATE = 16000

# 关键词文件：拼音（空格分开的音素）+ @中文。想换唤醒词就改这一行。
KEYWORDS_FILE = os.path.join(HERE, "keywords_xy.txt")
KEYWORDS = [
    "x iǎo b àn x iǎo b àn @小伴小伴",
    "j iù m ìng @救命",
]


def write_keywords():
    with open(KEYWORDS_FILE, "w", encoding="utf-8") as f:
        f.write("\n".join(KEYWORDS) + "\n")


def build_kws():
    write_keywords()
    return sherpa_onnx.KeywordSpotter(
        tokens=os.path.join(KWS_DIR, "tokens.txt"),
        encoder=os.path.join(KWS_DIR, "encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx"),
        decoder=os.path.join(KWS_DIR, "decoder-epoch-12-avg-2-chunk-16-left-64.onnx"),
        joiner=os.path.join(KWS_DIR, "joiner-epoch-12-avg-2-chunk-16-left-64.int8.onnx"),
        num_threads=2,
        max_active_paths=4,
        keywords_file=KEYWORDS_FILE,
        keywords_score=1.0,
        keywords_threshold=0.10,
        num_trailing_blanks=1,
        provider="cpu",
    )


def feed(kws, stream, samples, flush=False):
    """把一段音频喂进去，返回命中的关键词（没命中返回空字符串）。

    flush=True 时在末尾补 0.5 秒静音：识别需要"一句话说完了"这个信号，
    直接喂一段音频不补静音，最后一个字会被吞掉。
    """
    if flush:
        samples = np.concatenate([samples, np.zeros(int(0.5 * SAMPLE_RATE), dtype=np.float32)])
    stream.accept_waveform(SAMPLE_RATE, samples)
    while kws.is_ready(stream):
        kws.decode_stream(stream)
    result = kws.get_result(stream)
    return result if isinstance(result, str) else ""


def read_wav(path):
    import wave as wavelib
    with wavelib.open(path, "rb") as w:
        sr, ch = w.getframerate(), w.getnchannels()
        raw = w.readframes(w.getnframes())
    data = np.frombuffer(raw, dtype=np.int16).astype(np.float32) / 32768.0
    if ch > 1:
        data = data.reshape(-1, ch).mean(axis=1)
    return sr, data


def main():
    test_mode = len(sys.argv) > 1 and sys.argv[1] == "test"
    print("加载唤醒词模型……")
    kws = build_kws()
    print("就绪。关键词：%s\n" % "、".join(k.split("@")[1] for k in KEYWORDS))

    if test_mode:
        wav = sys.argv[2] if len(sys.argv) > 2 else os.path.join(KWS_DIR, "test_wavs", "1.wav")
        sr, samples = read_wav(wav)
        stream = kws.create_stream()
        hit = feed(kws, stream, samples, flush=True)
        print("测试文件：%s" % os.path.basename(wav))
        print("命中：" + (hit if hit else "（没有命中任何关键词）"))
        return 0

    import sounddevice as sd
    stream = kws.create_stream()
    print("待机中，喊「小伴小伴」（Ctrl+C 退出）")
    try:
        while True:
            chunk = sd.rec(int(0.5 * SAMPLE_RATE), samplerate=SAMPLE_RATE,
                           channels=1, dtype="float32")
            sd.wait()
            samples = np.squeeze(chunk)
            hit = feed(kws, stream, samples)
            if hit:
                print("\n>>> 唤醒：%s  <<<\n" % hit)
                kws.reset_stream(stream)
    except KeyboardInterrupt:
        print("\n已退出")
    return 0


if __name__ == "__main__":
    sys.exit(main())
