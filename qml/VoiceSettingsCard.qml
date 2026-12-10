pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts

// AG2（第二阶段 S4/S5）：语音设置卡 —— 唤醒词 / 发音人 / 语速。
//
// 按 §3.2 的边界，这张卡由 AG2 写在独立文件里；AG1 只负责把它挂到
// 管理后台（在 SettingsPage.qml 里放一个 VoiceSettingsCard { theme: page.theme } 即可）。
// 卡片自己不碰业务状态，只读写 VoiceVM 的三个冻结属性。
Rectangle {
    id: card

    property Theme theme

    implicitHeight: column.implicitHeight + card.theme.gap
    radius: card.theme.radius
    color: card.theme.surface
    border.width: 1
    border.color: card.theme.cardLine

    Column {
        id: column
        width: parent.width - card.theme.gap * 2
        x: card.theme.gap
        y: card.theme.px(8)
        spacing: card.theme.gapSmall

        AppText {
            width: parent.width
            theme: card.theme
            role: "label"
            text: "说话与播报"
        }

        AppText {
            width: parent.width
            theme: card.theme
            role: "body"
            text: "唤醒词（说到它才会答应）"
        }

        Flow {
            width: parent.width
            spacing: card.theme.gapSmall

            Repeater {
                model: VoiceVM.wakeWordCandidates()
                delegate: AppButton {
                    required property string modelData
                    theme: card.theme
                    text: modelData
                    kind: "secondary"
                    selected: VoiceVM.wakeWord === modelData
                    onClicked: VoiceVM.wakeWord = modelData
                }
            }
        }

        AppText {
            width: parent.width
            theme: card.theme
            role: "body"
            text: "发音人（2 男 2 女）"
        }

        Flow {
            width: parent.width
            spacing: card.theme.gapSmall

            Repeater {
                model: VoiceVM.voiceCandidates()
                delegate: AppButton {
                    required property string modelData
                    theme: card.theme
                    text: modelData
                    kind: "secondary"
                    selected: VoiceVM.voiceId === modelData
                    onClicked: VoiceVM.voiceId = modelData
                }
            }
        }

        AppText {
            width: parent.width
            theme: card.theme
            role: "body"
            text: "说话快慢"
        }

        RowLayout {
            width: parent.width
            spacing: card.theme.gapSmall

            AppButton {
                Layout.fillWidth: true
                theme: card.theme
                text: "慢一点"
                kind: "secondary"
                selected: VoiceVM.speechRate < 0.8
                onClicked: VoiceVM.speechRate = 0.75
            }
            AppButton {
                Layout.fillWidth: true
                theme: card.theme
                text: "正常"
                kind: "secondary"
                selected: VoiceVM.speechRate >= 0.8 && VoiceVM.speechRate < 1.0
                onClicked: VoiceVM.speechRate = 0.9
            }
            AppButton {
                Layout.fillWidth: true
                theme: card.theme
                text: "快一点"
                kind: "secondary"
                selected: VoiceVM.speechRate >= 1.0
                onClicked: VoiceVM.speechRate = 1.1
            }
        }

        RowLayout {
            width: parent.width
            spacing: card.theme.gapSmall

            AppButton {
                Layout.fillWidth: true
                theme: card.theme
                // W1：持续监听入口——原来没有入口，唤醒词根本没人听。
                text: VoiceVM.listening ? "停止倾听" : "开始倾听"
                onClicked: VoiceVM.listening ? VoiceVM.stopListening() : VoiceVM.startListening()
            }

            AppButton {
                Layout.fillWidth: true
                theme: card.theme
                // W2：按住说话 → 朗读；真机连跑 3 次的入口。
                text: "按住说话"
                onPressed: VoiceVM.startConversation()
                onReleased: { /* 识别回调里自动结束这一轮，见 VoiceVM.onRecognized */ }
            }
        }

        RowLayout {
            width: parent.width
            spacing: card.theme.gapSmall

            AppButton {
                Layout.fillWidth: true
                theme: card.theme
                text: "试听一句"
                onClicked: VoiceVM.say("好的，我会按时提醒您。", "manual")
            }

            AppText {
                Layout.fillWidth: true
                theme: card.theme
                role: "label"
                color: card.theme.inkSoft
                // W1：识别文字上屏 + 状态。
                text: "状态：" + VoiceVM.state + (VoiceVM.lastRecognized
                      ? "\n听到：" + VoiceVM.lastRecognized : "")
                wrapMode: Text.WordWrap
            }
        }
    }
}
