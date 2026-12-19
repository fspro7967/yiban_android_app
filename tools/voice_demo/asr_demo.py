# -*- coding: utf-8 -*-
"""语音识别小demo：把一句话变成文字。

用法：
  python demo.py file <wav路径>      识别一个音频文件
  python demo.py mic [秒数]          从麦克风录一段（默认 5 秒）再识别
"""
import os
import sys

import numpy as np
import sherpa_onnx

MODEL_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "model")
SAMPLE_RATE = 16000


def build_recognizer():
    return sherpa_onnx.OfflineRecognizer.from_paraformer(
        paraformer=os.path.join(MODEL_DIR, "model.int8.onnx"),
        tokens=os.path.join(MODEL_DIR, "tokens.txt"),
        num_threads=2,
        sample_rate=SAMPLE_RATE,
        feature_dim=80,
        decoding_method="greedy_search",
    )


def read_wav(path):
    """读 PCM16 wav 成 float32 单声道（自己读，不依赖库的版本差异）。"""
    import wave as wavelib
    with wavelib.open(path, "rb") as w:
        sr = w.getframerate()
        ch = w.getnchannels()
        width = w.getsampwidth()
        raw = w.readframes(w.getnframes())
    if width != 2:
        raise ValueError("只支持 16 位 wav，这个是 %d 位" % (width * 8))
    data = np.frombuffer(raw, dtype=np.int16).astype(np.float32) / 32768.0
    if ch > 1:
        data = data.reshape(-1, ch).mean(axis=1)
    return sr, data


def recognize_file(rec, path):
    sr, samples = read_wav(path)
    if sr != SAMPLE_RATE:
        print("警告：采样率是 %d，模型要 16000，结果可能不准" % sr)
    stream = rec.create_stream()
    stream.accept_waveform(sr, samples)
    rec.decode_stream(stream)
    return stream.result.text


def recognize_mic(rec, seconds=5):
    import sounddevice as sd
    print("请说话……（%d 秒）" % seconds)
    audio = sd.rec(int(seconds * SAMPLE_RATE), samplerate=SAMPLE_RATE,
                   channels=1, dtype="float32")
    sd.wait()
    print("录完了，正在识别……")
    samples = np.squeeze(audio)
    stream = rec.create_stream()
    stream.accept_waveform(SAMPLE_RATE, samples)
    rec.decode_stream(stream)
    return stream.result.text


def main():
    if not os.path.exists(os.path.join(MODEL_DIR, "model.int8.onnx")):
        print("找不到模型，先确认 model 目录下有 model.int8.onnx 和 tokens.txt")
        return 1
    mode = sys.argv[1] if len(sys.argv) > 1 else "mic"
    print("加载模型……")
    rec = build_recognizer()
    print("模型加载完成\n")

    if mode == "file":
        if len(sys.argv) < 3:
            print("用法：python demo.py file <wav路径>")
            return 1
        text = recognize_file(rec, sys.argv[2])
    else:
        seconds = int(sys.argv[2]) if len(sys.argv) > 2 else 5
        text = recognize_mic(rec, seconds)

    print("\n识别结果：" + (text if text else "（什么都没听到）"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
