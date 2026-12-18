pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts

// 设置：三档字号、语音、夜间安静、家人电话、配对状态、演示工具。
Item {
    id: page

    property Theme theme

    signal back()
    signal sosRequested()
    signal adminRequested()
    signal permissionsRequested()

    property bool pairCodeError: false

    // 先在界面上挡住格式不对的码：已配对时"重新配对"要先解除旧配对，
    // 码不对就不能动旧配对，否则一按就把好好的配对弄丢了。
    function requestPair() {
        var code = pairCodeField.text.trim()
        if (!/^\d{6}$/.test(code)) {
            page.pairCodeError = true
            pairCodeField.forceFocus()
            return
        }
        Qt.inputMethod.hide()
        if (DeviceVM.paired)
            repairDialog.open()
        else
            DeviceVM.pair(code, "elder")
    }

    function doRepair() {
        DeviceVM.unpair()
        DeviceVM.pair(pairCodeField.text.trim(), "elder")
    }

    function callCaregiver() {
        if (ProfileVM.caregiverPhone.length === 0)
            return
        var number = ProfileVM.caregiverPhone.replace(/\s/g, "")
        LogVM.note("呼救", "拨打紧急联系人电话：" + ProfileVM.caregiverPhone)
        if (!Qt.openUrlExternally("tel:" + number))
            Notify.info("没能打开拨号，请手动拨打：" + ProfileVM.caregiverPhone)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        HeaderBar {
            Layout.fillWidth: true
            Layout.leftMargin: page.theme.pageMargin
            Layout.rightMargin: page.theme.pageMargin
            Layout.topMargin: page.theme.gapSmall
            theme: page.theme
            title: "设置"
            subtitle: "字大、声大"
            showBack: true
            onBack: page.back()
        }

        Flickable {
            id: scroll
            objectName: "settingsScroll"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: page.theme.pageMargin
            Layout.rightMargin: page.theme.pageMargin
            contentWidth: width
            contentHeight: list.height
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            Column {
                id: list
                width: scroll.width
                spacing: page.theme.gap
                topPadding: page.theme.gapSmall
                bottomPadding: page.theme.gap * 2

                AppText {
                    width: list.width
                    theme: page.theme
                    role: "label"
                    color: page.theme.inkSoft
                    text: "显示"
                }

                Rectangle {
                    width: list.width
                    height: fontColumn.implicitHeight + page.theme.gap * 1.5
                    radius: page.theme.radius
                    color: page.theme.surface
                    border.width: 1
                    border.color: page.theme.cardLine

                    Column {
                        id: fontColumn
                        width: parent.width - page.theme.gap * 2
                        x: page.theme.gap
                        y: page.theme.px(12)
                        spacing: page.theme.gapSmall

                        AppText {
                            width: parent.width
                            theme: page.theme
                            role: "body"
                            text: "字号大小"
                        }

                        ColumnLayout {
                            width: parent.width
                            spacing: page.theme.gapSmall

                            Repeater {
                                model: [
                                    { "label": "标准字号", "level": 0 },
                                    { "label": "大字号（推荐）", "level": 1 },
                                    { "label": "特大字号", "level": 2 }
                                ]

                                delegate: AppButton {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: page.theme.touch
                                    theme: page.theme
                                    text: modelData.label
                                    kind: "secondary"
                                    selected: page.theme.scaleLevel === modelData.level
                                    onClicked: page.theme.scaleLevel = modelData.level
                                }
                            }
                        }

                        Rectangle {
                            width: parent.width
                            height: sampleText.implicitHeight + page.theme.gap
                            radius: page.theme.radiusSmall
                            color: page.theme.surfaceAlt

                            AppText {
                                id: sampleText
                                width: parent.width - page.theme.gap
                                anchors.centerIn: parent
                                theme: page.theme
                                role: "body"
                                color: page.theme.ink
                                text: "示例：今天 12:00 吃降糖药"
                                wrapMode: Text.WordWrap
                            }
                        }

                        AppText {
                            width: parent.width
                            theme: page.theme
                            role: "label"
                            color: page.theme.inkSoft
                            text: "选择后，所有页面的文字和按钮会一起变大。"
                            wrapMode: Text.WordWrap
                        }
                    }
                }

                AppText {
                    width: list.width
                    theme: page.theme
                    role: "label"
                    color: page.theme.inkSoft
                    text: "提醒与声音"
                }

                Rectangle {
                    width: list.width
                    height: voiceColumn.implicitHeight + page.theme.gap
                    radius: page.theme.radius
                    color: page.theme.surface
                    border.width: 1
                    border.color: page.theme.cardLine

                    Column {
                        id: voiceColumn
                        width: parent.width - page.theme.gap * 2
                        x: page.theme.gap
                        y: page.theme.px(6)

                        ToggleRow {
                            width: parent.width
                            theme: page.theme
                            title: "语音播报"
                            subtitle: "到点会读"
                            checked: DeviceVM.voiceEnabled
                            onToggled: function (value) {
                                DeviceVM.voiceEnabled = value
                            }
                        }

                        Rectangle {
                            width: parent.width
                            height: 1
                            color: page.theme.line
                        }

                        // AG2 · S4：常开麦克风的唤醒词监听。默认关闭，打开要明确同意；
                        // 打开后会一直在本机听「小伴小伴」；唤醒后说的话交给系统语音识别，
                        // 对话会上传家庭云端（见下面弹窗的告知，审计 PR #18 第二轮 P0-1）。
                        ToggleRow {
                            width: parent.width
                            theme: page.theme
                            title: "叫一声就应"
                            subtitle: {
                                if (!VoiceVM.enabled)
                                    return "打开后说「小伴小伴」就能叫醒它（唤醒词只在本机识别）"
                                if (VoiceVM.state === "preparing")
                                    return "正在准备唤醒词，稍等一下…"
                                if (VoiceVM.state === "no_mic")
                                    return "还没允许使用麦克风，需要先授权才能听"
                                if (!VoiceVM.available)
                                    return "唤醒词暂时不可用，可以关掉再打开重试"
                                return "正在本机听「小伴小伴」（唤醒词只在本机识别）"
                            }
                            checked: VoiceVM.enabled
                            onToggled: function (value) {
                                if (value)
                                    listenDialog.open()
                                else
                                    VoiceVM.enabled = false
                            }
                        }

                        Rectangle {
                            width: parent.width
                            height: 1
                            color: page.theme.line
                        }

                        ToggleRow {
                            width: parent.width
                            theme: page.theme
                            title: "夜间安静"
                            subtitle: !DeviceVM.nightQuiet ? "已关闭，夜里也会读出声"
                                : DeviceVM.nightQuietActive ? "生效中：到点只亮屏不出声"
                                : "22:00–07:00 自动不出声"
                            checked: DeviceVM.nightQuiet
                            onToggled: function (value) {
                                DeviceVM.nightQuiet = value
                            }
                        }
                    }
                }

                AppText {
                    width: list.width
                    theme: page.theme
                    role: "label"
                    color: page.theme.inkSoft
                    text: "演示模式"
                }

                Rectangle {
                    objectName: "demoModeCard"
                    width: list.width
                    height: demoModeColumn.implicitHeight + page.theme.gap * 1.5
                    radius: page.theme.radius
                    color: page.theme.surface
                    border.width: 2
                    border.color: DeviceVM.demoMode ? page.theme.primary : page.theme.line

                    Column {
                        id: demoModeColumn
                        width: parent.width - page.theme.gap * 2
                        x: page.theme.gap
                        y: page.theme.px(6)
                        spacing: page.theme.gapSmall

                        ToggleRow {
                            width: parent.width
                            theme: page.theme
                            title: "使用演示数据"
                            subtitle: DeviceVM.demoMode ? "当前：演示数据" : "当前：真实数据"
                            checked: DeviceVM.demoMode
                            onToggled: function (value) {
                                DeviceVM.demoMode = value
                            }
                        }

                        AppText {
                            width: parent.width
                            theme: page.theme
                            role: "label"
                            color: page.theme.inkSoft
                            text: "打开后显示陈奶奶的演示提醒和记录；关闭后回到你自己的数据。两边分开保存，互不影响。"
                            wrapMode: Text.WordWrap
                        }
                    }
                }

                AppText {
                    width: list.width
                    theme: page.theme
                    role: "label"
                    color: page.theme.inkSoft
                    text: "家人"
                }

                Rectangle {
                    width: list.width
                    height: familyColumn.implicitHeight + page.theme.gap * 1.5
                    radius: page.theme.radius
                    color: page.theme.surface
                    border.width: 1
                    border.color: page.theme.cardLine

                    Column {
                        id: familyColumn
                        width: parent.width - page.theme.gap * 2
                        x: page.theme.gap
                        y: page.theme.px(12)
                        spacing: page.theme.gapSmall

                        AppText {
                            width: parent.width
                            theme: page.theme
                            role: "heading"
                            text: ProfileVM.caregiverName.length > 0
                                ? ProfileVM.caregiverName
                                : "还没有紧急联系人"
                        }

                        AppText {
                            width: parent.width
                            theme: page.theme
                            role: "body"
                            color: page.theme.inkSoft
                            text: ProfileVM.caregiverPhone.length > 0
                                ? ProfileVM.caregiverPhone
                                : "请到管理后台填写姓名和电话"
                        }

                        AppButton {
                            width: parent.width
                            height: page.theme.touch
                            theme: page.theme
                            text: "给家人打电话"
                            kind: "secondary"
                            enabled: ProfileVM.caregiverPhone.length > 0
                            onClicked: callDialog.open()
                        }
                    }
                }

                AppText {
                    width: list.width
                    theme: page.theme
                    role: "label"
                    color: page.theme.inkSoft
                    text: "设备"
                }

                Rectangle {
                    width: list.width
                    height: deviceColumn.implicitHeight + page.theme.gap * 1.5
                    radius: page.theme.radius
                    color: page.theme.surface
                    border.width: 1
                    border.color: page.theme.cardLine

                    Column {
                        id: deviceColumn
                        width: parent.width - page.theme.gap * 2
                        x: page.theme.gap
                        y: page.theme.px(12)
                        spacing: page.theme.gapSmall

                        RowLayout {
                            width: parent.width

                            AppText {
                                theme: page.theme
                                role: "body"
                                text: "配对状态"
                            }

                            Item { Layout.fillWidth: true }

                            AppText {
                                objectName: "pairStatus"
                                theme: page.theme
                                role: "label"
                                color: DeviceVM.paired ? page.theme.primary : page.theme.amberInk
                                font.weight: Font.DemiBold
                                text: DeviceVM.paired ? "已配对" : "未配对"
                            }
                        }

                        Field {
                            id: pairCodeField
                            objectName: "pairCodeField"
                            width: parent.width
                            theme: page.theme
                            label: "配对码（6 位数字）"
                            placeholder: "例如：123456"
                            maxLength: 6
                            inputMethodHints: Qt.ImhDigitsOnly
                            invalid: page.pairCodeError
                            errorText: "请输入 6 位数字配对码"
                            onTextChanged: page.pairCodeError = false
                        }

                        AppButton {
                            objectName: "pairButton"
                            width: parent.width
                            height: page.theme.touch
                            theme: page.theme
                            text: DeviceVM.paired ? "重新配对" : "配对"
                            kind: "secondary"
                            onClicked: page.requestPair()
                        }

                        AppButton {
                            objectName: "permissionsButton"
                            width: parent.width
                            height: page.theme.touch
                            theme: page.theme
                            text: "检查权限"
                            kind: "secondary"
                            onClicked: page.permissionsRequested()
                        }
                    }
                }

                AppText {
                    width: list.width
                    theme: page.theme
                    role: "label"
                    color: page.theme.inkSoft
                    text: "看护人设置"
                }

                Rectangle {
                    width: list.width
                    height: adminColumn.implicitHeight + page.theme.gap * 1.5
                    radius: page.theme.radius
                    color: page.theme.surface
                    border.width: 1
                    border.color: page.theme.cardLine

                    Column {
                        id: adminColumn
                        width: parent.width - page.theme.gap * 2
                        x: page.theme.gap
                        y: page.theme.px(12)
                        spacing: page.theme.gapSmall

                        AppText {
                            width: parent.width
                            theme: page.theme
                            role: "heading"
                            text: "管理后台"
                        }

                        AppText {
                            width: parent.width
                            theme: page.theme
                            role: "body"
                            color: page.theme.inkSoft
                            text: "紧急联系人、网络地址和同步设置。"
                            wrapMode: Text.WordWrap
                        }

                        AppText {
                            width: parent.width
                            theme: page.theme
                            role: "label"
                            color: page.theme.amberInk
                            text: "需要输入验证语，仅看护人可进入。"
                            wrapMode: Text.WordWrap
                        }

                        AppButton {
                            width: parent.width
                            height: page.theme.touch
                            theme: page.theme
                            text: "进入管理后台"
                            kind: "secondary"
                            onClicked: page.adminRequested()
                        }
                    }
                }

                AppText {
                    width: list.width
                    theme: page.theme
                    role: "label"
                    color: page.theme.inkSoft
                    text: "演示工具（答辩时使用）"
                    visible: DeviceVM.demoMode
                }

                Rectangle {
                    width: list.width
                    height: demoColumn.implicitHeight + page.theme.gap * 1.5
                    visible: DeviceVM.demoMode
                    radius: page.theme.radius
                    color: page.theme.surfaceAlt
                    border.width: 1
                    border.color: page.theme.cardLine

                    Column {
                        id: demoColumn
                        width: parent.width - page.theme.gap * 2
                        x: page.theme.gap
                        y: page.theme.px(12)
                        spacing: page.theme.gapSmall

                        AppButton {
                            width: parent.width
                            height: page.theme.touch
                            theme: page.theme
                            text: "预览到点提醒"
                            kind: "secondary"
                            onClicked: ReminderVM.triggerDemoReminder()
                        }

                        AppButton {
                            width: parent.width
                            height: page.theme.touch
                            theme: page.theme
                            text: "预览紧急呼救"
                            kind: "secondary"
                            onClicked: page.sosRequested()
                        }

                        AppButton {
                            width: parent.width
                            height: page.theme.touch
                            theme: page.theme
                            text: "恢复演示数据"
                            kind: "secondary"
                            onClicked: resetDialog.open()
                        }
                    }
                }

                AppText {
                    width: list.width
                    theme: page.theme
                    role: "label"
                    color: page.theme.inkSoft
                    horizontalAlignment: Text.AlignHCenter
                    objectName: "versionText"
                    text: "颐伴 · 老人提醒  版本 " + Qt.application.version
                    wrapMode: Text.WordWrap
                }
            }
        }
    }

    ConfirmDialog {
        id: callDialog
        theme: page.theme
        title: "给家人打电话"
        message: "要拨打 " + ProfileVM.caregiverName + " 的电话吗？\n" + ProfileVM.caregiverPhone
        confirmText: "拨打"
        cancelText: "取消"
        onAccepted: page.callCaregiver()
    }

    // AG2 · S4：常开麦克风的第一次开启告知（审计 PR #18 A-6 / 第二轮 P0-1：
    // 文案要与实际行为一致——唤醒词本地识别，唤醒后的话交给系统语音识别、对话会上云）
    ConfirmDialog {
        id: listenDialog
        theme: page.theme
        title: "开启「叫一声就应」"
        message: "开启后会一直在本机用麦克风听「小伴小伴」，喊一声它会应「我在」，"
            + "接着说一句话它会回答。\n\n"
            + "唤醒词只在本机识别；唤醒后你说的话由手机自带的语音服务处理（可能联网），"
            + "这些对话会保存并上传到家庭云端。\n\n"
            + "连喊两声「救命救命」会进入 5 秒倒计时并弹出提醒，倒计时结束后给家人打电话、发短信；"
            + "灭屏时看不到倒计时也取消不了，紧急情况请直接按首页下方的呼救键。\n\n"
            + "会比以前多耗一些电，随时可以在这里关掉。"
        confirmText: "开启"
        cancelText: "先不开"
        onAccepted: VoiceVM.enabled = true
    }

    ConfirmDialog {
        id: repairDialog
        theme: page.theme
        title: "重新配对"
        message: "会先解除现在的配对，再用新的配对码配对。"
        confirmText: "重新配对"
        cancelText: "取消"
        onAccepted: page.doRepair()
    }

    ConfirmDialog {
        id: resetDialog
        theme: page.theme
        title: "恢复演示数据"
        message: "只把演示提醒和记录恢复到初始状态，不会影响真实数据。"
        confirmText: "恢复"
        cancelText: "取消"
        danger: true
        onAccepted: DeviceVM.resetDemo()
    }
}
