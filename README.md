# 颐伴 · 老人提醒端（QML / Android）

面向独居老人的提醒前端，按 [`agent/需求分析.md`](agent/需求分析.md) 与
[`agent/需求扩展与技术路线.md`](agent/需求扩展与技术路线.md) 的适老化约束实现。
界面全部用 QML 编写，**QML 不直接碰数据**：页面只调用 6 个 C++ 门面（ReminderVM /
PlanVM / RecordVM / SyncVM / DeviceVM / ProfileVM）的方法、只读它们的属性。
接口形状、状态机、错误码已冻结在
[`docs/端上接口规范_v1.1.md`](docs/端上接口规范_v1.1.md)，
给后端队友的落点与顺序见 [`docs/后端交接清单.md`](docs/后端交接清单.md)。

<img src="screenshots/14-demo-home.png" width="300" alt="演示模式首页：问候、设备与同步状态、“现在该做”主卡、今日进度、四个入口、底部紧急呼救" />

## 页面

| 页面 | 说明 |
| --- | --- |
| 首页 | 问候 + 日期时间；设备连接状态 + 手动同步按钮；“现在该做”主卡（过时显示“已过 N 小时”，可直接点完成 / 稍后，完成后 5 秒内可撤销）；今日进度按做完 / 错过 / 还没做分段；一行四个图标入口；底部 SOS 长按条（写明打给谁）；初始无数据时显示引导 |
| 提醒 | 按“待完成 → 已错过 → 已完成”分组；待完成是大卡（完成 / 推迟），已完成收成小条，留“管理”和“撤销”（撤销不会当场弹全屏；有效期内撤销算推迟一次，10 分钟后再提醒）；明天的提醒默认折叠；新建入口；空数据时显示空态 |
| 新建提醒 | 分三步：做什么（常用模板 + 名称、剂量、说明）、几点（±15 分钟 + 常用时刻）、多久一次（重复方式 + 过时能否补做）；保存前一句话总结；校验名称与已过时间 |
| 记一笔 | 喝水 8 杯（杯子图标，可“少记一杯”）、睡眠起止、活动累计；一键记录，不需要打字 |
| 统计 | 近 7 天 / 近 30 天切换；环形完成率 + 一句鼓励、全部做完天数、漏做次数、两色柱状图（全做完 / 没全做完）、语音播报总结、生活记录趋势 |
| 设置 | 三档字号、语音播报、夜间安静、演示模式开关、家人电话、配对状态、看护人后台入口、演示工具 |
| 看护人验证 | 必须照抄“我是看护人”五个字；60 秒未完成自动回主界面；上下两个退出键 |
| 管理后台 | 修改紧急联系人、服务器地址、查看同步状态和操作日志；仅验证成功后进入；给看护人用，走普通 App 字号，不随老人选的字号档放大 |
| 全屏提醒 | 深锈红底、按事项配图标、时间旁“已过 N 小时”、大号事项名、剂量/备注、升级倒计时横幅（2 分钟加强播报、到时通知家人）、112dp 确认按钮、稍后 10 分钟（键上写还能推几次）、再听一遍 |
| 紧急呼救 | 首页长按 3 秒 → 5 秒倒计时可取消 → 显示拨号和短信请求结果 |

## 演示模式

应用启动时是**空白真实数据**：没有提醒、没有记录、没有联系人姓名。
设置页的“演示模式 → 使用演示数据”开关打开后，才切换到陈奶奶的 4 条提醒、2 条已完成、
3 杯水、睡眠和活动记录；关掉开关回到原来的真实数据。

- 真实域与演示域各保存一份完整快照（计划、occurrence、记录、事件、档案）；
- 切换时先保存当前域，再载入目标域，并用目标域的 occurrence 重建今日列表，状态不会串；
- “恢复演示数据”只重置演示域，真实数据保持不动；“演示工具”也只在演示模式显示；
- 演示模式的改动不会写回真实域，真实域在演示模式期间完全冻结。

更多截图在 [`screenshots/`](screenshots/)：

- [提醒列表](screenshots/02-reminders.png)
- [新建提醒](screenshots/03-add-reminder.png)
- [记一笔](screenshots/04-record.png)
- [统计](screenshots/05-stats.png)
- [设置](screenshots/06-settings.png)
- [全屏到点提醒](screenshots/07-reminder-fullscreen.png)
- [紧急呼救](screenshots/08-sos-call.png)
- [今日完成后显示明天](screenshots/10-next-day.png)
- [看护人验证](screenshots/11-caregiver-gate.png)
- [管理后台](screenshots/12-admin.png)
- [设置页底部的看护人入口](screenshots/13-settings-admin.png)
- [演示模式下的首页](screenshots/14-demo-home.png)
- [设置页的演示模式开关](screenshots/15-demo-switch.png)

