pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts

// 关键操作二次确认。默认焦点在“取消”上，避免顺手点错。
// 说明太长放不下时只滑动说明，标题和按钮一直看得见、点得到。
Item {
    id: dialog

    property Theme theme
    property string title: ""
    property string message: ""
    property string confirmText: "确认"
    property string cancelText: "取消"
    property bool danger: false

    signal accepted()
    signal cancelled()

    anchors.fill: parent
    visible: false
    z: 200

    function open() {
        messageArea.contentY = 0
        visible = true
    }

    function close() {
        visible = false
    }

    Rectangle {
        anchors.fill: parent
        color: "#99000000"
    }

    MouseArea {
        anchors.fill: parent
        // 吞掉遮罩上的点击，避免误触落到后面的页面
        onClicked: {}
    }

    Rectangle {
        id: card
        width: Math.min(parent.width - dialog.theme.px(40), dialog.theme.px(440))
        height: Math.min(content.implicitHeight + dialog.theme.px(48),
                         parent.height - dialog.theme.px(24))
        anchors.centerIn: parent
        radius: dialog.theme.radius
        color: dialog.theme.surface
        border.width: 2
        border.color: dialog.theme.line

        ColumnLayout {
            id: content
            width: card.width - dialog.theme.px(40)
            height: card.height - dialog.theme.px(48)
            anchors.centerIn: parent
            spacing: dialog.theme.gap

            AppText {
                Layout.fillWidth: true
                theme: dialog.theme
                role: "heading"
                text: dialog.title
            }

            Flickable {
                id: messageArea
                objectName: "messageArea"
                readonly property bool overflowing: contentHeight > height + 1
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredHeight: messageText.implicitHeight
                visible: dialog.message.length > 0
                contentWidth: width
                contentHeight: messageText.implicitHeight
                interactive: overflowing
                clip: true
                boundsBehavior: Flickable.StopAtBounds

                AppText {
                    id: messageText
                    // 右边一直给滑动条留位置：跟着有没有滑动条变宽窄会来回重排
                    width: messageArea.width - dialog.theme.px(12)
                    theme: dialog.theme
                    role: "body"
                    color: dialog.theme.inkSoft
                    text: dialog.message
                }
            }

            // 只有放不下时才出现；滑到底后留着空位，按钮不会跳
            AppText {
                Layout.fillWidth: true
                visible: messageArea.visible && messageArea.overflowing
                opacity: messageArea.atYEnd ? 0 : 1
                theme: dialog.theme
                role: "label"
                horizontalAlignment: Text.AlignHCenter
                text: "往上滑看更多"
            }

            AppButton {
                Layout.fillWidth: true
                Layout.preferredHeight: dialog.theme.button
                theme: dialog.theme
                text: dialog.confirmText
                kind: dialog.danger ? "danger" : "primary"
                onClicked: {
                    dialog.close()
                    dialog.accepted()
                }
            }

            AppButton {
                Layout.fillWidth: true
                Layout.preferredHeight: dialog.theme.button
                theme: dialog.theme
                text: dialog.cancelText
                kind: "secondary"
                onClicked: {
                    dialog.close()
                    dialog.cancelled()
                }
            }
        }

        // 滑动条：提示还有内容，不用来拖
        Rectangle {
            visible: messageArea.visible && messageArea.overflowing
            width: dialog.theme.px(4)
            radius: width / 2
            color: dialog.theme.inkSoft
            opacity: 0.5
            x: content.x + messageArea.x + messageArea.width - width
            height: Math.max(dialog.theme.px(24), messageArea.visibleArea.heightRatio * messageArea.height)
            y: content.y + messageArea.y + (messageArea.height - height)
               * messageArea.contentY / Math.max(1, messageArea.contentHeight - messageArea.height)
        }
    }
}
