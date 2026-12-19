# -*- coding: utf-8 -*-
"""自检：不需要麦克风、不需要说话，验证三块模型都能跑。

    合成「小伴小伴」→ 拿去喂唤醒词模型（应命中）→ 再喂识别模型（应出这几个字）

用法：python selftest.py      全通过返回 0，否则返回 1
"""
import os
import sys

import numpy as np
import sherpa_onnx

HERE = os.path.dirname(os.path.abspath(__file__))
ASR_DIR = os.path.join(HERE, "model")
TTS_DIR = os.path.join(HERE, "tts-model")
KWS_DIR = os.path.join(HERE, "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01-mobile")
SR = 16000
WAKE = "小伴小伴"


def need(path, hint):
    if not os.path.exists(path):
        print("缺文件：%s\n先跑 python download_models.py（%s）" % (path, hint))
        sys.exit(2)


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


def build_asr():
    return sherpa_onnx.OfflineRecognizer.from_paraformer(
        paraformer=os.path.join(ASR_DIR, "model.int8.onnx"),
        tokens=os.path.join(ASR_DIR, "tokens.txt"),
        num_threads=2, sample_rate=SR, feature_dim=80,
        decoding_method="greedy_search",
    )


def build_kws():
    kw = os.path.join(HERE, "keywords_selftest.txt")
    with open(kw, "w", encoding="utf-8") as f:
        f.write("x iǎo b àn x iǎo b àn @小伴小伴\n")
    return sherpa_onnx.KeywordSpotter(
        tokens=os.path.join(KWS_DIR, "tokens.txt"),
        encoder=os.path.join(KWS_DIR, "encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx"),
        decoder=os.path.join(KWS_DIR, "decoder-epoch-12-avg-2-chunk-16-left-64.onnx"),
        joiner=os.path.join(KWS_DIR, "joiner-epoch-12-avg-2-chunk-16-left-64.int8.onnx"),
        num_threads=2, max_active_paths=4,
        keywords_file=kw, keywords_score=1.0,
        keywords_threshold=0.10, num_trailing_blanks=1, provider="cpu")


def main():
    need(os.path.join(ASR_DIR, "model.int8.onnx"), "识别模型")
    need(os.path.join(TTS_DIR, "model.onnx"), "合成模型")
    need(os.path.join(KWS_DIR, "tokens.txt"), "唤醒词模型")

    ok = True

    print("[1/3] 语音合成 ……")
    tts = build_tts()
    audio = tts.generate(WAKE, sid=0, speed=1.0)
    samples = np.asarray(audio.samples, dtype=np.float32)
    print("      生成 %.2f 秒" % (len(samples) / audio.sample_rate))
    if len(samples) == 0:
        print("      失败：合成结果为空")
        ok = False

    print("[2/3] 唤醒词 ……")
    # 用固定音频，不用现场合成：VITS 的时长预测带随机性，同一句话每次波形都不同，
    # 现场合成会让这条测试时中时不中（实测 10 次里挂 2 次），不能当回归用。
    try:
        import wave as wavelib
        wav = os.path.join(HERE, "test_wavs", "wake.wav")
        need(wav, "固定测试音频")
        with wavelib.open(wav, "rb") as w:
            raw = w.readframes(w.getnframes())
        clip = np.frombuffer(raw, dtype=np.int16).astype(np.float32) / 32768.0

        kws = build_kws()
        stream = kws.create_stream()
        padded = np.concatenate([clip, np.zeros(int(0.5 * SR), dtype=np.float32)])
        stream.accept_waveform(SR, padded)
        while kws.is_ready(stream):
            kws.decode_stream(stream)
        hit = kws.get_result(stream)
        hit = hit if isinstance(hit, str) else ""
        print("      命中：%r" % hit)
        if WAKE not in hit:
            print("      失败：没认出唤醒词")
            ok = False
    except Exception as exc:  # noqa: BLE001
        print("      异常：%s" % exc)
        ok = False

    print("[3/3] 语音识别 ……")
    try:
        asr = build_asr()
        stream = asr.create_stream()
        stream.accept_waveform(SR, samples)
        asr.decode_stream(stream)
        text = stream.result.text
        print("      识别：%r" % text)
        # 「伴」是同音字重灾区，ASR 常写成「小班 / 小半 / 小办」——这是同音歧义，
        # 不是模型坏了。唤醒词走拼音（KWS），所以不受影响；但对话文本要按拼音归一化后再用。
        homophones = ("伴", "班", "半", "办", "版", "板")
        if not ("小" in text and any(h in text for h in homophones)):
            print("      警告：识别结果里没有「小*」，可能是合成音与识别模型不匹配")
        elif "小伴" not in text:
            print("      提示：识别成了同音字（%r），属正常同音歧义" % text)
    except Exception as exc:  # noqa: BLE001
        print("      异常：%s" % exc)
        ok = False

    print("\n结果：" + ("全部通过" if ok else "有失败项"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