> 01 / 02 / 05 是默认的空白真实数据；其余带数据的页面截图是在设置里打开“演示模式”后拍摄的。

## 运行

桌面预览（需要 Qt 6.7+，含 QtQuick.Controls / QtTextToSpeech / QtSql / QtNetwork）：

```bash
cmake -S . -B build-desktop -DCMAKE_PREFIX_PATH=/opt/Qt/6.11.1/gcc_64
cmake --build build-desktop -j6
./build-desktop/yiban_android_app
```

单元和界面测试（状态机、同步、提醒与呼救流程、语音逻辑、外设板链路等）：

```bash
cmake -S . -B build-verify -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_PREFIX_PATH=/opt/Qt/6.11.1/gcc_64 -DBUILD_TESTING=ON
cmake --build build-verify -j6
QT_QPA_PLATFORM=offscreen ctest --test-dir build-verify --output-on-failure
```

Android APK（Qt 6.11.1 Android arm64 kit，需 SDK/NDK 与 JDK）：

```bash
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=/opt/Qt/6.11.1/android_arm64_v8a/lib/cmake/Qt6/qt.toolchain.cmake \
      -DQT_HOST_PATH=/opt/Qt/6.11.1/gcc_64 -DBUILD_TESTING=OFF
cmake --build build --target apk -j6
# 产物：build/android-build/yiban_android_app.apk
```

`AUTO_INSTALL_APK` 默认关闭；需要构建后自动 `adb install -r` 时加
`-DAUTO_INSTALL_APK=ON`。

> 本机沙箱中 `~/.gradle` 与 `~/.android` 不可写，构建时临时把
> `GRADLE_USER_HOME` / `ANDROID_USER_HOME` 指到工作区即可；正常开发机不需要。

静态检查：

```bash
/opt/Qt/6.11.1/gcc_64/bin/qmllint -s qml/*.qml   # 只看语法错误
```

> 单文件模式解析不到 qmldir 里的 facade 单例，会报一批 `missing-property` / `unqualified`
> 的误报；运行时以离屏启动无告警为准。

离屏截图（用于回归检查每个页面，不需要显示器；钩子只在 `YIBAN_DEV_SHOTS` 构建里生效）：

```bash
cmake -S . -B build-shots -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_PREFIX_PATH=/opt/Qt/6.11.1/gcc_64 -DCMAKE_CXX_FLAGS=-DYIBAN_DEV_SHOTS
cmake --build build-shots -j6

QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  YIBAN_SHOT=$PWD/screenshots/01-home.png YIBAN_SHOT_DELAY=1600 YIBAN_PAGE=home \
  ./build-shots/yiban_android_app

# YIBAN_PAGE:          home / reminders / add / record / stats / settings
# YIBAN_SHOT_OVERLAY:  reminder（全屏到点提醒）/ call（呼救倒计时）
```

## 适老化设计

### 1. 字体大且可调

所有字号集中在 [`qml/Theme.qml`](qml/Theme.qml)，禁止在页面里逐处写死。默认档位为
115%，三档分别为 100% / 115% / 130%：

| 语义 | 基准 px（100%） | 默认实际 px（115%） |
| --- | ---: | ---: |
| display（大数字） | 68 | 78 |
| hero（统计数字） | 46 | 53 |
| title | 38 | 44 |
| heading（卡片标题） | 30 | 35 |
| body（正文） | 26 | 30 |
| label（辅助说明） | 22 | 25 |
| button | 28 | 32 |

设置页切换字号会改 `theme.scaleLevel`，所有 `theme.px()` 与字体绑定一起重算，
不需要重启。`AppText` 统一处理字体、颜色、换行与行高（`lineHeight: 0.9`，
抵消 Noto Sans CJK 偏大的自然行高，避免大字号把卡片撑破）。

### 2. 对比度

主色板与实测 WCAG 对比度（[`qml/Theme.qml`](qml/Theme.qml)）：

