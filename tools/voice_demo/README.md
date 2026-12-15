# 语音链路原型（AG2 · S4 唤醒+识别 / S5 播报）

> 一句话：**先在电脑上把「叫醒 → 听懂 → 说出来」跑通**，再把这三段搬进 `src/vm/voice_vm.*`。
> 全部本地推理，声音不出设备——这是 S4「全天候监听」的硬要求。

## 为什么先有 Python 原型

`VoiceVM` 一上来就要同时对付：C++ 绑定、模型打包进 APK、安卓权限、前台服务。
把「模型能不能跑通」和「App 怎么调它」拆开，先证明前者，再解决后者。
这三个脚本跑出来的行为，就是 `VoiceVM` 要复现的行为。

App 侧接口见 `src/vm/voice_vm.h`（语音门面）和 `src/voice/voice_engine.h`（引擎抽象）。

## 和现有代码的关系（先看这段，避免重复造）

> 2026-12-14 按 [PR #17 审计报告](https://github.com/fspro7967/yiban_android_app/blob/052fcc0d8b8dfbdf006a64e9a47e639ef063868c/docs/%E5%AE%A1%E8%AE%A1_PR17_%E5%94%A4%E9%86%92%E8%AF%8DKWS.md) 校正，12-15 按 [PR #18 审计报告](https://github.com/fspro7967/yiban_android_app/blob/33a85e6c3e8fe24fb3ccc84e3fcd293bf798e209/docs/%E5%AE%A1%E8%AE%A1_PR18_%E5%94%A4%E9%86%92%E8%AF%8D%E6%8E%A5%E7%BA%BF.md) 更新进度。原表把识别写成 WhisperManager，
> 这是错的（提交 `fb9f0dc` 的说明也写错了）：WhisperManager 没有编进 CMake，而且 `language` 写死为 `"en"`。

| 能力 | 现状（代码位置） | 结论 |
|---|---|---|
| **合成 TTS** | `SpeechSynthesizer`（sherpa-onnx + vits-icefall-zh-aishell3，离线）→ `AlarmTts` 预渲染到点播报；其他播报走系统 TTS（`DeviceVM::doSpeak`） | 已有，**不要重写** |
| **识别 ASR** | 系统 `SpeechRecognizer`（B2-9，`YibanPlatform.startListening` / `Platform::startVoiceListening`），3 秒超时；**只用于提醒页的语音确认**，结果由 `DeviceVM::onVoiceResult` 独占 | 已有，但**还不能给对话用**：唤醒后的整句识别需要按调用方分发结果（#17 审计 P1-1） |
| **唤醒词 KWS** | PR #17（待合）：`src/voice/kws_engine.*` + `AudioCapture.java`；PR #18（待合）：接线、模型进 assets、设置页开关。APK 已能编译打包，未上真机 | #17 的 P0 已改；#18 先改再合 |
| **语音门面** | ✅ `src/vm/voice_vm.*`（PR #14/#15 已合），引擎工厂在 main 上返回 `NullEngine`，PR #18 在 Android 上换成 `KwsEngine` | 已有 |
| **前台服务保活** | 现有 `AlarmService`（mediaPlayback）、`ConnectionService`（connectedDevice）；**没有麦克风类** | W3 要补 `ListenService`（microphone） |

所以这份 PR 的定位要改：

- `kws_demo.py` + 这一层的 KWS 接入 = **主交付**（S4 的"全天候监听"完全依赖它）
- `asr_demo.py` 是**对照验证**用的：确认 paraformer 和仓库里的 whisper（未编进工程）在中文短句上谁更好；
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

原型用的模型**都不进 git**，这里只放 `download_models.py`。
例外：App 端要打包的 KWS 模型（约 4.7 MB）由 PR #18 放进 `android/assets/models/`。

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

App 端（PR #17、#18）的词表是模型目录里的 `keywords.txt`，要注意四点（前三点见 #17 审计 P0-1、P0-4、P2-3）：

- **呼救词要单独设更严的阈值**（`tokens :boost #threshold @显示词`，语法以所用 sherpa 版本为准），
  只用连喊两遍的“救命救命”，不要放单次“救命”；新增呼救词还要同时加进 `src/voice/kws_logic.cpp`，
  否则会被当成普通唤醒词；
- 官方模型包里没有现成的 `keywords.txt`，要用 sherpa 的 `text2token` 按 `tokens.txt` 生成；
- PR #18 目前的写法，改了词表再覆盖安装**不会生效**（#18 审计 A-5）。修好之前，测试时要先清除应用数据；
- 同一个模型的官方示例参数是 `num_threads=1、keywords_score=3.0、keywords_threshold=0.1`，
  调阈值之前先对齐这组参数。0.25 和 0.05 的对比实验目前还没有记录，补跑后写进下面的“已验证”表。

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

1. ✅ **`src/vm/voice_vm.{h,cpp}`**：语音门面（`utteranceRecognized` / `sosWordHeard` / `state`），PR #14/#15 已合
2. 🟡 **KWS 引擎 + 麦克风采集**：PR #17，4 条 P0 已改，待合并
3. 🟡 **接线第一批**：PR #18，KWS 模型进 assets、后台加载、Platform 层开关麦克风、“叫一声就应”开关和告知。
   审计结论是先改再合（A-1～A-6）
4. **唤醒后听一句**：先停采集，再起 SpeechRecognizer，结果交给 VoiceVM，完成后恢复采集（#17 审计 P1-1）。
   ASR/TTS 模型怎么打包，仍要先定上面的 A/B/C 方案
5. **前台服务**（W3）：`ListenService`，`foregroundServiceType=microphone` + `FOREGROUND_SERVICE_MICROPHONE`，
   只能在前台启动。注意：灭屏后如果没有这个服务，AudioRecord **不会报错，只会收到静音**（#17 审计 P1-3）
6. **TTS 要不要换**：先让 B2 判断系统 TTS 能不能过 S5 的验收；过不了再接 vits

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
