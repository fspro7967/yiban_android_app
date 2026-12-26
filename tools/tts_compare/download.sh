#!/usr/bin/env bash
# 下载用来和 App 现有声音（Matcha，已在仓库里）对比的模型，放到 builds/tts-compare/models（不进 git）。
#   bash tools/tts_compare/download.sh            两个都下
#   bash tools/tts_compare/download.sh aishell3   只下 aishell3（12/26 前用的旧声音）
#   bash tools/tts_compare/download.sh kokoro     只下 Kokoro
# GitHub 下不动时加镜像前缀：
#   SHERPA_ONNX_MIRROR=https://ghfast.top bash tools/tts_compare/download.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DIR="$ROOT/builds/tts-compare/models"
PACKS="$ROOT/builds/tts-compare/downloads"
REL="https://github.com/k2-fsa/sherpa-onnx/releases/download"
[[ -n "${SHERPA_ONNX_MIRROR:-}" ]] && REL="${SHERPA_ONNX_MIRROR%/}/$REL"
mkdir -p "$DIR" "$PACKS"

# fetch <网址> <目标文件>：先写 .part，下完整了才改名；中断后重跑会接着下
fetch() {
    [[ -s "$2" ]] && { echo "已有 $(basename "$2")"; return; }
    echo "下载 $(basename "$2")"
    curl -fL --retry 3 -C - -o "$2.part" "$1"
    mv "$2.part" "$2"
    sha256sum "$2"
}
# unpack <包名> [目录名]：解到新建的临时目录，解完再改名，免得留下半个目录被当成完整的
unpack() {
    local name="${2:-$1}"
    [[ -d "$DIR/$name" ]] && { echo "已解压 $name"; return; }
    fetch "$REL/tts-models/$1.tar.bz2" "$PACKS/$1.tar.bz2"
    local tmp
    tmp="$(mktemp -d "$PACKS/unpack.XXXXXX")"
    tar -xjf "$PACKS/$1.tar.bz2" -C "$tmp"
    mv "$tmp/$1" "$DIR/$name"
}

what="${1:-all}"
case "$what" in all|aishell3|kokoro) ;; *) echo "用法: $0 [all|aishell3|kokoro]" >&2; exit 2 ;; esac
if [[ "$what" != kokoro ]]; then
    unpack vits-icefall-zh-aishell3 aishell3
fi
if [[ "$what" != aishell3 ]]; then
    unpack kokoro-int8-multi-lang-v1_1
fi
du -sh "$DIR"/*
