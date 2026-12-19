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
    void initTestCase();
    void crisisSendsNoRequestAndEmitsOnce();
    void crisisAnswerYesConfirmsOnce();
    void crisisAnswerNoCancelsOnce();
    void crisisCheckedBeforeBusy();
    void crisisNotWrittenToMemory();

    // W1-5 建计划确认流程四种情况。
    void confirmYesCreatesExactlyOnce();
    void confirmNoCancelsNoWrite();
    void confirmTimeoutCancelsNoWrite();
    void confirmUnrelatedKeepsWaiting();
    void confirmNoWordWinsOverYes(); // "不对"里含"对"，否定必须先判
};

void TestAssistantVm::initTestCase()
{
    // 用隔离的测试库，绝不碰用户真实数据。
    AppCore::instance()->resetStorage();
}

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

// ---- W1-5 建计划确认流程（评审 B-6 / W1-5 验收：肯定/否定/超时/无关话四种）----

// 一句能成功解析、且 needsClarify=false 的提案。

void TestAssistantVm::confirmYesCreatesExactlyOnce()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy proposed(vm, &AssistantVM::planProposed);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    const int before = AppCore::instance()->plans().size();

    const QVariantMap proposal = vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    QVERIFY(proposal.value(QStringLiteral("ok")).toBool());
    QVERIFY(vm->confirmPending());
    QCOMPARE(proposed.count(), 1);                          // 弹出时播报一次
    QCOMPARE(AppCore::instance()->plans().size(), before);  // 确认前绝不写库

    // 用文字回答"对"走统一入口（语音的下一句也是同一个 ask）。
    vm->ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(cancelled.count(), 0);
    QCOMPARE(AppCore::instance()->plans().size(), before + 1); // 写入恰好一条
    QVERIFY(!vm->confirmPending());

    // 连点"对"：确认态已清，confirmPlan 直接返回，不再写库。
    vm->confirmPlan();
    vm->ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(AppCore::instance()->plans().size(), before + 1);
}

void TestAssistantVm::confirmNoCancelsNoWrite()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(QStringLiteral("不对"));                        // 下一句先给确认流程，"不对"不发模型

    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(AppCore::instance()->plans().size(), before);   // 取消后数据不变
    QVERIFY(!vm->confirmPending());
    QCOMPARE(vm->sentRequestCount(), 0);                     // 确认流程不把这句发给大模型
}

void TestAssistantVm::confirmTimeoutCancelsNoWrite()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    QVERIFY(vm->m_confirmTimer->isActive());                 // 提案时启动 10 秒计时
    // 直接触发超时（friend），等价于"10 秒没回应"。
    vm->onConfirmTimeout();

    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(AppCore::instance()->plans().size(), before);
    QVERIFY(!vm->confirmPending());
    QVERIFY(!vm->m_confirmTimer->isActive());
}

void TestAssistantVm::confirmUnrelatedKeepsWaiting()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(QStringLiteral("今天天气怎么样"));              // 无关话：既不确认也不取消

    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(cancelled.count(), 0);
    QVERIFY(vm->confirmPending());                           // 仍在等，等下一句或超时
    QCOMPARE(vm->sentRequestCount(), 0);                     // 也不发给大模型

    // 无关话之后仍可正常确认。
    vm->ask(QStringLiteral("好"));
    QCOMPARE(confirmed.count(), 1);
}

void TestAssistantVm::confirmNoWordWinsOverYes()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(QStringLiteral("不对"));                        // "不对"含"对"字，否定必须先判

    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(confirmed.count(), 0);
}

QTEST_MAIN(TestAssistantVm)
#include "tst_assistant_vm.moc"
