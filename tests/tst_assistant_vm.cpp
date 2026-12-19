// W2-1 危机接线回归（2026-12-19 review）：
// AssistantVM 不在任何测试目标里，危机话"发模型次数为 0 / crisisDetected 只发一次 /
// 忙时也先判危机"这三条 CI 一直测不到。这里直接构造 AssistantVM 验证。
//
// 注意：AssistantVM 构造会建 MsgSender 和 AppCore 单例，但不发任何请求（危机路径）。
// 真实网络请求只在 sentRequestCount>0 时可能发生；所有用例都断言为 0。

#include <QtTest/QtTest>

#include <QCoreApplication>
#include <QSignalSpy>

#include "assistant_vm.h"
#include "app_core.h"

class TestAssistantVm : public QObject
{
    Q_OBJECT

private slots:
    void crisisSendsNoRequestAndEmitsOnce();
    void crisisAnswerYesConfirmsOnce();
    void crisisAnswerNoCancelsOnce();
    void crisisCheckedBeforeBusy();
    void crisisNotWrittenToMemory();
};

void TestAssistantVm::crisisSendsNoRequestAndEmitsOnce()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);

    vm->ask(QStringLiteral("胸口疼，喘不过气"));

    QCOMPARE(vm->sentRequestCount(), 0);            // 绝不发给第三方模型（ADR-0001）
    QCOMPARE(detected.count(), 1);                  // 只发一次
    QCOMPARE(confirmed.count(), 0);                 // 命中时还不拨号
    QVERIFY(vm->crisisPending());                   // 进入"等要不要叫家人"状态
    // 问句是"要不要"，不是"这就通知家人"。
    QCOMPARE(detected.at(0).at(1).toString().contains(QStringLiteral("要不要")), true);
}

void TestAssistantVm::crisisAnswerYesConfirmsOnce()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    vm->ask(QStringLiteral("我摔倒了起不来"));
    QCOMPARE(confirmed.count(), 0);                 // 命中本身不拨号
    vm->ask(QStringLiteral("要，帮我叫"));          // 肯定回答
    QCOMPARE(confirmed.count(), 1);                 // 说"要"才确认一次
    QCOMPARE(cancelled.count(), 0);
    QVERIFY(!vm->crisisPending());
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::crisisAnswerNoCancelsOnce()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    vm->ask(QStringLiteral("我不想活了"));
    // "不用"里含"要"，必须先判否定，否则误拨号（评审 P0-2）。
    vm->ask(QStringLiteral("不用了"));
    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(confirmed.count(), 0);
    QVERIFY(!vm->crisisPending());
}

void TestAssistantVm::crisisCheckedBeforeBusy()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy rejected(vm, &AssistantVM::commandRejected);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);

    // 评审 P0-6：模型思考时说"胸口疼"曾被 ai_busy 挡掉，只弹"请稍等"。
    // 用友元直接构造忙态，验证危机判断排在忙判断之前。
    vm->setBusy(true);
    vm->ask(QStringLiteral("胸口疼，快叫人"));
    QCOMPARE(detected.count(), 1);       // 危机话仍被拦下
    QCOMPARE(rejected.count(), 0);       // 不能被 ai_busy 挡掉
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::crisisNotWrittenToMemory()
{
    AssistantVM *vm = new AssistantVM(this);
    const int before = vm->memory().size();
    vm->ask(QStringLiteral("胸口疼"));
    QCOMPARE(vm->memory().size(), before);  // 危机原话不进记忆，避免下轮发给模型
}

QTEST_MAIN(TestAssistantVm)
#include "tst_assistant_vm.moc"
