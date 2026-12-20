pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts

// 紧急呼救确认页：5 秒倒计时，期间可取消；倒计时结束显示平台受理结果。
// 没有紧急联系人时走 startEmergency()：倒计时结束打开系统拨号界面并填好 120，
// 最后一下由老人自己按。App 不直接拨 120——两次没人答也会走到这里，可能是误报。
Item {
    id: screen

    property Theme theme
    property bool active: false
    property int secondsLeft: 5
    property bool sent: false // 倒计时已结束
    property bool requestStarted: false
    property string resultText: ""
    property bool emergency: false   // true = 打 120，false = 通知家人
    property bool dialerOpened: false

    anchors.fill: parent
    visible: active
    z: 60

    signal closed()

    function start() {
        begin(false, "正在通知家人")
    }

    function startEmergency() {
        begin(true, "正在准备拨打 120")
    }

    function begin(isEmergency, spoken) {
        emergency = isEmergency
        dialerOpened = false
        secondsLeft = 5
        sent = false
        requestStarted = false
        resultText = ""
        active = true
        countdown.restart()
        DeviceVM.speak(spoken, "sos")
    }

    function openEmergencyDialer() {
        dialerOpened = Qt.openUrlExternally("tel:120")
        LogVM.note("呼救", dialerOpened ? "已打开 120 拨号界面" : "没能打开拨号界面，已提示手动拨打 120")
        DeviceVM.speak(dialerOpened ? "请按一下拨号键，拨打 120" : "没能打开拨号，请手动拨打 120", "sos")
    }

    function cancel() {
        if (!active)
            return
        countdown.stop()
        active = false
        LogVM.note("呼救", "取消了紧急呼救")
        Notify.info("已取消呼救")
        closed()
    }

    function finish() {
        countdown.stop()
        active = false
        closed()
    }

    Connections {
        target: DeviceVM
        enabled: screen.active && !screen.emergency
        function onSosAttemptResult(started, message) {
            screen.requestStarted = started
            screen.resultText = message
            if (!started)
                DeviceVM.speak(message, "sos")
        }
    }

    property Timer countdown: Timer {
        interval: 1000
        repeat: true
        onTriggered: {
            screen.secondsLeft -= 1
            if (screen.secondsLeft <= 0) {
                screen.secondsLeft = 0
                screen.sent = true
                screen.countdown.stop()
                if (screen.emergency) {
                    screen.openEmergencyDialer()
                    return
                }
                DeviceVM.sos(1)
            }
        }
    }

    MouseArea { anchors.fill: parent }

    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#4A0B09" }
            GradientStop { position: 1.0; color: "#210403" }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: screen.theme.pageMargin
        spacing: screen.theme.gap

        AppText {
            Layout.fillWidth: true
            theme: screen.theme
            role: "heading"
            color: screen.theme.reminderAccent
            text: "紧急呼救"
            horizontalAlignment: Text.AlignHCenter
        }

        Item { Layout.fillHeight: true }

        AppText {
            Layout.fillWidth: true
            theme: screen.theme
            role: "hero"
            color: "#FFFFFF"
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: screen.emergency
                ? (screen.sent ? "请拨打 120" : "准备拨打 120")
                : (!screen.sent ? "正在通知家人" : screen.requestStarted ? "已发起求助" : "呼救未发出")
        }

        AppText {
            Layout.fillWidth: true
            theme: screen.theme
            role: "display"
            color: screen.theme.reminderAccent
            horizontalAlignment: Text.AlignHCenter
            visible: !screen.sent
            text: "" + screen.secondsLeft
        }

        AppText {
            Layout.fillWidth: true
            theme: screen.theme
            role: "heading"
            color: "#FFFFFF"
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: screen.emergency
                ? (!screen.sent ? screen.secondsLeft + " 秒后打开拨号"
                    : screen.dialerOpened ? "在拨号界面按一下拨号键" : "没能打开拨号，请手动拨打")
                : (screen.sent ? screen.resultText
                    : screen.secondsLeft + " 秒后通知家人")
        }

        AppText {
            Layout.fillWidth: true
            theme: screen.theme
            role: "body"
            color: "#FFE3C4"
            horizontalAlignment: Text.AlignHCenter
            text: screen.sent && screen.emergency
                ? "还没有设置紧急联系人，之后请到设置里填写"
                : screen.sent && screen.requestStarted
                ? (ProfileVM.caregiverPhone.length > 0
                    ? "电话 " + ProfileVM.caregiverPhone + "，请保持手机畅通"
                    : "还没有设置紧急联系人，请先到设置里填写")
                : ""
            wrapMode: Text.WordWrap
        }

        Item { Layout.fillHeight: true }

        AppButton {
            objectName: "redialEmergency"
            Layout.fillWidth: true
            Layout.preferredHeight: screen.theme.reminderConfirm
            visible: screen.emergency && screen.sent
            theme: screen.theme
            text: "再次打开 120 拨号"
            kind: "light"
            onClicked: screen.openEmergencyDialer()
        }

        AppButton {
            Layout.fillWidth: true
            Layout.preferredHeight: screen.theme.reminderConfirm
            theme: screen.theme
            text: screen.sent ? "我知道了" : "取消呼救"
            kind: "light"
            onClicked: screen.sent ? screen.finish() : screen.cancel()
        }
    }
}
