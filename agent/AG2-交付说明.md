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
- **状态澄清（2026-12-16 review）**：这里的"已接通"只表示信号线接上了，
  **不等于 W1/W2/W3 功能闸门完成**。 screenshot 指出的误读就在这里：
  "对话闭环 ✅"容易被当成 AG1 的人设/文字建计划/二次确认都做完了，实际当时只有接线。
  本次按 review 补齐的部分见 `agent/AG1-W1W2W3-review修复说明.md`。

## W1/W2/W3 闸门补齐（2026-12-10，按 review 截图逐条）

分支整理到 `feat/ag2-phase2` 后，按 review 里"还差"清单补了以下代码缺口：

**W1（说唤醒词→屏幕出现识别文字）**
- 监听入口：`VoiceSettingsCard` 加"开始倾听/停止倾听"按钮 → `VoiceVM.startListening()/stopListening()`。
- 持续监听：修"系统识别一次就停"——`onRecognized()` 对无关话/呼救后用 `QTimer::singleShot(0)` 重新 `resumeListening()`；
  `say()` 播报结束后由 `onSpeakTimer()` 恢复监听（原来只停不启）。
- 识别文字上屏：新增 `VoiceVM.lastRecognized` 属性，`onRecognized()` 写入，设置卡显示"听到：…"。
- sherpa KWS + 流式 ASR：**按确认继续用系统识别**（仓库无 KWS 模型）；本地层判定已具备，拿模型直接接。
- 发音人样音：4 个角色名 → `VoiceConfig::voiceSid()` 映射到 sherpa sid，`samplePath()` 给出 4 段样音路径
  （W6 真人录完放进 `assets/voice/samples/` 即可试听，代码侧已通）。

**W2（唤醒后 3 秒内开始回答）**
- "嗯，我想想"兜底从 5 秒改为 3 秒（`m_thinkTimer->start(3000)`）。
- 按住说话：`VoiceSettingsCard` 加"按住说话"按钮 → `VoiceVM.startConversation()`（真机连跑 3 次仍需 W6）。
- state 给灯板：新增 `VoiceVM.voiceStateForBoard(state)` 信号，HW2 订阅即可驱动灯板图案；
  呼救时额外发 `voiceStateForBoard("sos")`（ADR-0001 最高优先级）。
- 延迟实测：Agent 请求/回复用 `QElapsedTimer` 记真实耗时并写操作日志，替代脚本模拟数字。

**W3（呼救/误唤醒/延迟/灭屏）**
- 呼救词→SOS：**原来 `sosWordHeard` 没有任何 connect，是断的**；现在 `DeviceVM` 里直连 `sos(1)`，
  记操作日志，不经 agent、不经二次确认。
- 设置卡发音人/语速：`doSpeak()` 每句按 voiceId 调 `Platform::setVoiceId()` → Java `TextToSpeech.setVoice()`；
  语速默认从 0.9 改 0.85（角色卡要求），`VoiceVM.setSpeechRate()` 切完立即生效。
- 意图⑧"说慢点/大声点"：`VoiceIntent` 新增 `SpeakSlow`/`SpeakLoud`（完整短句白名单），
  `DeviceVM.onVoiceResult()` 里降语速 / 提示用系统音量键。
- 仍待真机：呼救词 3 米 ≥90%、误唤醒 ≤1/h、灭屏 30 分钟可唤醒、功耗、4 段真人样音。

验证：`ctest` 11/11 全绿（新增意图⑧ 2 条、识别文字上屏、呼救灯板信号、默认语速/sid 断言）。

## 陪伴记录数据源（2026-12-11，对接云端 companion 接口）

云端 companion 要的 `dialogs: [{ts,role,text}]` 已由 AG2 侧攒好，**AG1 不用再自己从信号里拼**：

- `VoiceVM.dialogs`（`QVariantList` 属性）：每项 `{ts: 毫秒, role: "elder"|"agent", text}`。
  - elder：唤醒词命中 / 按住说话时，在 `VoiceVM::onRecognized()` 里留痕（`DeviceVM` 接线之前）。
  - agent：`AssistantVM.replyReady` 成功回复时，在 `DeviceVM` 接线里调 `appendDialogAgent()` 留痕。
    `failed`（未配置/网络错）是错误提示，**不**算对话、不落库。
  - 呼救词是事件不是对话，走 alarm，**不**进 dialogs。
- 上限对齐云端：最多 200 条、单句 ≤2000 字，超过保留**最近**的（`dialogs[-200:]`）。
  本地持久化在 `QSettings` 的 `voice/dialogs`，重启不丢，断网补传有数据。
- **上传链路已接通**：`DeviceVM` 把 `VoiceVM.dialogs` 泵到 `AppCore::setCompanionDialogs()`；
  `SyncVM` 对话结束后 30s 防抖，发 `PUT /v1/companion/snapshot`（body 含
  `device_id`/`snapshot_at`（毫秒）/`profile`/`summary`/`dialogs`）。成功后
  `AppCore::markCompanionUploaded()` 清待传并发 `companionUploaded`，`DeviceVM` 回头清
  `VoiceVM.dialogs`；`unchanged:true` 也算成功。413 保留最近 200 条退避重试，401 清令牌。
- `HttpClient` 新增 `putJson()`（Offline/Network 两种实现都有）；云端鉴权头按上传文件
  统一用 `X-Token`，本地参考服务端 `server/app.py` 仍兼容旧 `Authorization: Bearer`。
- 新增单测：`dialogsRecordElderAndAgent`、`dialogsTrimToMostRecent`、`dialogsClear`，
  以及 `sync_flow` 里的 `companionSnapshotUploadedAndCleared`、`companion413KeepsMostRecent`。

## 砍法提示

按计划 §9：意图⑧ → L2 → BLE → 话术预生成 → 陪伴记录上云依次砍。
**永远不砍**：呼救词→SOS、写操作二次确认、久未活动 L1、HTTP 灯板闭环。
