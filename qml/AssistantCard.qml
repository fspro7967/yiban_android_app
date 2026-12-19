pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts

// 管理后台的"AI 助手"卡片：选接入方式、填地址和模型、发一句话试试。
// 配置由 AssistantVM 存到本机，重启后还在。
Rectangle {
    id: card
    objectName: "assistantCard"

    property Theme theme

    readonly property bool useOllama: AssistantVM.provider === 1
    // 试发的结果只属于当前这套配置：切接入方式或重新保存就清掉。
    property string testText: ""
    property bool testOk: false
    // W1：文字建计划的"提案"，点确认前绝不写库（R6-6 对话与执行分层）。
    property var pendingPlan: ({})
    property string pendingText: ""

    function sendText() {
        const typed = chatInput.text.trim()
        if (typed.length === 0)
            return
        chatInput.text = ""
        card.testText = ""
        // W2-1：危机话优先于建计划。"我摔倒了…叫我女儿八点过来"这类带时间的
        // 危机话如果先过建计划，会变成每天 8 点的提醒而不进呼救（评审 P0-7）。
        if (AssistantVM.isCrisisText(typed)) {
            AssistantVM.ask(typed)
            return
        }
        const proposal = AssistantVM.parsePlanIntent(typed)
        if (proposal.ok) {
            card.pendingPlan = proposal
            card.pendingText = typed
            return
        }
        AssistantVM.ask(typed)
    }

    function confirmCreate() {
        const p = card.pendingPlan
        if (!p.ok) {
            card.pendingPlan = ({})
            return
        }
        // "每周/每月"没说清哪天：反问，不拿今天顶替，也不写库。
        if (p.needsClarify === true) {
            Notify.info(p.clarifyText ? p.clarifyText : "请告诉我具体哪天")
            card.pendingPlan = ({})
            card.pendingText = ""
            return
        }
        const ok = PlanVM.createPlan({
            title: p.title,
            dose: p.dose,
            note: p.note,
            rule: p.rule,
            windowMin: 30,
            escalateAfterMin: 15,
            allowLate: true
        })
        if (ok)
            Notify.info("已创建：" + p.whenText + p.title)
        card.pendingPlan = ({})
        card.pendingText = ""
    }

    function save() {
        card.testText = ""
        const ok = card.useOllama
            ? AssistantVM.saveOllamaConfig(ollamaUrl.text, ollamaModel.text)
            : AssistantVM.saveApiConfig(apiBaseUrl.text, apiKey.text, apiModel.text)
        if (ok)
            Notify.info("AI 接入设置已保存")
    }

    height: column.implicitHeight + theme.gap * 1.5
    radius: theme.radius
    color: theme.surface
    border.width: 1
    border.color: theme.cardLine

    Connections {
        target: AssistantVM

        function onReplyReady(question, reply) {
            card.testOk = true
            card.testText = reply
        }

        function onFailed(message) {
            card.testOk = false
            card.testText = message
        }
    }

    Column {
        id: column
        width: parent.width - card.theme.gap * 2
        x: card.theme.gap
        y: card.theme.px(12)
        spacing: card.theme.gapSmall

        AppText {
            width: parent.width
            theme: card.theme
            role: "body"
            text: "陪聊用哪个大模型"
            wrapMode: Text.WordWrap
        }

        AppButton {
            width: parent.width
            height: card.theme.touch
            theme: card.theme
            text: "云端 API"
            kind: "secondary"
            selected: !card.useOllama
            onClicked: {
                card.testText = ""
                AssistantVM.provider = 0
            }
        }

        AppButton {
            width: parent.width
            height: card.theme.touch
            theme: card.theme
            text: "本地 Ollama"
            kind: "secondary"
            selected: card.useOllama
            onClicked: {
                card.testText = ""
                AssistantVM.provider = 1
            }
        }

        // ---- 云端：OpenAI 兼容接口 ----

        Field {
            id: apiBaseUrl
            objectName: "aiApiBaseUrl"
            width: parent.width
            visible: !card.useOllama
            theme: card.theme
            label: "接口地址"
            placeholder: "https://api.deepseek.com/v1"
            text: AssistantVM.apiBaseUrl
            fontSize: card.theme.px(20)
            maxLength: 200
            inputMethodHints: Qt.ImhUrlCharactersOnly
        }

        AppText {
            width: parent.width
            visible: !card.useOllama
            theme: card.theme
            role: "label"
            color: card.theme.inkSoft
            text: "填 OpenAI 兼容接口的地址，写到 /v1 为止，后面不要带 /chat/completions。"
            wrapMode: Text.Wrap
        }

        Field {
            id: apiKey
            width: parent.width
            visible: !card.useOllama
            theme: card.theme
            label: "密钥"
            placeholder: "sk-..."
            text: AssistantVM.apiKey
            fontSize: card.theme.px(20)
            maxLength: 200
            echoMode: TextInput.Password
            inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
        }

        Field {
            id: apiModel
            width: parent.width
            visible: !card.useOllama
            theme: card.theme
            label: "模型"
            placeholder: "deepseek-chat"
            text: AssistantVM.apiModel
            fontSize: card.theme.px(20)
            maxLength: 80
            inputMethodHints: Qt.ImhNoPredictiveText
        }

        // ---- 本地：局域网里的 Ollama ----

        Field {
            id: ollamaUrl
            width: parent.width
            visible: card.useOllama
            theme: card.theme
            label: "Ollama 地址"
            placeholder: "http://192.168.1.100:11434"
            text: AssistantVM.ollamaUrl
            fontSize: card.theme.px(20)
            maxLength: 200
            inputMethodHints: Qt.ImhUrlCharactersOnly
        }

        Field {
            id: ollamaModel
            width: parent.width
            visible: card.useOllama
            theme: card.theme
            label: "模型"
            placeholder: "qwen2.5:7b"
            text: AssistantVM.ollamaModel
            fontSize: card.theme.px(20)
            maxLength: 80
            inputMethodHints: Qt.ImhNoPredictiveText
        }

        AppText {
            objectName: "aiTestResult"
            width: parent.width
            visible: card.testText.length > 0 && !AssistantVM.busy
            theme: card.theme
            role: "label"
            color: card.testOk ? card.theme.primary : card.theme.danger
            text: (card.testOk ? "✓ 回复：" : "✗ ") + card.testText
            wrapMode: Text.Wrap
        }

        AppText {
            width: parent.width
            theme: card.theme
            role: "body"
            text: "直接打字说话（建提醒、聊天都行）"
        }

        Field {
            id: chatInput
            objectName: "aiChatInput"
            width: parent.width
            theme: card.theme
            label: "说给颐伴听"
            placeholder: "例如：明天早上八点提醒我吃降压药"
            fontSize: card.theme.px(22)
            maxLength: 200
            onEditingFinished: {}
        }

        AppButton {
            objectName: "aiTest"
            width: parent.width
            height: card.theme.touch
            theme: card.theme
            text: AssistantVM.busy ? "正在等回复…" : "发出去"
            kind: "primary"
            enabled: !AssistantVM.busy
            onClicked: card.sendText()
        }

        // 二次确认卡片：本地解析出的提案必须先给人看，点确认才写库。
        // review：原来没绑 height，Column 子项撑不开 Rectangle（高度=0），
        // 点"发出去"后界面没反应、提醒建不出来。这里按内容隐式高度绑定。
        Rectangle {
            id: pendingCard
            width: parent.width
            height: card.pendingPlan.ok === true
                    ? pendingColumn.implicitHeight + card.theme.gap * 2 : 0
            visible: card.pendingPlan.ok === true
            radius: card.theme.radiusSmall
            color: card.theme.surface
            border.width: 3
            border.color: card.theme.primary

            Column {
                id: pendingColumn
                width: parent.width - card.theme.gap * 2
                x: card.theme.gap
                y: card.theme.gap
                spacing: card.theme.gapSmall

                AppText {
                    width: parent.width
                    theme: card.theme
                    role: "heading"
                    text: "再确认一下"
                }

                AppText {
                    width: parent.width
                    theme: card.theme
                    role: "body"
                    wrapMode: Text.WordWrap
                    text: card.pendingPlan.confirmText ? card.pendingPlan.confirmText : ""
                }

                RowLayout {
                    width: parent.width
                    spacing: card.theme.gapSmall

                    AppButton {
                        Layout.fillWidth: true
                        theme: card.theme
                        text: card.pendingPlan.needsClarify === true ? "知道了" : "确认创建"
                        kind: "primary"
                        onClicked: card.confirmCreate()
                    }

                    AppButton {
                        Layout.fillWidth: true
                        theme: card.theme
                        text: "再想想"
                        kind: "secondary"
                        onClicked: {
                            card.pendingPlan = ({})
                            card.pendingText = ""
                        }
                    }
                }
            }
        }

        AppText {
            width: parent.width
            visible: AssistantVM.memory.length > 0
            theme: card.theme
            role: "label"
            color: card.theme.inkSoft
            wrapMode: Text.WordWrap
            text: "最近对话：" + AssistantVM.memory.map(function (m) {
                return (m.role === "agent" ? "颐伴：" : "我：") + m.text
            }).join("\n")
        }

        AppText {
            width: parent.width
            visible: !AssistantVM.configured
            theme: card.theme
            role: "label"
            color: card.theme.inkSoft
            text: "先把上面几项填好并保存，才能试发。"
            wrapMode: Text.WordWrap
        }

        AppButton {
            objectName: "aiSave"
            width: parent.width
            height: card.theme.touch
            theme: card.theme
            text: "保存 AI 设置"
            kind: "primary"
            onClicked: card.save()
        }
    }
}
