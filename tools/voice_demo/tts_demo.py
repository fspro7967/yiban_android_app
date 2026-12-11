# -*- coding: utf-8 -*-
"""语音合成小demo：把一句话念出来。

用法：
  python tts.py "该吃药了"            念一句
  python tts.py "该吃药了" out.wav    存成文件
"""
import os
import sys

import sherpa_onnx

HERE = os.path.dirname(os.path.abspath(__file__))
MODEL_DIR = os.path.join(HERE, "tts-model")


def build_tts():
    config = sherpa_onnx.OfflineTtsConfig(
        model=sherpa_onnx.OfflineTtsModelConfig(
            vits=sherpa_onnx.OfflineTtsVitsModelConfig(
                model=os.path.join(MODEL_DIR, "model.onnx"),
                lexicon=os.path.join(MODEL_DIR, "lexicon.txt"),
                tokens=os.path.join(MODEL_DIR, "tokens.txt"),
            ),
            num_threads=2,
        ),
        max_num_sentences=1,
    )
    return sherpa_onnx.OfflineTts(config)


def main():
    text = sys.argv[1] if len(sys.argv) > 1 else "该吃药了，早上八点。"
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "say.wav")
    if not os.path.exists(os.path.join(MODEL_DIR, "model.onnx")):
        print("找不到 tts-model/model.onnx")
        return 1

    print("加载语音模型（第一次会慢几秒）……")
    tts = build_tts()
    print("合成中……")
    audio = tts.generate(text, sid=0, speed=1.0)
    sherpa_onnx.write_wave(out, audio.samples, audio.sample_rate)
    print("已生成：%s（%.1f 秒）" % (out, len(audio.samples) / audio.sample_rate))

    try:
        import sounddevice as sd
        print("正在播放……")
        sd.play(audio.samples, audio.sample_rate)
        sd.wait()
        print("播放完毕")
    except Exception as exc:  # noqa: BLE001
        print("播放失败（文件已生成，可以手动打开听）：", exc)
    return 0


if __name__ == "__main__":
    sys.exit(main())
