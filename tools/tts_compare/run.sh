#!/usr/bin/env bash
# 在连着的手机上合成试听音频，拉回电脑生成试听页。
#   bash tools/tts_compare/run.sh
# 没下载的模型自动跳过。手机上只用 /data/local/tmp/yiban_tts_compare 这个临时目录，
# 结束时删掉，不碰已装的 App。每次的结果放在 builds/tts-compare/out-<时间>。
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
WORK="$ROOT/builds/tts-compare"
OUT="$WORK/out-$(date +%m%d-%H%M%S)"
SHERPA="$ROOT/third_party/sherpa-onnx"
LIBS="$SHERPA/jniLibs/arm64-v8a"
NDK="${ANDROID_NDK_ROOT:-$HOME/Android/Sdk/ndk/27.2.12479018}"
CXX="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang++"
PHONE=/data/local/tmp/yiban_tts_compare

[[ -x "$CXX" ]] || { echo "找不到 NDK 编译器：$CXX（可设 ANDROID_NDK_ROOT）" >&2; exit 1; }
[[ "$(adb get-state 2>/dev/null)" == device ]] || { echo "没有连上手机" >&2; exit 1; }

mkdir -p "$WORK/models"
"$CXX" -std=c++17 -O2 -Wall -static-libstdc++ -I"$SHERPA/include" "$HERE/tts_compare.cpp" \
    -L"$LIBS" -lsherpa-onnx-c-api -lonnxruntime -o "$WORK/tts_compare"

clean_phone() { adb shell rm -rf /data/local/tmp/yiban_tts_compare; }
trap clean_phone EXIT
clean_phone
adb shell mkdir -p "$PHONE/models" "$PHONE/out"
push() { echo "推送 $(basename "$1")"; adb push "$1" "$2" >/dev/null; }
push "$WORK/tts_compare" "$PHONE/"
push "$LIBS/libsherpa-onnx-c-api.so" "$PHONE/"
push "$LIBS/libonnxruntime.so" "$PHONE/"
push "$HERE/sentences.txt" "$PHONE/"
push "$HERE/sentences_alarm.txt" "$PHONE/"
push "$ROOT/android/assets/models/tts-matcha-icefall-zh-baker" "$PHONE/models/matcha"
push "$ROOT/android/assets/models/asr-zipformer-ctc-small-zh-2025-07-16" "$PHONE/models/asr"
for m in aishell3 kokoro-int8-multi-lang-v1_1; do
    if [[ -e "$WORK/models/$m" ]]; then push "$WORK/models/$m" "$PHONE/models/$m"; fi
done

# 底层库的日志很吵，存进文件；平时只显示跳过和失败的，出错才整段打印
LOG="$WORK/run.log"
adb shell "cd $PHONE && chmod +x tts_compare && LD_LIBRARY_PATH=. ./tts_compare $PHONE" 2>"$LOG" \
    || { cat "$LOG" >&2; exit 1; }
grep -E '跳过|失败' "$LOG" || true
adb pull "$PHONE/out" "$OUT" >/dev/null
python3 "$HERE/make_page.py" "$OUT" "$HERE/sentences.txt" "$WORK/试听.html"
