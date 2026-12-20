#pragma once

#include <QString>
#include <QStringList>
#include <QVariantList>

#include <functional>

// 平台层（B2）：全仓库唯一允许碰 Android 系统服务的地方。
//
// 约定：
//   * 桌面构建下所有函数都是安全空实现（返回 false / 空列表），
//     所以 QML、单元测试、离屏截图脚本在 PC 上照常跑，不需要 #ifdef；
//   * 这里只做"开权限、发通知、定闹钟、打电话、锁任务"这类系统动作，
//     不判业务状态、不写业务表——那是 AppCore / VM 的事；
//   * 所有 JNI 调用都包在 Q_OS_ANDROID 里，Java 侧实现见
//     android/src/com/yiban/elder/。
namespace Platform {

enum class Permission {
    Notifications,  // POST_NOTIFICATIONS（Android 13+ 才需要，13 以下安装即授权）
    ExactAlarm,     // SCHEDULE_EXACT_ALARM（Android 12+ 需要用户/系统给）
    FullScreenIntent, // USE_FULL_SCREEN_INTENT（Android 14+ 需要用户在"全屏通知"里放行）
    Phone,          // CALL_PHONE
    Sms,            // SEND_SMS
    Microphone,     // RECORD_AUDIO（语音记一笔，P1，先留口）
};

bool isAndroid();

bool hasPermission(Permission p);
// 发起授权：通知/电话/短信/麦克风走系统弹窗；精确闹钟跳系统设置页
// （Android 12+ 没有可编程弹窗，只能让用户在设置里打开）。
void requestPermission(Permission p);

// 当前已授权项的中文标签，给 DeviceVM.permissions 用。
// 桌面构建返回全部三项（demo 里没有权限概念，全给）。
QStringList grantedLabels();

// I3：逐项诊断结果，给 F1 权限页每项画 ✅/❌ 和"去设置"。
// 每项形状：{key, label, granted, canOpenSettings}；桌面构建全 granted、不可跳转。
QVariantList permissionDiagnostics();
// 按 key 跳到对应系统设置页（通知/精确闹钟/全屏提醒/电池白名单/应用详情）。
// 返回 false 表示 key 不认识或桌面构建没有系统设置可跳。
bool openSystemSettings(const QString &key);

bool canScheduleExactAlarms();
void openExactAlarmSettings();
// 查询本应用是否已在电池优化白名单里（诊断项用）。
bool isIgnoringBatteryOptimizations();
// 引导用户把本应用加入电池优化白名单，否则部分机型会杀后台导致闹钟不响。
void requestIgnoreBatteryOptimizations();

void notify(int id, const QString &title, const QString &text, bool fullScreen = false);
void cancelNotification(int id);

// 锁屏全屏提醒（Android 14 起不再自动授予）。
// 返回 false 时界面应引导用户去"全屏通知"里放行，否则锁屏只会响不会亮。
bool canUseFullScreenIntent();
void openFullScreenIntentSettings();

// 语音播报。Android 走系统 TTS（闹钟响铃时 Qt 进程可能已经不在，
// 且 qtts 在多数国产 ROM 上找不到引擎），桌面是静默空实现。
void speak(const QString &text);
void stopSpeaking();
bool canSpeak();
// 最近 withinMs 毫秒内是否刚播报过：闹钟服务念过之后界面不再重复念同一句。
bool wasSpokenRecently(int withinMs);
// 播报语速（B2-7）：Android 立即更新已初始化的 TextToSpeech；桌面更新 QTextToSpeech。
void setSpeechRate(double rate);
// 播报音调（B2-7）：默认 1.0。
void setSpeechPitch(double pitch);
// 已安装的离线中文发音人名字（可能为空：系统只有英文引擎）。
QStringList chineseVoices();
// setLanguage(Locale.CHINA) 失败过：没有中文离线引擎，界面应提示。
bool chineseVoiceMissing();

// B2-9：语音确认（ASR）。平台层只负责"能不能听 + 开始/停止听 + 结果回传"，
// 意图判定在 VoiceIntent（纯逻辑），业务动作在 DeviceVM。这样 Java→C++ 的
// 回调只传原始识别文本，平台层不碰业务状态。
// 结果由 setVoiceResultListener 注册的回调送回，回调已经在主线程执行。
using VoiceResultListener = std::function<void(const QString &text)>;
void setVoiceResultListener(VoiceResultListener listener);
// 麦克风权限 + 系统有可用的中文识别服务。
bool canListen();
// 启动/停止一次"按住说话"识别。3 秒无结果会由 Java 侧回调空串（降级为按钮）。
void startVoiceListening();
void stopVoiceListening();

// AG2：唤醒后"听一句"用。走同一条系统识别，但结果回调到独立的 assistant 监听器，
// 不覆盖 B2-9 提醒确认的那个（接口冻结清单 §4.5）。timeoutMs 缺省 8000。
void setAssistantVoiceResultListener(VoiceResultListener listener);
// 系统识别起不来时回调原因（只给"听一句"；提醒确认仍收到空串，按"没听清"降级为按钮）。
void setAssistantVoiceUnavailableListener(VoiceResultListener listener);
void startVoiceListeningForAssistant(int timeoutMs = 8000);

// AG2：通知栏「关闭」按钮（ListenService）→ VoiceVM 关掉「叫一声就应」开关（审计第二轮 P2-8）。
void setListenStopListener(std::function<void()> listener);

// AG2 · S4：唤醒词采集开关（AudioRecord，16 kHz 单声道 PCM 交给 KwsEngine）。
// 返回是否真的开起来了：没有麦克风权限、麦克风被占用、设备不支持都是 false。
// 桌面恒返回 false。
bool startAudioCapture();
void stopAudioCapture();

// AG2：唤醒词监听的 microphone 前台服务（灭屏/后台继续听，通知栏有「正在听」）。
// 只能在 App 前台时启动（Android 12+ 后台启动 microphone 类型会抛异常）。
void startListenService();
void stopListenService();

// B2-2：连着灯板时起前台服务保活（connectedDevice 类型，常驻通知），断开时停掉。
void startConnectionService();
void stopConnectionService();
// B2-4：是不是 device owner（不是时 startLockTask 会弹"屏幕固定"确认）。
bool isDeviceOwner();

// 一行诊断串（通知/精确闹钟/全屏提醒/电池白名单/通道状态/已登记闹钟数）。
// 启动时打一条日志，真机排查"闹钟不响"直接看这一行。
QString diagnostics();

// 精确闹钟：到点由 AlarmReceiver 拉起 AlarmService（锁屏也能响、能亮）。
// 闹钟信息同时写进 SharedPreferences，开机由 BootReceiver 重建。
// silent=true 对应夜间安静时段（只亮屏不响铃），speak=false 表示关掉语音播报。
// audioPath 是离线 TTS 预渲染的播报 WAV（AlarmTtsRenderer 产出）；空串表示
// 没有离线音频，到点由 AlarmService 退回系统 TTS 念文案。
bool scheduleAlarm(qint64 occurrenceId, qint64 triggerAtMs,
                   const QString &title, const QString &text,
                   bool silent = false, bool speak = true,
                   const QString &audioPath = QString());
void cancelAlarm(qint64 occurrenceId);
// 清空全部闹钟（含 SharedPreferences 里的记录）。重新排程前先清一次，保证幂等。
void cancelAllAlarms();

// ACTION_CALL 直接拨号；没拿到 CALL_PHONE 时返回 false，调用方降级短信。
bool call(const QString &number);
bool sendSms(const QString &number, const QString &text);

// 老人机模式：startLockTask（无设备管理员时会弹系统"屏幕固定"确认）。
bool enterKiosk();
void exitKiosk();

} // namespace Platform