| 组合 | 对比度 |
| --- | ---: |
| 正文 `#211A12` / 米白 `#FAF4E8` | 15.7:1 |
| 次要文字 `#584B3C` / 米白 | 7.7:1 |
| 主色 `#175E2C` / 白 | 7.9:1 |
| 提醒正文 `#FFF4E2` / 深锈红 `#3B1002` | 15.3:1 |
| 提醒强调 `#FFC24B` / 深锈红 | 10.4:1 |
| 白 / 危险红 `#B3261E` | 6.5:1 |

全部高于 WCAG AA 的 4.5:1，正文接近 AAA。状态不只靠颜色，同时用文字标签
（已确认 / 待确认 / 已推迟 / 已错过 / 已通知家人）。

### 3. 不容易误触

- **点击目标**：普通可点区域 ≥ 64dp；按钮 72dp；主按钮 88dp；提醒确认按钮 112dp。
- **防连点**：所有按钮 400ms 去抖；开关 300ms 去抖；重复点不会重复提交。
- **二次确认**：删除提醒、恢复演示数据、给家人拨号都弹大按钮确认框。
- **5 秒撤销**：确认提醒、喝水记录后底部出现撤销条，5 秒内可反悔。
- **SOS 两道闸**：首页 SOS 必须长按 3 秒（带进度条），松手即取消；随后 5 秒倒计时，
  期间可点“取消呼救”。
- **提醒页不可误关**：到点提醒全屏显示，返回键被拦截，必须选“我已吃好”或“稍后”。
- **稍后限次**：每条提醒最多推迟 3 次，避免一直推迟导致漏服。
- **布局防误触**：首页只保留 4 个 2×2 大入口，单屏选项不超过 4 个；导航与操作按钮
  全宽或半宽，避免小图标并排。
- **看护人后台两道门槛**：入口放在设置页最底部；进入后必须先到验证页，照抄“我是看护人”
  五个字。60 秒没输完自动回主界面，点退出或按返回键也直接退出。

### 4. 事件提醒醒目

- 全屏深锈红渐变 + 呼吸琥珀描边，和日常米白界面形成强反差。
- 默认 115% 下约 53px 事项名（最大）、35px 时间，剂量/备注分层；主按钮白底深字，112dp 高。
- 打开时语音播报（`QtTextToSpeech`，中文），可点“再听一遍”。
- 2 分钟未处理，自动 toast 并标记“已通知家人”；底部显示剩余推迟次数。
- 提醒数据到点由 `AppCore` 每秒检查（时间源可换成服务端偏移），真实接入后改为推送 + 轮询兜底。

### 5. 老人操作路径

- 确认吃药：看到全屏提醒 → 点“✓ 我已吃好” → 5 秒内可撤销。
- 推迟：点“稍后 10 分钟” → 到点再次全屏提醒（最多 3 次）。
- 记录喝水：首页“记一笔” → “＋ 我喝了一杯水” → 5 秒内可撤销。
- 呼救：长按底部 SOS 3 秒 → 5 秒内可取消 → 自动通知家人。

## 结构

