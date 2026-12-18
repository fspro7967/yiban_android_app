# 语音链路原型（AG2 · S4 唤醒+识别 / S5 播报）

> 一句话：**先在电脑上把「叫醒 → 听懂 → 说出来」跑通**，再把这三段搬进 `src/vm/voice_vm.*`。
> 这三个脚本都是本地推理，声音不出设备（App 里真正用的整句识别是系统语音服务，
> 见 `docs/语音唤醒词_S4_设计.md`）。

## 为什么先有 Python 原型

`VoiceVM` 一上来就要同时对付：C++ 绑定、模型打包进 APK、安卓权限、前台服务。
把「模型能不能跑通」和「App 怎么调它」拆开，先证明前者，再解决后者。
这三个脚本跑出来的行为，就是 `VoiceVM` 要复现的行为。

接口规范见 `docs/端上接口规范_v1.1.md`。

## 和现有代码的关系（先看这段，避免重复造）

仓库里**已经有两条语音实现了**：

| 能力 | 现状（代码位置） | 结论 |
|---|---|---|
| **合成 TTS** | `SpeechSynthesizer`（sherpa-onnx + vits-icefall-zh-aishell3，离线）→ `AlarmTts` 播提醒 | 已有，**不要重写** |
| **识别 ASR** | `WhisperManager`（third_party/whisper.cpp）→ `transcriptionReady(text)` | 已有，**不要重写** |
| **唤醒词 KWS** | **没有**（全仓库搜不到 kws / 唤醒词实现） | **这才是 AG2 真正缺的一块** |
| **语音门面** | **没有** `voice_vm` | 本 PR 补的骨架 |
| **前台服务保活** | 只有响铃用的 `AlarmService`，没有监听用的 | W3 要补 |

所以这份 PR 的定位要改：

- `kws_demo.py` + 这一层的 KWS 接入 = **主交付**（S4 的"全天候监听"完全依赖它）
- `asr_demo.py` 是**对照验证**用的：确认 paraformer 和我们已有的 whisper 在中文短句上谁更好；
  更准的那个才该进 `VoiceVM`（这是选型依据，不是替代品）
- `tts_demo.py` 同理：现有 vits-icefall-zh-aishell3 已经能用，只有当 S5 的"2 男 2 女"过不了时
  才考虑换 vits-zh-ll

## 装什么

```bash
pip install sherpa-onnx sounddevice numpy
python download_models.py        # 三个模型，共约 210 MB，走 hf-mirror
python selftest.py               # 不用麦克风、不用说话，自检三块都通
```

`selftest.py` 的做法：固定测试音频 → 喂给唤醒词模型（应命中）→ 再喂给识别模型（应出字）。
不需要人说话，所以任何机器都能跑，用来确认「模型装对了」。

## 四个脚本

| 文件 | 干什么 | 对应 § |
|---|---|---|
| `asr_demo.py` | 说话 → 文字 | S4 识别段 |
| `tts_demo.py` | 文字 → 说话 | S5 播报 |
| `kws_demo.py` | 只等「小伴小伴」「救命」 | S4 唤醒词 / ADR-0001 呼救词 |
| `dialog_demo.py` | 闭环：喊小伴 → 应一声 → 听一句 → 念回一句 | S4 + S5 |

用麦克风：

```bash
python asr_demo.py mic 5         # 录 5 秒再识别
python tts_demo.py "该吃药了"     # 念一句
python kws_demo.py               # 待机，喊「小伴小伴」
python dialog_demo.py            # 全流程
```

不用麦克风：

```bash
python asr_demo.py file 你的录音.wav
python kws_demo.py test test_wavs/wake.wav
python selftest.py
```

## 三个模型

| 用途 | 模型 | 大小 | 来源 |
|---|---|---|---|
| 识别 | paraformer-zh-small（int8） | 78 MB | `csukuangfj/sherpa-onnx-paraformer-zh-small-2024-03-09` |
| 合成 | vits-zh-ll | 116 MB | `csukuangfj/sherpa-onnx-vits-zh-ll` |
| 唤醒词 | kws-zipformer-wenetspeech-3.3M (mobile) | 15 MB | sherpa-onnx `kws-models` release |

**这三个模型（Python 原型用的）不进 git。** 仓库里只放 `download_models.py`。

> 实际进 APK 的只有唤醒词那一套（`android/assets/models/kws-zipformer-wenetspeech-3.3M/`，
> 约 4.5 MB，PR #18 已提交）；识别/合成模型在 App 里用的是别的实现
> （`SpeechSynthesizer` / 系统识别），不经过本目录。

