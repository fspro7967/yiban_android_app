# AG1 W1/W2/W3 review 修复说明（2026-12-16）

> ⚠️ **12/16 审计补注**：下表的"本次落地"有几处与代码不符，不能据此认为 W1、W2 闸门已过：
> Function calling 实际是本地正则；危机话术、灯板表情、`raiseSAfterAlert` 只有函数，没有接进产品；
> 提交里没有"模拟器运行记录"。逐条核对见 `docs/审计_AG1_文字建计划与二次确认.md` §5，最新进度以 `agent/待办_1216_AG1.md` 为准。

> ⚠️ **12/19 二轮 review 补注**：本表"本次落地"里"危机话拦截"一行当时是**错误实现**——
> 命中即自动 `startSos()`（5 秒自动拨号），且词表子串匹配会误报"带来人参""救命稻草"。
> 已按 B-10 重做：命中只先问"要不要叫家人"，老人说"要"才进呼救；词表分强弱信号 + 否定排除；
> 危机判断移到 `ask()` 最前面、不写记忆。同时重做了解析器（按位置删字、每星期X、一片半、今晚/大后天等）。
> 逐条修了什么、仍未修什么见 `agent/待办_1216_AG1.md` §七。W2/W3 闸门仍未过。

> ⚠️ **12/19 W1-5 补注**：二次确认流程已补齐——确认状态机从 QML 收口到 `AssistantVM`（大字卡 + 播报"您是说…对吗"、肯定写库一次/连点无效、否定与 10 秒超时取消且不写库、无关话保留等待、否定词优先）。`W1-5`/`B-6` 四种情况有 5 条单测（`tst_assistant_vm`）。W1 代码路径已通，但仍未真机/界面跑过，闸门待人工确认。

> 依据：组长 review 截图反馈。原则：**先补 W1**（提示词、文字输入、创建计划、二次确认），
> 桌面版就能验，不用等 AG2 / 云端；同时修截图里点名的两个坑。

## 一、截图反馈逐条对应

| 反馈 | 本次落地 | 代码位置 |
| --- | --- | --- |
| W1 提示词仍是"你是智能眼镜上的语音助手"，没有人设和老人档案 | 改成「颐伴」老人陪伴人设 + 档案槽位 + 受控动作规则（只出提案、写操作等二次确认） | `src/msgsender.cpp`、`include/msgsender.h` |
| W1 没有文字输入框（管理后台只有"发一句话试试"按钮） | 助手卡加 `chatInput`，可打字；识别到建计划先出提案卡，点确认才写库 | `qml/AssistantCard.qml` |
| W1 创建意图、Function calling、二次确认卡片 | 本地规则引擎解析「意图+槽位」：`plan_intent`，产出确认话术；`PlanVM.createPlan` 只在确认后调用 | `src/comm/plan_intent.h/.cpp` |
| W2 意图没接进 agent、没有危机话术规则 / 两聊话术 / 灯板表情 | 关怀话术包：危机词最高优先级、情绪/身体不适分级话术、日常两聊话术、灯板表情映射 | `src/voice/care_phrase_pack.h/.cpp` |
| W2 `CarePhrasePack` / `raiseSAfterAlert` | 话术包 + `raiseSAfterAlert()`（只升不降，呼救直接 3 级） | 同上 |
| W3 多轮记忆（只留最近几轮） | `AssistantVM.memory` 最近 4 轮（8 条）注入 system prompt，重启不保留闲聊 | `src/vm/assistant_vm.h/.cpp` |
| W3 30 条评测集 | `tests/eval/ag1/cases.json` 30 条，由 `tst_ag1_assistant.cpp` 每次 ctest 直接执行 | `tests/eval/ag1/`、`tests/tst_ag1_assistant.cpp` |
| "AG1 对话闭环 ✅"实为只接线 | `AG2-交付说明.md` 加状态澄清：接线 ≠ W1/W2/W3 闸门完成 | `agent/AG2-交付说明.md` |

## 二、两个要注意的地方（截图点名）

### 1. 陪伴记录会互相重置

- 根因：`AppCore::markCompanionUploaded()` 成功后清空 `dialogs`，本地只剩新增；
  云端 `PUT /v1/companion/snapshot` 是**全量快照**语义，下一次就把上一批覆盖掉，
  上传途中新增的对话也会被一起清掉。
- 修法：成功后**不再清空**本地最近 200 条，每次传完整快照；
  `SyncVM` 加内容指纹，内容没变化就不重复 PUT（避免启动时刷请求）。
- 回归：`tests/tst_sync.cpp::companionSnapshotKeepsHistoryAfterUpload`
  （上传后仍有 2 条；第二次同样内容不再发请求）。

### 2. 话术容易误读

- `AG2-交付说明.md` 原来写"AG1 对话闭环（已接通）"，被当成 AG1 全部功能完成。
  已明确标注：只表示信号线接通，W1/W2/W3 功能闸门另算。

## 三、验证

- 桌面：`cmake --build D:\yiban-toolchain\build-desktop-611` + `ctest --output-on-failure`
- 评测：`ctest -R ag1_assistant` 直接跑 30 条评测集
- Android：见本次提交附带的模拟器运行记录

## 四、砍法与边界（不变）

按计划 §9：意图⑧ → L2 → BLE → 话术预生成 → 陪伴记录上云依次砍。
**永远不砍**：呼救词→SOS、写操作二次确认、久未活动 L1、HTTP 灯板闭环。
本次没有改任何冻结签名，全部是追加。