```text
qml/
  Main.qml              ApplicationWindow、StackView、覆盖层、Toast/UndoBar、返回键，
                         统一接 VM 的 commandRejected/toast/reminderDue
  Theme.qml             字号/间距/触控尺寸/色板，全局 uiScale
  Fmt.qml               纯展示函数（时间、问候、统计汇总），pragma Singleton
  Undo.qml              5 秒撤销条的 UI 计时，pragma Singleton
  Notify.qml            页面级轻提示通道，pragma Singleton
  HomePage.qml          首页
  RemindersPage.qml     今日提醒列表
  AddReminderPage.qml   新建提醒（构造冻结的 rule JSON）
  RecordPage.qml        喝水/睡眠/活动记录
  StatsPage.qml         7/30 天统计
  SettingsPage.qml      设置与演示工具
  CaregiverGatePage.qml 看护人验证缓冲页（60 秒超时）
  AdminPage.qml         看护人管理后台（联系人、网络、同步、外设板、AI 助手、操作日志）
  BoardCard.qml         管理后台的“外设板”卡片：蓝牙扫描 / 绑定 / 看链路通不通
  AssistantCard.qml     管理后台的“AI 助手”卡片：接入方式、地址与模型、试发一句
  ReminderScreen.qml    全屏到点提醒
  CallScreen.qml        呼救倒计时
  SosButton.qml         长按 3 秒 SOS
  AppButton / AppText / NavTile / NavRow / HeaderBar / StateChip
  Field / ToggleRow / ConfirmDialog / Toast / UndoBar / BarChart
src/vm/
  reminder_vm.*         ReminderVM：today/current/confirm/snooze/undo/escalate/sos
  plan_vm.*             PlanVM：plans/todaySummary/createPlan/updatePlan/deletePlan
  record_vm.*           RecordVM：records/stats7/stats30/addWater/markSleepStart/...
  sync_vm.*             SyncVM：syncState/lastSyncTs/pendingCount/retrySync
  device_vm.*           DeviceVM：pair/speak/sos/enterKiosk/TTS
  profile_vm.*          ProfileVM：老人与家人档案
  log_vm.*              LogVM：操作日志 entries/count/note/clear（管理后台用）
  board_vm.*            BoardVM：外设板（雷达 + 灯板 + 确认键）的扫描/绑定/连接状态，给管理后台看
  assistant_vm.*        AssistantVM：大模型接入配置 + ask/replyReady（云端 API 或 Ollama）
  app_core.*            端上数据核心（SQLite 落库、状态机、升级链、暂停）
  facade_errors.h       错误码 → 中文文案
src/comm/
  http_client.*         唯一 HTTP 落点
  connection_probe.*    管理后台“测试连接”：对服务器地址真发一次请求
  device_link.*         到外设板的链路抽象：send/received/isUp，一行一条 JSON 的编码与拼行
  ble_link.*            DeviceLink 的 BLE 实现：串口透传服务、主机心跳、绑定与自动重连
include/ + src/
  devicehandler.*       BLE 底层：扫描、连接、GATT、按 MTU 分包（由 ble_link 使用）
  msgsender.*           大模型请求：OpenAI 兼容 API / Ollama，配置存 QSettings（由 AssistantVM 使用）
                        两个都是从旧项目带过来的，QML 不直接碰；devicehandler 里的音频流控和
                        BoardProtocol 是旧项目音频板的东西，本项目的外设板不负责音频，用不到
tests/
  tst_app_core.cpp      facade 契约单测
  tst_connection_probe.cpp  测试连接的探测逻辑（本机假服务器，不需要外网）
  tst_device_link.cpp   外设板链路的分行与解析（拆包、粘包、脏行、超长行）
tools/
  fake_board.py         假外设板：用 Linux 电脑的蓝牙冒充外设板，固件没写出来前联调 BLE 链路
docs/
  端上接口规范_v1.1.md   ★ 冻结的接口/形状/状态机/错误码
  后端交接清单.md       给 B1/B2 的逐文件落点与顺序
  fixtures/             HTTP 请求/响应样例
screenshots/            设计验收截图
```
## 接口与分层

页面只表达意图，数据与状态全在门面之后：

```text
qml 页面 ──调用──▶ ReminderVM / PlanVM / RecordVM / SyncVM / DeviceVM / ProfileVM
                            │
                            ▼
                    AppCore（状态机 + 存储 + 事件队列）  ←── HttpClient（唯一网络出口）
```

| UI 动作 | 门面调用 | 后端落点 |
| --- | --- | --- |
| 今日提醒 / 下一条 | `ReminderVM.today` / `ReminderVM.current`；今天完成后用 `ReminderVM.next` 显示明天 | `GET /v1/state?since=` |
| 完成 / 推迟 / 撤销 | `ReminderVM.confirm/snooze/undo` | `POST /v1/events` |
| 通知家人 | `ReminderVM.escalate` | `POST /v1/events` + `POST /v1/alarm` |
| 新建 / 修改 / 删除提醒 | `PlanVM.createPlan/updatePlan/deletePlan` | `POST/PATCH/DELETE /v1/plans` |
| 喝水 / 睡眠 / 活动 | `RecordVM.addWater/markSleepStart/addActivity` | `POST /v1/records` |
| 统计 | `RecordVM.stats7/stats30`（端上从 occurrence 历史算） | 本地计算，`GET /v1/state` 提供原料 |
| 呼救 | `ReminderVM.sos` / `DeviceVM.sos` | `POST /v1/alarm`（`source:"manual"`） |
| 配对 | `DeviceVM.pair` + `ProfileVM.applyProfile` | `POST /v1/pair` |
| 同步状态 | `SyncVM.syncState/lastSyncTs/pendingCount/retrySync` | `GET /v1/state?since=` 的 `next_seq` 游标 |

三条约定（详见 [`docs/端上接口规范_v1.1.md`](docs/端上接口规范_v1.1.md)）：

