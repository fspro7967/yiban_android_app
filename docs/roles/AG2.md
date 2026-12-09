# AG2 · 语音链路角色卡（第二阶段）

> 王一丞 ｜ 2026-11-30 → 期末 ｜ 代号对应第一阶段 B2 的"听得见、听得准、念得好听"部分。
> 术语以根目录 GLOSSARY.md 为准；取舍见 ADR-0001（呼救词本地检测）。

## 一句话边界

**交出"一句识别好的文字"，接回"一句要念的文字"。不决定说什么。**

- 做：唤醒词/呼救词本地检测、VAD、流式 ASR、麦克风前台服务、播报风格清洗、发音人/语速/唤醒词设置。
- 不做：对话人设、意图路由、二次确认、受控动作（AG1）；灯板图案与电气（HW1/HW2）；云端接口（CL1/CL2）。
- 例外：呼救词命中后 `sosWordHeard` 直接进 SOS（ADR-0001），不经过 agent。

## 冻结接口（§3.1，只许追加）

```cpp
// VoiceVM（AG2 所有）
Q_PROPERTY(QString state ...)            // idle / listening / thinking / speaking / off
Q_PROPERTY(QString wakeWord ...)
Q_PROPERTY(QString voiceId ...)
Q_PROPERTY(double speechRate ...)

signals:
    void utteranceRecognized(const QString &text); // 唤醒后识别出的一句话 → AG1
    void sosWordHeard(const QString &word);        // 呼救词 → 直接进 SOS
public:
    Q_INVOKABLE void say(const QString &text, const QString &tag); // 统一出口：清洗 → TTS
    Q_INVOKABLE void cancelSpeech();
```

追加项（不改动上面签名）：`startListening()` / `stopListening()` / `startConversation()` /
`wakeWordCandidates()` / `voiceCandidates()` / `compliant()` / `cleanText()` / `available()`。

跨模块的唯一接线：

```
AG2 ──utteranceRecognized──▶ AssistantVM.ask() ──replyReady──▶ VoiceVM.say()
AG2 ──sosWordHeard──▶ SOS 流程（不经 agent）
HW1 ──home/presence──▶ HW2 活动监测 ──久未活动──▶ AG1 关怀话术 ──VoiceVM.say()──▶ AG2
VoiceVM.state ──▶ HW2 lightColorFor（在听/在说 → 蓝色波纹/口型）
```

## 文件所有权（AG2 独占）

| 路径 | 说明 |
| --- | --- |
| `src/vm/voice_vm.*` | 新增，语音 facade |
| `src/voice/**` | 新增：`voice_text`（播报清洗）、`keyword_spotter`（唤醒/呼救）、`voice_config`（设置持久化） |
| `src/speechsynthesizer.*`、`src/alarm_tts.*` | 既有离线 TTS 资产，AG2 维护 |
| `android/src/com/yiban/elder/ListenService.java` | 新增，麦克风前台服务 |
| `android/.../YibanPlatform.java` 中 ListenService 的 JNI 入口 | AG2 只加自己那几行 |
| `qml/VoiceSettingsCard.qml` | 新增，独立卡片；AG1 负责挂到管理后台 |
| `android/AndroidManifest.xml` | **AG2 先改、HW2 后 rebase**；AG2 只加 `FOREGROUND_SERVICE_MICROPHONE` 与 `ListenService` 声明 |

## 四周任务与验收

### W1（11/30–12/06）
- [x] `VoiceVM` 骨架 + §3.1 冻结签名。
- [x] sherpa KWS / 系统识别的接线口：文本层 `KeywordSpotter` 已完成；声学层模型未随仓库分发，见"待补"。
- [x] 流式 ASR 在手机上出字：复用 `Platform::startVoiceListening()`（系统 SpeechRecognizer），
      真机 "出字" 待 V-6 验收（本次桌面构建无麦克风）。
- [x] 挑 4 个发音人候选：`VoiceConfig::voiceCandidates()` 给出 2 男 2 女角色名。

### W2（12/07–12/13，期中约 12/9）
- [x] 按住说话 → agent → 朗读：`VoiceVM::startConversation()` + `utteranceRecognized` + `say()`。
- [x] 唤醒词 → 对话接通：`KeywordSpotter` + `onRecognized()`。
- [x] `say()` 统一清洗：≤2 句 / ≤40 字 / 不念符号 / 数字口语化，已有 12 条单测锁定。

### W3（12/14–12/20）
- [x] 麦克风前台服务 + 灭屏监听：`ListenService.java`（microphone FGS + partial wake lock）。
- [x] 呼救词 → SOS：`sosWordHeard` 直连，不受 debounce 限制。
- [x] 发音人 / 语速 / 唤醒词设置卡：`VoiceSettingsCard.qml`（AG1 挂载）。
- [x] 误唤醒实测脚本：`tools/ag2_eval.py` + `tests/eval/ag2/cases.json`；真机数据待补。

### W4（12/21–期末）
- [x] 评测发现问题的修复通道：`VoiceConfig`/`Spotter` 参数可改，无需改接口。
- [x] 冻版：期末前 5 天只修演示路径上的 bug。
- [ ] 真机功耗记录（3 小时灭屏监听电量）与 24h 老化（与 QA/HW2 合跑）。

## 验收数字（§7，AG2 负责的部分）

| 项 | 标准 | 测法 | 现状 |
| --- | --- | --- | --- |
| 呼救词 | 3 米内识别率 ≥90% | 3 人 × 10 次 | 文本层 100% 命中；真机待跑 |
| 误唤醒 | 电视背景音下 ≤1 次/小时 | 播放 2 小时电视剧 | 文本层 10 条无关话 0 唤醒；真机待跑 |
| 响应延迟 | 说完到开始念 ≤3 秒 | 秒表 / 日志时间戳 | 逻辑层无阻塞；真机待跑 |
| 播报风格 | 20 条随机回复 100% 合规 | `tools/ag2_eval.py --mode style` | 单测 12/12 通过 |
| 灭屏监听 | 灭屏 30 分钟后唤醒词仍响应 | 真机 | `ListenService` 已实现；真机待跑 |

## 交接点

| 谁给谁 | 什么时候 | 没给怎么办 |
| --- | --- | --- |
| §3.1 签名 AG2 ↔ AG1 | 12/02（已冻） | 用文字输入框模拟 `utteranceRecognized` |
| `VoiceVM.state` → `lightColorFor` | W1 末 | HW2 先写死蓝色 |
| `VoiceSettingsCard.qml` → AG1 挂载 | W2 末 | 看护人暂时用管理后台改配置 |
| 呼救词 → SOS 入口 `DeviceVM.sos()` | W2 末 | 先接按钮呼救演示 |

## 待补（不是遗漏，是缺外部资产）

1. **sherpa KWS 声学模型**：仓库 `android/assets/models/` 只有 TTS 与 57MB 通用 ASR 模型，
   没有 keyword spotting 模型/关键词表。声学层代码路径已留好（`KeywordSpotter` 的
   `keywords_score` / `keywords_threshold` 口径），拿到模型后只需在 `VoiceVM` 里接
   `SherpaOnnxCreateKeywordSpotter()`，不改冻结签名。
2. **真机验证**：桌面构建无麦克风，`listen` 类指标需要 root 开发机 + 安静室（工位 W6）。

> 砍的顺序（固定）：意图⑧ → 作息异常 L2 → BLE → 话术预生成 → 陪伴记录上云。
> **永远不砍**：呼救词 → SOS、写操作二次确认、久未活动 L1、HTTP 灯板闭环。
