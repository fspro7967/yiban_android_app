pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// 颐伴 · 老人提醒端（Qt 6 / QML）
// 结构：安全区 → StackView 页面栈 → 全屏提醒/呼救覆盖层 → 撤销条/Toast。
ApplicationWindow {
    id: window

    width: 412
    height: 915
    visible: true
    title: "颐伴 · 提醒"
    color: window.theme.bg

    Theme { id: appTheme }

    // 管理后台专用：普通字号，不随老人在设置里选的字号档变大。
    Theme {
        id: adminTheme
        compact: true
    }

    readonly property Theme theme: appTheme

    readonly property int safeTop: SafeArea.margins.top
    readonly property int safeBottom: SafeArea.margins.bottom

    property real lastNavigate: 0

    function navigate(pageName) {
        var t = Date.now()
        if (Fmt.tooSoon(window.lastNavigate, t, 400))
            return
        window.lastNavigate = t

        var target = null
        if (pageName === "reminders")
            target = remindersComponent
        else if (pageName === "add")
            target = addComponent
        else if (pageName === "record")
            target = recordComponent
        else if (pageName === "stats")
            target = statsComponent
        else if (pageName === "settings")
            target = settingsComponent
        else if (pageName === "caregiverGate")
            target = caregiverGateComponent
        else if (pageName === "admin")
            target = adminComponent
        else if (pageName === "permissions")
            target = permissionsComponent
        if (!target)
            return
        stack.push(target)
    }

    function goBack() {
        if (stack.depth > 1)
            stack.pop()
    }

    function goHome() {
        if (stack.depth > 1)
            stack.pop(null)
    }

    function showAdmin() {
        if (stack.depth > 1)
            stack.replace(adminComponent)
    }

    function startSos() {
        if (callScreen.active)
            return
        if (ProfileVM.caregiverPhone.length === 0) {
            Notify.info("还没有紧急联系人，请先到设置里填写")
            return
        }
        callScreen.start()
    }

    // 危机问答确认后的呼救：有联系人通知家人；没有时问的就是"要不要打 120"，必须接上（R-4）。
    function startCrisisSos() {
        if (ProfileVM.caregiverPhone.length > 0)
            startSos()
        else if (!callScreen.active)
            callScreen.startEmergency()
    }

    function stopSos() {
        if (callScreen.active)
            callScreen.cancel()
    }

    Item {
        id: root
        anchors.fill: parent
        focus: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: window.safeTop
            }

            StackView {
                id: stack
                Layout.fillWidth: true
                Layout.fillHeight: true
                initialItem: homeComponent

                background: Rectangle {
                    color: window.theme.bg
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: window.safeBottom
            }
        }

        Keys.onBackPressed: function (event) {
            if (callScreen.active) {
                window.stopSos()
                event.accepted = true
                return
            }
            if (reminderScreen.active) {
                // 提醒页强制二选一，避免误按返回键把提醒藏起来
                event.accepted = true
                return
            }
            if (stack.currentItem && stack.currentItem.objectName === "caregiverGate") {
                // 缓冲页按返回键等同退出，直接回主界面
                window.goHome()
                event.accepted = true
                return
            }
            if (stack.depth > 1) {
                window.goBack()
                event.accepted = true
                return
            }
            event.accepted = false
        }
    }

    Component {
        id: homeComponent
        HomePage {
            theme: window.theme
            onOpenPage: function (pageName) {
                window.navigate(pageName)
            }
            onSosActivated: window.startSos()
        }
    }

    Component {
        id: remindersComponent
        RemindersPage {
            theme: window.theme
            onBack: window.goBack()
            onAddRequested: window.navigate("add")
        }
    }

    Component {
        id: addComponent
        AddReminderPage {
            theme: window.theme
            onBack: window.goBack()
            onSaved: window.goBack()
        }
    }

    Component {
        id: recordComponent
        RecordPage {
            theme: window.theme
            onBack: window.goBack()
        }
    }

    Component {
        id: statsComponent
        StatsPage {
            theme: window.theme
            onBack: window.goBack()
        }
    }

    Component {
        id: settingsComponent
        SettingsPage {
            theme: window.theme
            onBack: window.goBack()
            onSosRequested: window.startSos()
            onAdminRequested: window.navigate("caregiverGate")
            onPermissionsRequested: window.navigate("permissions")
        }
    }

    Component {
        id: permissionsComponent
        PermissionsPage {
            theme: window.theme
            onBack: window.goBack()
        }
    }

    Component {
        id: caregiverGateComponent
        CaregiverGatePage {
            objectName: "caregiverGate"
            theme: window.theme
            onUnlocked: window.showAdmin()
            onCancelled: window.goHome()
        }
    }

    Component {
        id: adminComponent
        AdminPage {
            theme: adminTheme
            onBack: window.goBack()
        }
    }

    // 全屏到点提醒（必须做出选择，返回键不关闭）
    ReminderScreen {
        id: reminderScreen
        objectName: "reminderScreen"
        anchors.fill: parent
        theme: window.theme
    }

    // 紧急呼救 5 秒确认
    Connections {
        target: callScreen
        function onActiveChanged() {
            if (!callScreen.active)
                ReminderVM.guardReminderActions()
            window.syncReminder()
        }
    }
    CallScreen {
        id: callScreen
        objectName: "callScreen"
        anchors.fill: parent
        theme: window.theme
        // 呼救页打开期间让出麦克风，不让唤醒词采集和倒计时/拨号抢（审计 PR #18 A-1）
        onActiveChanged: {
            if (active) {
                // 按钮、呼救词和危机问答共用入口。没有实际打开倒计时就不清理对话。
                AssistantVM.endCrisisForSos()
                crisisConfirm.hide()
                VoiceVM.pauseListening()
            } else {
                // 倒计时结束或取消：清掉"本次呼救来自语音"的标记，别串到下一次按钮呼救（审计第二轮 P1-4）
                DeviceVM.clearPendingVoiceSos()
                VoiceVM.resumeListening()
            }
        }
    }

    // R-4：危机话命中后的全局大字确认层（"叫家人/打120" vs "不用"）。
    // 按钮直接调 AssistantVM.confirmCrisis()/cancelCrisis()，不经过文字判断。
    Connections {
        target: crisisConfirm
        // 和呼救页一样：关闭后露出提醒页时锁 2 秒，避免连点"不用"把提醒推迟。
        function onActiveChanged() {
            if (!crisisConfirm.active)
                ReminderVM.guardReminderActions()
        }
    }
    CrisisConfirm {
        id: crisisConfirm
        objectName: "crisisConfirm"
        anchors.fill: parent
        theme: window.theme
    }

    // 底部撤销条：5 秒内可撤销确认/记录/删除；连续操作时由下往上叠放，每条各自可撤销。
    Column {
        id: undoStack
        objectName: "undoStack"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: window.theme.pageMargin
        anchors.rightMargin: window.theme.pageMargin
        anchors.bottomMargin: window.safeBottom + window.theme.gap
        spacing: window.theme.gapSmall
        z: 200

        Repeater {
            model: Undo.entries

            delegate: UndoBar {
                required property int uid
                required property string text
                required secondsLeft
                required totalSeconds

                width: undoStack.width
                height: implicitHeight
                theme: window.theme
                active: true
                message: text
                onUndo: Undo.undo(uid)
            }
        }
    }

    Toast {
        id: toast
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: undoStack.top
        anchors.bottomMargin: Undo.count > 0 ? window.theme.gapSmall : window.theme.px(108) - window.theme.gap
        theme: window.theme
    }

    // VM 只发结构化结果：toast 是给用户看的一句话，commandRejected 带稳定错误码。
    Connections {
        target: ReminderVM

        function onToast(text) { toast.show(text) }
        function onCommandRejected(code, message) { toast.show(message) }

        function onActiveOccurrenceChanged(id) { window.syncReminder() }
    }

    function syncReminder() {
        var id = ReminderVM.activeOccurrenceId
        if (reminderScreen.active && (callScreen.active || !id || reminderScreen.occ.occurrenceId !== id)) {
            DeviceVM.stopSpeaking()
            reminderScreen.close()
        }
        if (!callScreen.active && id && !reminderScreen.active)
            reminderScreen.open(ReminderVM.current)
    }

    Timer {
        interval: 800
        running: true
        onTriggered: window.syncReminder()
    }

    Connections {
        target: PlanVM

        function onToast(text) { toast.show(text) }
        function onCommandRejected(code, message) { toast.show(message) }
    }

    Connections {
        target: RecordVM

        function onToast(text) { toast.show(text) }
        function onCommandRejected(code, message) { toast.show(message) }
    }

    Connections {
        target: DeviceVM

        // 换数据域后，旧域的撤销动作已经没有意义，直接清掉。
        function onDemoModeChanged() { Undo.clear() }
        function onToast(text) { toast.show(text) }
        function onCommandRejected(code, message) { toast.show(message) }
        // 语音命中呼救词：5 秒可取消倒计时，有联系人通知家人，没有就打开 120 拨号
        function onVoiceSosRequested(word) { window.startCrisisSos() }
    }

    Connections {
        target: SyncVM

        function onToast(text) { toast.show(text) }
        function onCommandRejected(code, message) { toast.show(message) }
    }

    Connections {
        target: BoardVM

        function onToast(text) { toast.show(text) }
        function onCommandRejected(code, message) { toast.show(message) }
    }

    Connections {
        target: AssistantVM

        function onToast(text) { toast.show(text) }
        function onCommandRejected(code, message) { toast.show(message) }

        // 确认流程的播报放在这里，不放在后台的对话卡片里：语音说的话不一定开着那一页。
        // tag 用 manual，夜间安静也放行，老人能听见确认问题；-ask 表示念完直接听回答，
        // -chat 表示喊醒后还在聊就接着听下一句。
        function onPlanClarify(question) { DeviceVM.speak(question, "manual-ask") }
        function onPlanProposed(reply) { DeviceVM.speak(reply, "manual-ask") }
        function onPlanConfirmed(message) {
            DeviceVM.speak(message, "manual-chat")
            toast.show(message)
        }
        function onPlanCancelled(message) {
            DeviceVM.speak(message, "manual-chat")
            toast.show(message)
        }

        // W2-1/R-4：危机话在 AssistantVM 里本地拦下，不发大模型。
        // 命中后大字显示问句（全局确认层）+ 播报，不自动拨号——
        // 误报最多多问一句，不会误拨。老人点"叫家人/打120"或回答"要"→
        // crisisConfirmed 才进 startCrisisSos；点"不用"或回答"不用"→ crisisCancelled。
        function onCrisisDetected(text, reply) {
            crisisConfirm.show(reply)
            DeviceVM.speak(reply, "sos-ask")
        }
        function onCrisisConfirmed() {
            crisisConfirm.hide()
            window.startCrisisSos()
        }
        function onCrisisCancelled() {
            crisisConfirm.hide()
            DeviceVM.speak("好的，那我先不叫了，有需要随时喊我。", "sos")
        }
    }

    Connections {
        target: Notify

        function onInfo(text) { toast.show(text) }
    }

    Component.onCompleted: root.forceActiveFocus()
}