- 方法只发意图、不返回值；失败走 `commandRejected(code, message)`，由 Main 统一弹 Toast。
- `event_id = uuid5(occurrenceId:action:ts:seq)`；连点由状态机拒绝，不靠 id 去重。
- `occurrenceId` 端上生成：`planId * 1e9 + (julianDay % 1e7) * 100 + 当天序号`。

## 已知边界

- 锁屏/灭屏的到点提醒走 **系统精确闹钟 + full-screen intent**（`android/src/com/yiban/elder/`）：
  到点由 `AlarmReceiver` 弹全屏通知，锁屏也会亮屏并把应用顶上来；`BootReceiver` 负责关机重启后重建闹钟。
  没有引入前台服务——精确闹钟已经够用，常驻通知对老人是噪音。细节见
  [`agent/B2_交付说明.md`](agent/B2_交付说明.md)。
- 无 TalkBack 读屏支持：Qt QML 的无障碍树在 Android 上能力有限；本设计以大字、高对比、
  语音播报为主要补偿手段。
- 当前进度和待办见 [`agent/待办_1124_总清单.md`](agent/待办_1124_总清单.md) 开头的快照。
- 真实数据（计划、记录、事件、紧急联系人）落在本机 SQLite，重启保留；演示数据由 `AppCore::seedDemo()` 预置，
  和真实数据域分开，切换演示模式不会互相覆盖。
  设备级设置（语音开关、夜间安静、服务器地址、配对 token）已用 `QSettings` 落盘
  （`src/comm/app_settings.cpp`），重启后保持；字号档位仍只在内存里，属 QML 侧状态。
- 提醒和助手都用 App 自带的声音（`src/alarm_tts.*`，模型见 `third_party/sherpa-onnx/README.md`），不依赖手机的 TTS 引擎。
  刚打开 App 的几秒模型还在加载，这时说话走系统 TTS。**模型的训练数据仅限非商业用途**，商用或上架前必须更换。
- 设置页的「叫一声就应」是唤醒词监听（AG2 · S4）：默认关闭，打开后会在本机听「小伴小伴」，
  喊一声应「我在」，接着说一句话会识别成文字并转给对话助手。答完会接着听下一句，不用每句都喊；
  8 秒没人说话、说「不聊了」、到点提醒就结束（另有 30 轮的兜底上限），要再喊一声。
  **唤醒词和说的话都在本机识别**，声音不出手机；识别出的文字里，闲聊和改、删提醒的话会发给管理后台配置的大模型（提醒清单不发），
  对话内容会上传家庭云端（陪伴记录）。连喊两声「救命救命」会进入 5 秒可取消倒计时，之后拨号+短信，
  没填紧急联系人时打开 120 拨号界面
  （同一条语音呼救 60 秒内只发一次）；需要**保持屏幕常亮并停在颐伴里**（App 会加
  `FLAG_KEEP_SCREEN_ON`），锁屏/切到别处就听不到了，紧急情况请按首页呼救键。
- 打开「叫一声就应」后麦克风从可选权限变成必需权限；首页的缺权限提示会按此切换文案。
- 大模型问答（`AssistantVM`）已接语音输入（唤醒后一句）与播报，但只在管理后台配好
  服务地址/密钥后可用（设置 → 管理后台 → 助手）。
