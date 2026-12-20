<!-- 作用：PR #19（feat/stage2-hardware @ ff914bd）代码审计：Wi-Fi 接入 S3 雷达/确认键与 C3 灯板。列出必改项、应改项、建议项和合并条件 -->
# 代码审计：PR #19 Wi-Fi 接入 S3 雷达、确认键和 C3 灯板

| 项 | 内容 |
|---|---|
| PR | [fspro7967/yiban_android_app#19](https://github.com/fspro7967/yiban_android_app/pull/19) `feat(board): 通过 Wi-Fi 接入 S3 雷达、确认键和 C3 灯板` |
| 分支 | `feat/stage2-hardware` @ `ff914bd`，基于最新 main `440643e`，没有冲突，没有 CI、没有 review |
| 提交 | `5fc37be` 接收雷达、下发提醒、校验回执；`ff914bd` 分别显示 S3/C3、联动演示、模拟器首页。两个提交都没有正文 |
| 规模 | 13 个文件，+566/−33。新增 `src/comm/wifi_link.{h,cpp}`、`src/vm/board_reminder.h`、`tests/tst_wifi.cpp` |
| 作者 | 123Heyichen |
| 审计日期 | 2026-12-19 |
| 审计方式 | 6 个维度分头审查（WifiLink 状态机、BoardVM 业务集成、安全、构建测试、QML/安卓、规范文档），每个维度再由一名独立核实者复跑并尝试反驳，最后由一名查漏者找跨维度问题。P0 条目由主审计者重跑实验确认。审计没有改动 PR 代码。 |

**验证条件**：本机有 Qt 6.11.1 gcc_64（含 HttpServer）。

- 按 PR 头完整编译（没有 `wifi_pair.h`，App 走 BLE），`ctest` **12/12 通过**，`wifi_board` 用时 19.6 秒。
- 放一个假的 `wifi_pair.h` 编译 Wi-Fi 版 App，**编译通过**，`wifi_board`、`device_link` 通过。
- 自写实验：用真实 `BoardVM` + `AppCore`（注入时钟）+ `WifiLink`（回环端口），通过 HTTP 模拟 S3/C3 轮询和按键，跑多条提醒的时间线。下文标"实跑"的都基于这些实验。
- **没有验证**：安卓真机/模拟器、息屏与后台冻结、真实热点、S3/C3 固件（硬件仓库本机没有固件代码）。

行号以 `ff914bd` 为准。

---

## 0. 结论先说

- **还不能合并。** 必改 3 条（§2），都出在新写的"单键只对应一条提醒"选择规则上：**按一下确认键，确认的可能不是老人正在看、正在吃的那条药**。三条都已实跑复现。建议改法见 [方案_PR19_统一当前提醒来源.md](方案_PR19_统一当前提醒来源.md)。
- **Wi-Fi 链路本身写得扎实。** revision 防重复回执、演示让位给正式提醒、`forget`/`resume` 反复调用都实测正确，提醒标题不经 HTTP 下发。
- **应改 5 条（§3）**：Wi-Fi 版跳过了前台保活服务（B2‑2 在 Wi-Fi 路径上倒退）；不带密钥就能把 App 内存撑爆；Wi-Fi 版没有板上呼救通道而 B2‑6 记为已完成；推迟满 3 次后长按无反馈；新的 BoardVM 逻辑没有单测。
- **作者自述的验证属实**：`wifi_board`、`device_link` 两项单测确实通过，但它们没有覆盖多条提醒并存的场景，所以没抓到 §2 的问题。

---

## 1. 这次 PR 做了什么

| 内容 | 位置 | 实际状态 |
|---|---|---|
| `WifiLink`：Qt HttpServer 监听 `AnyIPv4:8080`，路由 `/home/display`（S3/C3 轮询）、`/home/presence`（雷达）、`/home/ack`（按键） | `src/comm/wifi_link.cpp` | 状态机基本正确（实跑）；有 5 处小问题（§4） |
| `X-Board-Key` 共享密钥鉴权，密钥在本地生成的 `wifi_pair.h`，缺文件回退 BLE | `wifi_link.cpp:15-18`、`CMakeLists.txt:286-296` | 回退成立；安全面见 §3.B、§4 |
| `BoardReminder::select`：只挑一条提醒给按键，escalated > notified > snoozed，同级取 dueTs 最早 | `src/vm/board_reminder.h` | **规则有误，导致 §2 三条必改** |
| `BoardVM`：ack 必须匹配 `m_activeId` 和设备名；推送从"全部"改为"一条"；新增 `cleared`/`off`；监听 `escalationChanged` | `src/vm/board_vm.cpp` | 对 BLE 也生效，PR 描述没说（§4） |
| 演示模式：有人绿灯、静止 15 秒闪红、短按蓝灯 1.5 秒结束，不写正式记录 | `wifi_link.cpp:28-40、94-117` | 主流程正确；雷达超时会打断蓝灯（§4） |
| 管理卡区分 S3/C3 在线、演示按钮；x86_64 模拟器首页显示雷达读数 | `qml/BoardCard.qml`、`qml/HomePage.qml` | 读代码无大问题；真机首页只看 S3（§4） |
| 单测 `tst_wifi`（回环端口）与 `tst_device_link::selectsOneActiveReminder` | `tests/` | 通过；粒度粗，没测多条提醒（§3.E） |

---

## 2. 必改（P0）：按键确认到错误的提醒

**建议统一改法**：由 `AppCore` 维护唯一的"当前提醒"，手机全屏、首页和灯板都读它，详见[方案文档](方案_PR19_统一当前提醒来源.md)。下面各条的"改法"是它在该场景下的要点。

三条的共同根源：`BoardReminder::select` 每次都从头重选，不保持当前这条（`previous` 只用于判断终态），同级按 dueTs 最早取，而且手机全屏弹窗（`Main.qml:293-297`，只认第一条 `reminderDue`）和灯板各选各的。灯板不显示标题，两条提醒灯色相同时，切换在灯上**完全看不出来**。

### P0-1 灯板悄悄换成另一条提醒，和手机全屏不是同一条

`src/vm/board_reminder.h:22-29`、`src/vm/board_vm.cpp:244-247`

**场景**（实跑）：B 07:58 到点，在手机上点了稍后（到 08:08）。A 08:07 到点，手机全屏弹出 A，灯板也是 A（黄灯常亮）。08:08 B 重新到点，两条都是 notified，B 的 dueTs 更早，灯板切到 B，**仍是黄灯常亮**；手机全屏还是 A。08:09 A 升到 2 级，灯板切回 A（红）；08:10 B 也到 2 级，灯板又切到 B（红）。老人看着手机上的 A 吃完药按一下：**HTTP 200，B 记为已确认，A 继续响。**

revision 只能挡住切换那一刻正在路上的按键，切换之后的按键是合法的。

**改法**：手机和灯板读同一个 `AppCore::activeOccurrenceId()`；当前这条没处理完时，同级的新提醒不能顶掉它。只给 `select` 加"保持当前这条"能修掉这个例子，但两套选择逻辑还在，其他时序仍可能错开。

### P0-2 升级后的旧提醒占住灯板一整天

`src/vm/board_reminder.h:20-26`、`src/vm/app_core.cpp:594-603、1333`

`AppCore` 中 escalated 状态不会过期转 missed（tick 只处理 notified/snoozed）。新规则给 escalated 最高级，同级取最早。所以当天只要有一条提醒升级没人确认，**之后所有提醒都上不了灯板**。

**场景**：08:00 降压药没确认，08:15 后升级为红灯。12:00 午饭药到点，通知栏提示的是午饭药，灯板**仍是早上那条的红灯**，没有任何变化。老人吃完午饭药按一下：**08:00 的降压药记为已确认**，午饭药继续等待确认（灯板和确认结果为实跑）。

手机全屏上是哪条，取决于早上那一页还在不在（读代码，没跑界面）：

- 还开着：全屏也停在早上那条，午饭药在手机全屏和灯板上都出不来（`Main.qml:294` 直接忽略）。
- App 中途重启过：启动时只恢复 notified、不恢复 escalated（`Main.qml:302-312`），中午全屏弹出的是午饭药，和灯板对不上。

**改法**：escalated 已经通知过家人，有新的 notified 时应让位；让位后窗口已过（`now > dueTs + windowMin`）就不再占灯。补单测。

### P0-3 确认后没有绿灯反馈，再按一次就确认了下一条（包括刚推迟的那条）

`src/vm/board_reminder.h:33`（`return best ? selected : end;`）

只要还有任何进行中的提醒，刚确认的那条就不会以 confirmed/绿灯下发，灯板直接切到下一条。README 写的是"已确认状态在当前提醒结束时下发"，这里恰好没下发。

**场景**（实跑）：07:55 B 到点，老人点了稍后（到 08:05）。08:00 A 到点，黄灯常亮。老人吃完 A 短按：A 已确认，但**灯没变绿，变成 B 的黄色呼吸**。老人以为没按上，再按一次：**B 也被记为已确认**，08:05 不会再响，实际 B 还没吃。两条同时 notified 时也一样，只是灯一直是黄色常亮。

**改法**：确认后先对 previous 下发 confirmed/绿灯保持约 3 秒，再推下一条（BoardVM 里用定时器延后），这段时间拒绝回执。snoozed 的提醒只显示、不接受按键确认。补单测。注意现有用例 `selectsOneActiveReminder` 的最后一条断言写的正是这个行为，要一起改。

> 旧代码推送全部提醒、接受任意 ack，本来就有歧义。但本 PR 明确宣称"单键只对应一条提醒"，又引入了与手机不一致的选择规则，所以这三条算本 PR 引入的问题。

---

## 3. 应改（P1）

### A. Wi-Fi 版跳过了前台保活服务，B2‑2 在 Wi-Fi 路径上倒退

`src/vm/board_vm.cpp:73、80`

新加的 `if (!wifiMode())` 让 Wi-Fi 构建不再启动 `ConnectionService`，也没有其他保活手段，只在管理卡和 README 写了"保持应用在前台"（老人看不到管理卡）。切到别的 App 后进程降为 cached，Android 14 起默认被冻结，8080 不再应答；解冻时 15 秒超时立即判 S3 离线，按键回执丢失。手机自己的闹钟响铃不受影响，所以不会漏响，但灯板和按键失效（读代码，未上真机）。

光删掉判断不够：前台服务目前在 S3 上线后才启动，进程被冻住时 S3 根本上不了线；而且 Android 14 的 connectedDevice 前台服务需要前置权限，Wi-Fi 版不申请蓝牙权限，manifest 里也没有 `CHANGE_NETWORK_STATE`，`startForeground` 会抛异常并被静默吞掉。

**改法**：`resume()` 监听成功时（App 在前台）就启动前台服务，`forget()` 时停；manifest 加 `CHANGE_NETWORK_STATE`；通知文案去掉"蓝牙"；按 B2‑2 验收标准真机实测。暂不做的话，在 `agent/待办_1124_总清单.md` 的 B2‑2 下登记"Wi-Fi 演示构建暂不满足"。如果 Wi-Fi 版是交付主路径，本条应升为 P0。

### B. 不带密钥就能把 App 内存撑爆

`src/comm/wifi_link.cpp:136`

鉴权写在路由回调里，而 QHttpServer 要收完整个请求体才调回调。默认配置请求体上限 32 MiB、不限速、不限连接数，监听在 App 一启动（首页构造 BoardVM）就对所有 IPv4 网卡开放。

**实跑**：10 条连接各发 31 MiB 不收尾、不带密钥，App 内存从 14 MiB 涨到约 644 MiB；每 5 秒补 1 字节可以一直挂住（120 秒不回落）。在构造函数里加 `setMaximumBodySize(4096)` 和 `setRateLimitPerSecond(20)` 后同样攻击只到 23 MiB，服务端直接回 413。进程被杀后系统闹钟仍会响，但 README 写明数据只存在内存里，当天的确认和升级状态会丢失。

**改法**：上面两行配置，再用 `setWhitelist`（Qt 6.10 起）只放行私网/热点网段和 127.0.0.1；监听推迟到管理后台开启 Wi-Fi 外设板之后。

### C. Wi-Fi 版没有板上呼救通道，B2‑6 却记为已完成

`src/comm/wifi_link.cpp`（只有 3 条路由）、`src/vm/board_vm.cpp:124`

`WifiLink` 从不发出 `home/alarm`，BoardVM 的板子呼救分支在 Wi-Fi 构建里永远走不到；`POST /home/alarm` 返回 404（实跑）。`agent/待办_1124_总清单.md` 把 B2‑6"板子呼救键"记为完成，冻结清单也登记了 `home/alarm`。PR 描述和 README 都没提。

**改法**：二选一并写进 PR 描述和 README：加 `POST /home/alarm` 路由（S3 角色、鉴权、校验，复用现有 SOS 分支，补单测）；或者明确写"Wi-Fi 演示版不支持板上呼救，请用手机 SOS"，同步更新 待办_1124_总清单。

### D. 推迟满 3 次后长按，板端仍收到"成功"

`src/comm/wifi_link.cpp:122-127`、`src/vm/board_vm.cpp:113-119`

`/home/ack` 在 AppCore 处理之前就固定返回 200。`AppCore::snooze` 达到上限返回 `snooze_limit` 时，HTTP 仍是 200，操作日志仍记"板子按键（snooze）"，手机端没有任何提示（实跑）。

**改法**：让 BoardVM 把 AppCore 的结果交回 WifiLink，失败回 409/422 带原因；至少记日志、发 toast。

### E. BoardVM 新逻辑没有单测

`tests/tst_device_link.cpp:224` 只测了 `select` 纯函数的简单情况。ack 过滤（`m_activeId`、设备名）、单条推送、多条提醒并存、终态下发都没有测试，这正是 §2 三条能漏过去的原因。`tst_wifi` 是一个 19.6 秒的大用例，用真实计时器，重复跑 30 次都通过，但"演示让位给正式提醒"和"切换提醒后旧编号的回执被拒"没有断言（另写用例验证过，当前实现是对的）。

**改法**：把 §2 的三个场景写成 BoardVM 级单测（注入 AppCore 时钟 + 回环 WifiLink），完整用例表见方案文档 §6。

> D、E 两条核实者评为 P2。因为它们分别影响按键反馈和 §2 的回归保护，这里上调为 P1。

---

## 4. 建议（P2）

| # | 问题 | 位置 |
|---|---|---|
| 1 | 雷达 5 秒超时会把演示蓝灯提前熄灭并停掉 `blueTimeout`，演示不会自动结束，雷达恢复后又闪红（实跑） | `wifi_link.cpp:31、59、62-65` |
| 2 | C3 完全依附 S3：S3 掉线 15 秒后 `resetDisplay` 让 C3 灯也熄灭；只有 C3 在线时提醒推不下去（实跑）。若是设计如此，请在 README/UI 写明 | `wifi_link.cpp:44-52、159` |
| 3 | 雷达超时时伪造一条空 presence，管理后台"最近收到"显示一条板子没发过的消息（实跑） | `wifi_link.cpp:64`、`board_vm.cpp:93` |
| 4 | Wi-Fi HTTP 板协议（路由、请求头、字段类型、revision、`occurrence_id=-1` 演示回执、各状态码）和新增的 `state="cleared"` 在仓库内都没有文档；presence 必须是整数 0/1，发布尔值就 400，且 400 不留任何日志 | `wifi_link.cpp:83-93`、`docs/端上接口规范_v1.1.md` §4.8 |
| 5 | BoardVM 共用路径改变了 BLE 行为（只推一条、ack 需匹配 id 和设备名、新增 cleared），PR 描述只写"缺文件回退 BLE"；不匹配的 ack 静默丢弃不留日志；`tools/fake_board.py --ack` 说明和 待办_1124_总清单 B2‑5/B2‑6 未同步 | `board_vm.cpp:107-109、240-247` |
| 6 | 共享密钥：空串时鉴权失效；明文常量编进 `.so` 可被 `strings` 取出；持密钥者先 GET display 再 POST ack 即可代替老人确认用药。演示原型可接受，但 README 应写明"持密钥者可代为确认"和"App 在所有网络上常开监听" | `wifi_link.cpp:17`、`README.md:285` |
| 7 | `X-Board-Role` 客户端自报且缺省当 S3：C3 不带头就会把 S3 显示为在线 | `wifi_link.cpp:68-78` |
| 8 | 真机首页状态条只看 S3，C3 离线仍显示绿色"设备已连接"；8080 被占用与手动关闭监听显示成同一状态，"关闭 Wi-Fi 监听"重启后失效 | `HomePage.qml:224-236`、`board_vm.cpp:204` |
| 9 | 模拟器首页雷达读数格式与管理卡不一致（秒/分钟、厘米/米） | `HomePage.qml:269-270`、`BoardCard.qml:27-29` |
| 10 | 灯色规则分散两处：`lightColorFor` 和 `WifiLink::send`（snoozed→黄色呼吸、终态 ttl 3 秒）；Wi-Fi 下错过的提醒只红 3 秒就灭，BLE 取决于固件 | `board_vm.cpp:21-31`、`wifi_link.cpp:168-178` |
| 11 | `select` 把 escalationLevel≥2 的 notified 改写成 `state="escalated"` 下发，线上状态与真实状态机不一致 | `board_reminder.h:20-21` |
| 12 | 构建：`tst_wifi` 找不到 HttpServer 时 QUIET 静默跳过。`feat/ag1-phase2` 的 `desktop-tests.yml` 合入后 CI 会 11/11 全绿而不跑 wifi 测试，届时 workflow 要加 `qthttpserver`、`qtwebsockets`。`YIBAN_WIFI_BOARD=ON` 缺文件时只打 STATUS 就回退。Wi-Fi 版 App 没有任何自动构建覆盖（靠同名方法鸭子类型替换 BleLink），建议 CI 加一个放 dummy `wifi_pair.h` 的只编译变体 | `tests/CMakeLists.txt:182-191`、`CMakeLists.txt:287-296` |
| 13 | README：硬件仓库名写成 `yiban-stage2-hardware`，全仓其他地方是 `caremate_hardware`；`pair_wifi.py`、`emulator_bridge.py` 和 5 个固件名都查不到出处；"蓝牙备用版"三行缩进 2 格，渲染时被并进 ctest 那一项 | `README.md:285-292` |
| 14 | 端上接口规范 §4.8 没有登记新属性 `wifiMode`/`panelReady`/`emulatorBuild`/`demoEnabled`/`setDemo` | `board_vm.h:35-38` |
| 15 | 路由和 topic 写死字面量，没复用 `BoardLinkProtocol` 常量 | `wifi_link.cpp:64、101、124、159` |
| 16 | 两个提交都没有正文；`5fc37be` 把 BLE 共用逻辑变更和 Wi-Fi 功能混在一起；新代码注释是英文，与仓库中文注释惯例不一致 | — |

---

## 5. 做得好的地方

- revision 防重复：ack 成功后先换 revision 再进 AppCore，网络重传和连按都回 409；板子下一次轮询拿到新 revision（实跑）。
- `send()` 状态不变时保留原 revision，不会让板子手里合法的回执失效；终态 `occurrence_id=0`、3 秒后复位。
- 正式提醒到来时先退出演示并通知 UI，演示回执的旧 revision 随后回 409（实跑）。
- `forget()` 后已建立的 keep-alive 连接被 403 拦下；固定 8080 上反复 forget/resume 4 轮都正常（实跑）。
- 非法 `occurrence_id`（字符串）、C3 发 ack 都被正确拒绝；提醒标题不经 HTTP 下发。
- 缺 `wifi_pair.h` 时干净回退 BLE；测试用 `YIBAN_WIFI_TEST` 走回环随机端口，不需要真实密钥。

---

## 6. 合并条件

1. 按[方案文档](方案_PR19_统一当前提醒来源.md)修 §2 三条，手机端和灯板在同一个 PR 里改，并补方案 §6 的测试。
2. §3.B 加请求体上限和限速（两行配置）。
3. §3.A、§3.C 两条都要有交代：要么补上（前台服务 / `/home/alarm`），要么在 README、PR 描述和 `agent/待办_1124_总清单.md` 明确登记为 Wi-Fi 演示版的已知限制。
4. PR 描述补一句：BoardVM 的单条推送和 ack 过滤同样改变了 BLE 路径的行为。

其余条目可以合并后再跟进。
