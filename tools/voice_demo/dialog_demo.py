# -*- coding: utf-8 -*-
"""语音链路完整闭环 demo —— 将来 VoiceVM 要做的就是这个。

流程：
  1. 待机：一直短录音，听到"小伴"才醒（唤醒词）
  2. 醒来：念一句"我在"（语音合成）
  3. 听话：录 5 秒，识别成文字（语音识别）
  4. 回应：把这句话念回来（语音合成）

用法：
  python 对话.py              用麦克风跑（要有人说话）
  python 对话.py test         用自带录音模拟一次（不用说话，验证流程）
"""
import os
import sys
import time

import numpy as np
import sounddevice as sd
import sherpa_onnx

HERE = os.path.dirname(os.path.abspath(__file__))
ASR_DIR = os.path.join(HERE, "model")
TTS_DIR = os.path.join(HERE, "tts-model")
SAMPLE_RATE = 16000
WAKE_WORDS = ("小伴", "小半", "小便", "小办", "小宝")


# ---------------- 语音识别
def build_asr():
    return sherpa_onnx.OfflineRecognizer.from_paraformer(
        paraformer=os.path.join(ASR_DIR, "model.int8.onnx"),
        tokens=os.path.join(ASR_DIR, "tokens.txt"),
        num_threads=2, sample_rate=SAMPLE_RATE, feature_dim=80,
        decoding_method="greedy_search",
    )


def asr(rec, samples, sample_rate=SAMPLE_RATE):
    stream = rec.create_stream()
    stream.accept_waveform(sample_rate, samples)
    rec.decode_stream(stream)
    return stream.result.text


# ---------------- 语音合成
def build_tts():
    return sherpa_onnx.OfflineTts(sherpa_onnx.OfflineTtsConfig(
        model=sherpa_onnx.OfflineTtsModelConfig(
            vits=sherpa_onnx.OfflineTtsVitsModelConfig(
                model=os.path.join(TTS_DIR, "model.onnx"),
                lexicon=os.path.join(TTS_DIR, "lexicon.txt"),
                tokens=os.path.join(TTS_DIR, "tokens.txt"),
            ),
            num_threads=2,
        ),
        max_num_sentences=1,
    ))


def say(tts, text):
    print("  它说：" + text)
    audio = tts.generate(text, sid=0, speed=1.0)
    sd.play(audio.samples, audio.sample_rate)
    sd.wait()


# ---------------- 录音
def record(seconds):
    audio = sd.rec(int(seconds * SAMPLE_RATE), samplerate=SAMPLE_RATE,
                   channels=1, dtype="float32")
    sd.wait()
    return np.squeeze(audio)


def has_wake_word(text):
    return any(w in text for w in WAKE_WORDS)


def main():
    test_mode = len(sys.argv) > 1 and sys.argv[1] == "test"
    print("加载模型……")
    rec = build_asr()
    tts = build_tts()
    print("就绪\n")

    if test_mode:
        path = os.path.join(HERE, "test0.wav")
        import wave as wavelib
        with wavelib.open(path, "rb") as w:
            raw = w.readframes(w.getnframes())
        samples = np.frombuffer(raw, dtype=np.int16).astype(np.float32) / 32768.0
        text = asr(rec, samples)
        print("[模拟] 听到：" + text)
        print("[模拟] 这句话里有没有唤醒词：" + ("有" if has_wake_word(text) else "没有"))
        say(tts, "没问题，我记住了。")
        return 0

    print("待机中，喊一声「小伴小伴」试试（Ctrl+C 退出）")
    while True:
        chunk = record(2.0)
        if float(np.max(np.abs(chunk))) < 0.008:
            continue                      # 太安静，跳过，省 CPU
        text = asr(rec, chunk)
        if not text:
            continue
        print("  听到：%s" % text)
        if not has_wake_word(text):
            continue
        say(tts, "我在，您说。")
        speech = record(5.0)
        question = asr(rec, speech)
        print("  您说：%s" % question)
        if not question.strip():
            say(tts, "我没听清，再说一次好吗？")
        else:
            say(tts, "您说的是，" + question + "。")
        print("\n待机中，喊一声「小伴小伴」试试\n")
        time.sleep(0.3)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        print("\n已退出")
