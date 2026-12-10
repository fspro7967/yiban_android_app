# AG2（王一丞）第二阶段交付说明 · 语音链路

> 2026-12-09 ｜ 对应《第二阶段计划与分工》S4 全天候监听 + S5 播报风格。
> 范围按"四周全部任务"落地；仓库：`D:\yiban-src`（→ `Desktop\新建文件夹\yiban_android_app`）。

## 一句话

把 B2 阶段已有的系统 TTS / 语音确认识别，升级成 **VoiceVM 统一语音出口**：
唤醒词/呼救词本地判定 → 识别文字交给 AG1 → 回复统一清洗后念出来。

## 改了什么

### 新增（AG2 独占）
| 文件 | 作用 |
| --- | --- |
| `src/vm/voice_vm.h/.cpp` | §3.1 冻结接口；`state` / `wakeWord` / `voiceId` / `speechRate`、`utteranceRecognized`、`sosWordHeard`、`say`、`cancelSpeech` |
| `src/voice/voice_text.h/.cpp` | 播报清洗：≤2 句 / ≤40 字 / 去符号 / 数字口语化（含 8:00→八点、2026年→二零二六年） |
| `src/voice/keyword_spotter.h/.cpp` | 本地唤醒词 + 呼救词判定；呼救词包含匹配优先、不受 debounce 限制 |
| `src/voice/voice_config.h/.cpp` | 唤醒词 / 发音人 / 语速 / 一直听的持久化（QSettings） |
| `qml/VoiceSettingsCard.qml` | 独立语音设置卡；**AG1 负责挂到管理后台**（分工 §3.2 约定） |
| `android/.../ListenService.java` | 麦克风前台服务（microphone FGS + partial wake lock），灭屏保活 |
| `tests/tst_ag2_voice.cpp` | 12 条单测，锁播报风格和唤醒/呼救词口径 |
| `tools/ag2_eval.py` + `tests/eval/ag2/cases.json` | §7 验收批量评测（风格/唤醒/呼救/响应延迟） |
| `docs/roles/AG2.md` | AG2 角色卡：边界、四周任务、验收、交接点、待补 |

### 改动（最小侵入）
| 文件 | 改动 |
| --- | --- |
| `src/vm/device_vm.h/.cpp` | `speak()` 委托 `VoiceVM.say()`；新增 `doSpeak()` 承接原有 TTS 逻辑；识别回调先给 VoiceVM 消费。夜间安静 / 重复抑制 / 权限降级逻辑**原样保留** |
| `src/platform/platform.h/.cpp` | 追加 `startListenService()` / `stopListenService()` JNI 入口 |
| `android/.../YibanPlatform.java` | 追加 ListenService 的 start/stop 静态方法 |
| `android/AndroidManifest.xml` | 只加 `FOREGROUND_SERVICE_MICROPHONE` 权限 + `ListenService` 声明（HW2 rebase 时别动） |
| `CMakeLists.txt` / `tests/CMakeLists.txt` | 注册新源码与 `ag2_voice` 测试目标 |

**没有提交 git**。建议分支：`feat/ag2-phase2`，改动是独立的一组文件，可直接 rebase HW2 的连接 FGS。

## 验证结果（已实跑）

```
cmake --build D:\yiban-toolchain\build-desktop-611 --target yiban_android_app   # 成功
ctest --test-dir D:\yiban-toolchain\build-desktop-611 --output-on-failure
  100% tests passed out of 9        # 原有 8 项 + 新增 ag2_voice
  ag2_voice: 12 passed, 0 failed

python tools/ag2_eval.py
  播报风格 12/12  唤醒 5/5  呼救 10/10  无关话不唤醒 10/10  响应≤3s 3/3
```

## 真机待补（不是代码缺口）

1. **sherpa KWS 声学模型**：仓库只有 TTS 模型和 57MB 通用 ASR 模型，没有 keyword spotting 模型/关键词表。
   当前实现用"麦克风前台服务 + 系统 SpeechRecognizer + 文本层唤醒/呼救判定"闭环；
   拿到 KWS 模型后在 `VoiceVM` 接 `SherpaOnnxCreateKeywordSpotter()` 即可，**冻结签名不变**。
2. **工位 W6 安静室**：3 人 × 10 次呼救词（≥90%）、2 小时电视剧背景音误唤醒（≤1/h）、
   灭屏 30 分钟唤醒、3 小时功耗。样例日志可直接喂 `tools/ag2_eval.py --cases <日志>.json`。
3. ~~**AG1 接线**：`utteranceRecognized` → `AssistantVM.ask()`；`replyReady` → `VoiceVM.say()`。~~
   **已接通**（见下）：接线放在 `DeviceVM` 构造里，未改 AG1 的 `AssistantVM` 文件。
   仍留给 AG1 的只剩：把 `VoiceSettingsCard` 挂进管理后台。签名已经冻死，只许追加。

## 对话闭环（已接通，2026-12-10）

- `DeviceVM` 构造里三条 `connect`：
  - `VoiceVM::utteranceRecognized` → `AssistantVM::ask()`（识别的一句喂给 agent）
  - `AssistantVM::replyReady` → `VoiceVM::say(reply, "assistant")`（回复清洗后播报）
  - `AssistantVM::failed` → `VoiceVM::say(message, "assistant")`（未配置/网络错也念出来，
    不让它停在 thinking 干等 5 秒兜底）
- 顺带修正 `VoiceVM::onRecognized()`：`m_thinkTimer->start()` 移到 `emit` 之前。
  原来先 emit 时，agent 未配置会**同步**回 failed → say() → 停掉定时器，随后 emit 返回又把它重新拉起；
  调整后兜底定时器只起一次。
- 新增两条单测（`tst_ag2_voice` 现 14/14）：`replyFeedsCleanedSpeakText`（回复进播报前已清洗、tag 为 assistant）、
  `recognizedTextEmittedForAgent`（唤醒词整句原样交给 agent）。`ctest` 9/9 全绿。
- 待 AG1 知会：接线集中在我方 `DeviceVM`，AG1 若也在自己文件里重复连这两根线，
  会出现一句话问两次；挂设置卡时顺手确认一下。

## 砍法提示

按计划 §9：意图⑧ → L2 → BLE → 话术预生成 → 陪伴记录上云依次砍。
**永远不砍**：呼救词→SOS、写操作二次确认、久未活动 L1、HTTP 灯板闭环。