- 外设板通过 Wi-Fi 接入。S3 负责雷达和确认键，C3 控制灯板。在配套硬件仓库 `caremate_hardware` 运行 `python tools/pair_wifi.py --app ../yiban_android_app`，按实际目录修改路径。安装 Qt HttpServer，重新配置 CMake，确认输出 `Board transport: Wi-Fi HTTP`。App 使用明文 HTTP 监听 8080，仅限可信测试网络。不要公开配对文件、固件或含密钥的 APK。
  - 手机热点模式使用 `s3-radar-phone` 和 `c3-panel-phone` 固件。打开 2.4 GHz 热点，保持 App 在前台，在管理后台的外设板卡片查看两块板和雷达的状态。
  - Android x86_64 模拟器使用 `s3-emulator` 和 `c3-emulator` 固件。两块板指向电脑的局域网地址和 8080 端口，在硬件仓库运行 `python tools/emulator_bridge.py <电脑IP> <S3地址> <C3地址>`，通过 ADB 转发到模拟器。首页可查看双板状态和雷达读数。
  - 双板在线后可启动联动演示。有人亮绿灯，雷达报告连续静止 15 秒后闪红灯，无人熄灭。红灯时短按 BOOT，蓝灯亮约 1.5 秒后结束演示。演示回执不写入正式提醒，正式提醒优先。
  - 桌面端安装 Qt HttpServer 后可运行 `ctest -R "wifi_board|device_link|board_flow" --output-on-failure`。Wi-Fi 测试使用回环地址和临时端口，无需真实配对文件。
  - 蓝牙备用版用 `-DYIBAN_WIFI_BOARD=OFF` 和硬件 `s3-phone` 固件，在管理后台扫描 `YB-xxxx`。未生成 wifi_pair.h 时也会使用蓝牙。
  手机全屏、首页和灯板共用 AppCore 的当前提醒。Wi-Fi、BLE 均只下发一条可操作提醒，短按确认、长按稍后提醒。回执须匹配当前设备和提醒编号，Wi-Fi 还校验 revision。切换时约 3 秒内按键无效。已推迟的提醒仅显示，可在手机上提前完成。
  - Wi-Fi 演示版启动时监听所有 IPv4 网卡，使用共享密钥，持有密钥者可以代为确认。仅在可信测试网络启用，管理后台关闭监听只影响本次运行。S3 离线会清空 C3 的提醒显示。
  - Wi-Fi 演示版没有前台保活服务，息屏或切到后台时灯板和按键可能失效。没有板上呼救通道（`home/alarm`），呼救请用手机 SOS。
  已确认和已错过状态仅在当前提醒结束时下发，重连不补发历史。蓝牙实机收发及息屏保活仍需实测。
- 新建页面向老人只暴露“每天 / 每周 / 每月 / 仅一次”四种常用重复（对应规则 JSON 见规范 §6）；
  interval / course / meal_offset 不进端上，更适合放到照护者端或后续“高级选项”。
- 应用为竖屏锁定；若后续要做平板/横屏，需要重新排 2×2 入口与统计图。
- “特大字号”下部分页面（首页、设置、表单）需要上下滑动才能看到全部内容；这是为了保证字号不缩小、不裁切而做的取舍。默认“大字号”下首页四个入口和 SOS 仍在一屏内。

## Android 系统集成

所有系统能力都收在两个地方，其余代码一律不碰 Android API：

- `src/platform/platform.{h,cpp}`：C++ 侧唯一入口（桌面构建是安全空实现，PC 上照常跑）；
- `android/src/com/yiban/elder/*.java`：`YibanPlatform`（权限/通知/闹钟/拨号/短信/屏幕固定）、
  `AlarmStore`（闹钟影子记录）、`AlarmReceiver`（到点弹全屏通知）、`BootReceiver`（开机重建）。

| 能力 | 实现 | 需要用户授权 |
| --- | --- | --- |
| 到点提醒（应用内） | QML `ReminderScreen` | 否 |
| 到点提醒（锁屏/后台/进程被杀） | `AlarmManager.setAlarmClock` + 全屏通知 | 通知、闹钟和提醒 |
| 关机重启后继续提醒 | `BOOT_COMPLETED` → 按影子记录重排 | 否 |
| 紧急呼救 | `ACTION_CALL` 拨号，失败降级短信，再失败提示播 120 | 电话/短信 |
| 老人机模式 | `startLockTask()`（无设备管理员时是系统“屏幕固定”） | 否 |
| 语音播报 | App 自带的声音（离线 Matcha 模型），用不了时才走系统 TTS；桌面是 `QTextToSpeech`。夜间安静只静音“到点自动播报” | 否 |

首次启动会申请通知权限；配对成功后依次申请电话、短信权限（错开 1 秒，系统一次只处理一个弹窗）。
精确闹钟权限被拒时自动退化成非精确闹钟（可能晚几分钟），并在设置页提示去打开。


## 验证

- `qmllint -s qml/*.qml`：无语法错误（facade 单例的误报见“运行”一节说明）。
- `ctest`：18 组全绿（2026-12-20，桌面 Qt 6.11.1）；`BUILD_TESTING=ON`（默认）即可跑，
  组名以 `ctest -N` 为准。
- 桌面 `build-desktop` 编译通过，离屏启动无 QML 运行时错误。
- Android `build` 的 `apk` 目标构建通过，产物 `build/android-build/yiban_android_app.apk`。
- 14 张页面截图 412×915，由开发构建的截图钩子生成（`YIBAN_DEV_SHOTS=ON`，
  环境变量 `YIBAN_SHOT` / `YIBAN_PAGE` / `YIBAN_SHOT_OVERLAY` / `YIBAN_DEMO`），提交前人工看过每页。
