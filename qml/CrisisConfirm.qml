pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// R-4：危机话命中后的全局大字确认层。
// 老人说"我摔倒了"后，App 要问一句"要不要叫家人"，并给出两个大按钮：
//   - "叫家人"（没联系人时是"打 120"）→ AssistantVM.confirmCrisis()
//   - "不用"                          → AssistantVM.cancelCrisis()
// 按钮不经过文字判断，老人不会说话也能点；同时 DeviceVM 也会把问句念出来。
// 覆盖全屏、z 高于普通页面，返回键不关闭（必须做出选择或等超时）。
Item {
    id: screen

    property Theme theme
    property bool active: false
    property string question: ""

    anchors.fill: parent
    visible: active
    z: 70 // 高于 CallScreen(60) 之下的确认层；呼救真正开始后由 CallScreen 盖住

    function show(text) {
        question = text
        active = true
    }

    function hide() {
        active = false
    }

    // 吃掉背景点击，否则会点到下层首页或提醒页的按钮。
    MouseArea { anchors.fill: parent }

    Rectangle {
        anchors.fill: parent
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#8C2218" }
            GradientStop { position: 1.0; color: "#4A0B09" }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: screen.theme.pageMargin
        anchors.topMargin: screen.theme.pageMargin + window.safeTop
        anchors.bottomMargin: screen.theme.pageMargin + window.safeBottom
        spacing: screen.theme.gap

        AppText {
            Layout.fillWidth: true
            theme: screen.theme
            role: "heading"
            color: screen.theme.reminderAccent
            text: "您还好吗？"
        }

        AppText {
            Layout.fillWidth: true
            Layout.fillHeight: true
            theme: screen.theme
            role: "heading"
            color: screen.theme.reminderInk
            wrapMode: Text.WordWrap
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            text: screen.question
        }

        AppText {
            Layout.fillWidth: true
            theme: screen.theme
            role: "label"
            color: screen.theme.reminderInk
            horizontalAlignment: Text.AlignHCenter
            text: "直接点下面的按钮，或者回答\"要\" / \"不用\""
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: screen.theme.gapSmall

            AppButton {
                Layout.fillWidth: true
                theme: screen.theme
                kind: "primary"
                text: ProfileVM.caregiverPhone.length > 0 ? "叫家人" : "打 120"
                onClicked: AssistantVM.confirmCrisis()
            }

            AppButton {
                Layout.fillWidth: true
                theme: screen.theme
                kind: "secondary"
                text: "不用，我没事"
                onClicked: AssistantVM.cancelCrisis()
            }
        }
    }
}