## ⚠️ 打包进 APK 是个必须现在决定的问题

三个模型加起来 **约 210 MB**。直接塞进 `assets/` 的后果：

- APK 从几十 MB 涨到 250 MB 左右，安装包和安装后占用都很大
- 低端机首次启动要解压模型，可能十几秒
- 每次改代码重新打包，构建时间也跟着涨

三条路，得和 AG1/B2 一起定：

| 方案 | 做法 | 代价 |
|---|---|---|
| A. 全打包 | 三个都进 assets | 包最大，但离线可用、零网络依赖 |
| B. 首启下载 | 只打包 KWS（15 MB，要一直待机），ASR/TTS 首次联网下载 | 需要网络和下载进度 UI，断网首启不可用 |
| C. 换小模型 | ASR 换 streaming-zipformer-14M（约 40 MB）、TTS 换更小的音色 | 准确率/音质下降，需重测 |

**S4 要求「灭屏也能喊醒」→ KWS 必须常驻本地，不能走按需下载。**
最可能的组合是：KWS 内置 + ASR/TTS 首启下载，也就是 B。

## 唤醒词怎么改

`kws_demo.py` 顶部的 `KEYWORDS`，一行一个：

```
x iǎo b àn x iǎo b àn @小伴小伴
j iù m ìng              @救命
```

左边是**拼音音素**（按模型 `tokens.txt` 的写法，声母韵母分开），右边 `@` 后面是给人看的字。
阈值 `keywords_threshold`：太严（真人说话认不出）调小到 0.05，太松（没喊也醒）调大到 0.3。

## 已验证的（2026-12-11，本机实测）

| 项 | 做法 | 结果 |
|---|---|---|
| 识别 | 官方测试音频 | 输出通顺中文 |
| 合成 | 「该吃药了，早上八点。」 | 1.7 秒音频，正常播放 |
| 唤醒 | 固定测试音频喂 KWS | 命中「小伴小伴」 |
| 不误触发 | 不含唤醒词的长句喂 KWS | 无命中 |

`selftest.py` 连跑 3 次全过。

### 两个坑（踩过了，写下来）

1. **同音字**：合成的「小伴小伴」被识别成「小班小班」。KWS 走拼音音素所以不受影响，
   但 `utteranceRecognized` 送给 AG1 之前要做同音归一化，否则 agent 看到的是错字。
2. **VITS 合成带随机性**：同一句话每次波形不同，拿现场合成当回归测试会时中时不中
   （实测 10 次挂 2 次），所以 selftest 用固定音频 `test_wavs/wake.wav`。

## 下一步（按顺序）

1. **`src/vm/voice_vm.{h,cpp}`**：把 ASR + KWS 的行为搬成 Qt 类，接口按 §3.1
   （`utteranceRecognized` / `sosWordHeard` / `state`），
   在 `CMakeLists.txt` 的 `VM_SOURCES` 里加两行
2. **打包模型**：先定上面的 A/B/C 方案，再做 `assets` 或下载器
3. **前台服务**（W3）：`ListenService`，保证灭屏后 KWS 不被系统挂起
4. **TTS 要不要换**：先让 B2 判断系统 TTS 能不能过 S5 的验收；过不了再接 vits

## 本仓库的实际构建要求（不看别人的配置文档）

| 项 | 要求 | 来源 |
|---|---|---|
| Qt | **6.11.1** | `CMakeLists.txt` 的注释与 kit 路径 |
| Qt 模块 | Quick / Qml / QuickControls2 / **TextToSpeech** / Network / Sql / Bluetooth / Concurrent | `target_link_libraries` |
| CMake | ≥ 3.16 | `CMakeLists.txt` 第 1 行 |
| Android | arm64-v8a kit + `QT_HOST_PATH` + SDK/NDK/JDK | README 的 APK 构建段 |

Windows 上 `QT_HOST_PATH` 用 `msvc2022_64` 或 `mingw_64`（CMakeLists 里按
gcc_64 / msvc2022_64 / msvc2019_64 / mingw_64 / clang_64 / macos 顺序找）。

## 和云端的交界

语音本身不上云。只有**对话记录**走 `PUT /v1/companion/snapshot`，那是 AG1 和云组（CL1）的线，
见云端仓库 `docs/陪伴记录_端上对接_给AG1.md`。语音链路出的是「一句话的文字」。
