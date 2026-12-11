# -*- coding: utf-8 -*-
"""一键下载语音链路要用的三个模型（都用国内镜像，几十 MB）。

用法：
    python download_models.py          # 全部下载
    python download_models.py asr      # 只下识别模型
    python download_models.py kws      # 只下唤醒词模型
    python download_models.py tts      # 只下合成模型

模型不进 git（加起来 200 MB 左右），clone 之后跑一次这个脚本即可。
"""
import os
import sys
import tarfile
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))

HF = "https://hf-mirror.com/csukuangfj"
GH = "https://github.com/k2-fsa/sherpa-onnx/releases/download"

ASR_REPO = HF + "/sherpa-onnx-paraformer-zh-small-2024-03-09/resolve/main"
ASR_FILES = ["model.int8.onnx", "tokens.txt"]
ASR_DIR = os.path.join(HERE, "model")

TTS_REPO = HF + "/sherpa-onnx-vits-zh-ll/resolve/main"
TTS_FILES = ["model.onnx", "tokens.txt", "lexicon.txt"]
TTS_DIR = os.path.join(HERE, "tts-model")

KWS_TAR = GH + "/kws-models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01-mobile.tar.bz2"
KWS_NAME = "sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01-mobile"
KWS_DIR = os.path.join(HERE, KWS_NAME)


def fetch(url, dst):
    if os.path.exists(dst) and os.path.getsize(dst) > 1024:
        print("  已存在，跳过：%s" % os.path.basename(dst))
        return
    print("  下载 %s" % os.path.basename(dst))
    tmp = dst + ".part"
    with urllib.request.urlopen(url, timeout=60) as r, open(tmp, "wb") as f:
        while True:
            chunk = r.read(1 << 16)
            if not chunk:
                break
            f.write(chunk)
    os.replace(tmp, dst)
    print("    %.1f MB" % (os.path.getsize(dst) / 1024 / 1024))


def do_asr():
    print("[1/3] 语音识别模型（78 MB）")
    os.makedirs(ASR_DIR, exist_ok=True)
    for name in ASR_FILES:
        fetch(ASR_REPO + "/" + name, os.path.join(ASR_DIR, name))


def do_tts():
    print("[2/3] 语音合成模型（116 MB）")
    os.makedirs(TTS_DIR, exist_ok=True)
    for name in TTS_FILES:
        fetch(TTS_REPO + "/" + name, os.path.join(TTS_DIR, name))


def do_kws():
    print("[3/3] 唤醒词模型（15 MB）")
    if os.path.isdir(KWS_DIR) and os.path.exists(os.path.join(KWS_DIR, "tokens.txt")):
        print("  已存在，跳过")
        return
    tar = os.path.join(HERE, "kws.tar.bz2")
    fetch(KWS_TAR, tar)
    with tarfile.open(tar, "r:bz2") as t:
        t.extractall(HERE)
    os.remove(tar)
    print("  已解压到 %s" % KWS_NAME)


def main():
    what = sys.argv[1] if len(sys.argv) > 1 else "all"
    if what in ("all", "asr"):
        do_asr()
    if what in ("all", "tts"):
        do_tts()
    if what in ("all", "kws"):
        do_kws()
    print("\n完成。跑一遍自检：python selftest.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
