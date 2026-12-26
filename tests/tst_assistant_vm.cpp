// W2-1 危机接线回归（2026-12-19 review）：
// AssistantVM 不在任何测试目标里，危机话"发模型次数为 0 / crisisDetected 只发一次 /
// 忙时也先判危机"这三条 CI 一直测不到。这里直接构造 AssistantVM 验证。
//
// 注意：AssistantVM 构造会建 MsgSender 和 AppCore 单例，但不发任何请求（危机路径）。
// 会发请求的用例只连本机的假服务器（memorySentByRole）或必然失败的本机地址。

#include <QtTest/QtTest>

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include "assistant_vm.h"
#include "app_core.h"
#include "local_intent.h"
#include "plan_tools.h"

using LocalIntent::Kind;
Q_DECLARE_METATYPE(LocalIntent::Kind)

// 本机的假大模型：记下收到的请求，按排好的顺序回话；没排的回"回答N"。
class FakeModel
{
public:
    QList<QJsonObject> requests;         // 每次请求的正文
    QList<QJsonObject> replies;          // 依次回的 message
    bool rejectTools = false;            // 装作不支持 tools
    QByteArray rejectStatus = "400 Bad Request";
    const char *rejectWith = "m does not support tools";
    bool hold = false;                   // 先不回，release() 再回

    bool start()
    {
        QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this] {
            QTcpSocket *socket = m_server.nextPendingConnection();
            auto received = std::make_shared<QByteArray>();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, received] {
                received->append(socket->readAll());
                const qsizetype head = received->indexOf("\r\n\r\n");
                static const QRegularExpression lengthRe(QStringLiteral("content-length:\\s*(\\d+)"),
                                                         QRegularExpression::CaseInsensitiveOption);
                const auto length = lengthRe.match(QString::fromLatin1(received->left(head)));
                if (head < 0 || received->size() < head + 4 + length.captured(1).toInt())
                    return;
                requests << QJsonDocument::fromJson(received->mid(head + 4)).object();
                m_waiting = socket;
                if (!hold)
                    release();
            });
        });
        return m_server.listen(QHostAddress::LocalHost);
    }
    bool use(AssistantVM &vm, bool ollama = false)
    {
        m_ollama = ollama;
        const QString url = QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort());
        vm.setProvider(ollama ? 1 : 0);
        return ollama ? vm.saveOllamaConfig(url, QStringLiteral("m"))
                      : vm.saveApiConfig(url, QStringLiteral("test"), QStringLiteral("m"));
    }
    void release()
    {
        if (rejectTools && requests.last().contains(QStringLiteral("tools"))) {
            send(rejectStatus, { { "error", QJsonObject { { "message", rejectWith } } } });
            return;
        }
        const QJsonObject message = replies.isEmpty()
            ? QJsonObject { { "content", QStringLiteral("回答%1").arg(requests.size()) } } : replies.takeFirst();
        // 同时带上两种接口的字段，一个假服务器两边都能用
        send("200 OK", { { "message", message },
                         { "choices", QJsonArray { QJsonObject { { "message", message } } } } });
    }
    // 模型要办一件事。云端的参数是字符串，Ollama 是对象
    QJsonObject call(const char *name, const QJsonObject &args) const
    {
        const QJsonValue value = m_ollama ? QJsonValue(args)
            : QJsonValue(QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact)));
        return { { "function", QJsonObject { { "name", name }, { "arguments", value } } } };
    }
    void willCall(const char *name, const QJsonObject &args)
    {
        replies << QJsonObject { { "content", QJsonValue::Null },
                                 { "tool_calls", QJsonArray { call(name, args) } } };
    }

private:
    void send(const QByteArray &status, const QJsonObject &object)
    {
        const QByteArray body = QJsonDocument(object).toJson();
        m_waiting->write("HTTP/1.1 " + status + "\r\nContent-Type: application/json\r\nConnection: close\r\n"
                         "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body);
        m_waiting->disconnectFromHost();
    }
    QTcpServer m_server;
    QTcpSocket *m_waiting = nullptr;
    bool m_ollama = false;
};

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

    // 三轮复核 R-1~R-4（docs/审计_AG1_611290c_二轮修复复核.md）
    void r1CrisisFirstInConfirm_data();
    void r1CrisisFirstInConfirm();       // 等确认时说危机话：先判危机、取消提案、不写库
    void r2ConfirmNoDoesNotCreate_data();
    void r2ConfirmNoDoesNotCreate();     // "不行/不好/不确定/疑问/闲话"不建成
    void r3CrisisAnswer_data();
    void r3CrisisAnswer();               // 求救别当拒绝、拒绝别当同意、闲话重问
    void r3CrisisTimeoutReaskThenAuto();
    void r4CrisisButtonsDirect();        // 按钮不经过文字判断

    // 7e95446 复核后补的四处
    void crisisRefusalVariants_data();
    void crisisRefusalVariants();        // 各种拒绝说法：取消，不能变成呼救
    void crisisNotRefusal_data();
    void crisisNotRefusal();             // 含"不/别/没"但不是拒绝：呼救或重问，不能取消
    void crisisLogWithoutCaregiver();    // 没联系人时日志如实写 120
    void confirmUnrelatedReasks();       // 听不懂：把确认问句再问一遍并重新计时
    void failedWriteIsNotReportedAsDone(); // 没写进库不能说"已设好"
    // 反问后的草稿
    void draftFilledThenConfirmed();     // 补上一项后仍要确认才写库
    void draftAsksNextMissingPart();     // 缺两项时接着问下一项
    void draftUnfitAnswerReasksOnceThenDrops();
    void draftTimesOut();
    void draftCancelled();
    void draftDroppedByCrisis();         // 危机优先，草稿作废
    void draftReplacedByFullSentence();  // 说了完整的新提醒就用新的
    void confirmParticles_data();
    void confirmParticles();             // "好呀/好嘛/行呗"算同意，"是嘛"不算

    // W2-2 本地意图 / W2-3 断网话术
    void localParse_data();
    void localParse();
    void memorySentByRole_data();
    void memorySentByRole();
    void toolChecks_data();
    void toolChecks();
    void toolUpdatesAfterConfirm_data();
    void toolUpdatesAfterConfirm();
    void toolCreatesAndDeletes();
    void toolDoses_data();
    void toolDoses();
    void toolKeepsTodayProgress();
    void toolChoiceNotHijacked_data();
    void toolChoiceNotHijacked();
    void draftVersusManage();
    void toolTextAndFlakyErrors();
    void toolAsksWhichOne_data();
    void toolAsksWhichOne();
    void toolNeverActsAlone_data();
    void toolNeverActsAlone();
    void toolIgnoredWhenStale();
    void toolConfirmWords_data();
    void toolConfirmWords();
    void toolsUnsupportedFallsBack();
    void falseClaimCorrected();
    void falseClaimAcrossTurns();
    void manageStaysLocalWithoutModel();
    void goodbyeEndsChat();
    void todayAnsweredLocally();
    void waterNeedsConfirm();
    void waterStopsAtGoal();
    void sleepAndActivityRecorded();
    void doneNeedsConfirm();
    void doneAsksWhichOne();
    void doneChoiceAfterExternalConfirm_data();
    void doneChoiceAfterExternalConfirm();
    void doneChangedBeforeWrite();
    void doneChoiceAfterEdit();
    void doneContextChanges();
    void doneDuringEscalation();
    void doneNotGuessed();
    void localWorksWhileModelBusy();
    void localNotInModelMemory();
    void doneChoiceDroppedByCrisis();
    void sosDiscardsLocalDialog();
    void crisisEndedByVoiceSos();        // 已喊"救命救命"进呼救：不重问、不再自动呼救
    // 语音入口（只走 ask()）
    void planBySpeech();                 // 说一句就能建提醒，不发大模型；缺项追问、确认才写库
    void planBySpeechWhileModelBusy();
    void confirmReaskIsCapped();         // 一直听不懂（电视声）：按取消处理，不无限重问
    void crisisUnclearGoesToSos();       // 危机问句一直听不懂：按无人回答进可取消的倒计时
    void answerTimerRestarts();
    void failureHasNoTechnicalWords_data();
    void failureHasNoTechnicalWords();

private:
    // 今天 hour 点，秒为 0；配合 setClockForTests 固定"现在"。
    static qint64 todayAt(int hour, int minute = 0)
    {
        return QDateTime(QDate::currentDate(), QTime(hour, minute)).toMSecsSinceEpoch();
    }
    static void freshAt(int hour, int minute = 0)
    {
        AppCore::instance()->resetStorage();
        AppCore::instance()->setClockForTests(todayAt(hour, minute));
    }
    static void addDaily(const QString &title, const QString &time, bool allowLate = true)
    {
        const QVariantMap rule { { QStringLiteral("kind"), QStringLiteral("daily") },
                                 { QStringLiteral("times"), QStringList { time } } };
        QVERIFY(AppCore::instance()->createPlan({ { QStringLiteral("title"), title },
                                                  { QStringLiteral("rule"), rule },
                                                  { QStringLiteral("allowLate"), allowLate } }) > 0);
    }
    static QString stateOf(const QString &title, int nth = 0)
    {
        for (const QVariant &entry : AppCore::instance()->occurrencesToday()) {
            const QVariantMap occ = entry.toMap();
            if (occ.value(QStringLiteral("title")).toString() == title && nth-- == 0)
                return occ.value(QStringLiteral("state")).toString();
        }
        return {};
    }

    QTemporaryDir m_settingsDir;

private slots:
    void init() { QSettings().clear(); }
    void cleanup() { AppCore::instance()->setClockForTests(0); }
};

void TestAssistantVm::initTestCase()
{
    // saveApiConfig 会写 QSettings：指到临时目录，绝不覆盖开发机上真实的 AI 设置。
    QVERIFY(m_settingsDir.isValid());
    QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_settingsDir.path());
    QCoreApplication::setOrganizationName(QStringLiteral("yiban-test"));
    QCoreApplication::setApplicationName(QStringLiteral("tst_assistant_vm"));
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

// ---- 三轮复核 R-1~R-4 ----

void TestAssistantVm::r1CrisisFirstInConfirm_data()
{
    QTest::addColumn<QString>("crisis");
    QTest::addColumn<QString>("planText");
    QTest::addColumn<bool>("planOk");
    QTest::newRow("胸疼") << QStringLiteral("胸口疼，喘不过气")
                          << QStringLiteral("明天早上八点提醒我吃降压药") << true;
    QTest::newRow("含好字") << QStringLiteral("我胸口好疼")
                            << QStringLiteral("明天早上八点提醒我吃降压药") << true;
    QTest::newRow("摔倒") << QStringLiteral("我摔倒了起不来")
                          << QStringLiteral("明天早上八点提醒我吃降压药") << true;
    QTest::newRow("不想活") << QStringLiteral("我不想活了")
                            << QStringLiteral("明天早上八点提醒我吃降压药") << true;
    QTest::newRow("coming") << QStringLiteral("快来人啊") << QStringLiteral("明天下午两点提醒我吃药") << true;
}

void TestAssistantVm::r1CrisisFirstInConfirm()
{
    QFETCH(QString, crisis);
    QFETCH(QString, planText);
    QFETCH(bool, planOk);
    Q_UNUSED(planOk);
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy proposed(vm, &AssistantVM::planProposed);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    const int before = AppCore::instance()->plans().size();

    // 先进入"等确认建计划"状态。
    QVERIFY(vm->proposePlan(planText).value(QStringLiteral("ok")).toBool());
    QVERIFY(vm->confirmPending());

    // 等确认时说危机话：R-1 要求先判危机、取消提案、不写库。
    vm->ask(crisis);

    QCOMPARE(detected.count(), 1);                          // 危机被识别
    QVERIFY(vm->crisisPending());                           // 进入危机流程
    QVERIFY(!vm->confirmPending());                         // 提案被取消
    QCOMPARE(AppCore::instance()->plans().size(), before);  // 绝不能写库
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::r2ConfirmNoDoesNotCreate_data()
{
    QTest::addColumn<QString>("answer");
    QTest::newRow("不行") << QStringLiteral("不行");
    QTest::newRow("不好") << QStringLiteral("不好");
    QTest::newRow("不可以") << QStringLiteral("不可以");
    QTest::newRow("不确定") << QStringLiteral("不确定");
    QTest::newRow("没对") << QStringLiteral("没对");
    QTest::newRow("改成九点行吗") << QStringLiteral("改成九点行吗");
    QTest::newRow("应该是晚上八点") << QStringLiteral("应该是晚上八点");
    QTest::newRow("天气好不好") << QStringLiteral("今天天气好不好");
    QTest::newRow("女儿是谁") << QStringLiteral("我女儿是谁");
    QTest::newRow("先别") << QStringLiteral("先别");
}

void TestAssistantVm::r2ConfirmNoDoesNotCreate()
{
    QFETCH(QString, answer);
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(answer);

    // 除"先别"是明确否定（取消）外，其余都应"再问一遍，不写库"。
    // 共同点：绝不因为含"行/好/对"就把计划建出来。
    QCOMPARE(AppCore::instance()->plans().size(), before);
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::r3CrisisAnswer_data()
{
    QTest::addColumn<QString>("answer");
    QTest::addColumn<int>("expectConfirmed"); // 1 进呼救，0 不进（取消或重问）
    // 这些曾被误判成"拒绝"，实际是求救/同意 → 必须进呼救
    QTest::newRow("疼死我了") << QStringLiteral("疼死我了") << 1;
    QTest::newRow("快点") << QStringLiteral("快点") << 1;
    QTest::newRow("可以") << QStringLiteral("可以") << 1;
    QTest::newRow("行") << QStringLiteral("行") << 1;
    QTest::newRow("通知女儿") << QStringLiteral("通知我女儿") << 1;
    QTest::newRow("没力气") << QStringLiteral("要，我没有力气说话了") << 1;
    QTest::newRow("家里没人") << QStringLiteral("家里没有人，快来") << 1;
    // 曾被误判成"同意"进呼救，实际是拒绝/闲话 → 不能进呼救
    QTest::newRow("别打电话") << QStringLiteral("别打电话") << 0;
    QTest::newRow("先别打") << QStringLiteral("先别打") << 0;
    QTest::newRow("好多了") << QStringLiteral("没事，好多了") << 0;
    QTest::newRow("天气") << QStringLiteral("今天天气好不好") << 0;
}

void TestAssistantVm::r3CrisisAnswer()
{
    QFETCH(QString, answer);
    QFETCH(int, expectConfirmed);
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);

    vm->ask(QStringLiteral("我胸口疼，喘不过气"));
    QCOMPARE(confirmed.count(), 0);
    vm->ask(answer);

    if (expectConfirmed)
        QCOMPARE(confirmed.count(), 1);
    else
        QCOMPARE(confirmed.count(), 0);
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::r3CrisisTimeoutReaskThenAuto()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);

    vm->ask(QStringLiteral("我摔倒了"));
    QCOMPARE(detected.count(), 1);

    // 第一次超时：重问一次，不进呼救。
    vm->onCrisisTimeout();
    QCOMPARE(detected.count(), 2);
    QCOMPARE(confirmed.count(), 0);
    QVERIFY(vm->crisisPending());

    // 第二次超时：无人答，按评审建议自动进可取消的呼救倒计时。
    vm->onCrisisTimeout();
    QCOMPARE(confirmed.count(), 1);
    QVERIFY(!vm->crisisPending());
}

void TestAssistantVm::r4CrisisButtonsDirect()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    // 点"叫家人"按钮：直接确认。
    vm->ask(QStringLiteral("我摔倒了"));
    vm->confirmCrisis();
    QCOMPARE(confirmed.count(), 1);
    QVERIFY(!vm->crisisPending());

    // 点"不用"按钮：直接取消，不写库。
    AssistantVM *vm2 = new AssistantVM(this);
    QSignalSpy cancelled2(vm2, &AssistantVM::crisisCancelled);
    vm2->ask(QStringLiteral("我胸口疼"));
    vm2->cancelCrisis();
    QCOMPARE(cancelled2.count(), 1);
    QVERIFY(!vm2->crisisPending());
}

// ---- 7e95446 复核后补的四处 ----

void TestAssistantVm::crisisRefusalVariants_data()
{
    QTest::addColumn<QString>("answer");
    QTest::newRow("不用帮我叫人") << QStringLiteral("不用帮我叫人");
    QTest::newRow("不用你帮我打电话") << QStringLiteral("不用你帮我打电话");
    QTest::newRow("别帮我联系女儿") << QStringLiteral("别帮我联系女儿");
    QTest::newRow("别打电话") << QStringLiteral("别打电话");
    QTest::newRow("别打电话给我女儿") << QStringLiteral("别打电话给我女儿");
    QTest::newRow("不用打120") << QStringLiteral("不用打120");
    QTest::newRow("不要叫救护车") << QStringLiteral("不要叫救护车");
    QTest::newRow("先别打") << QStringLiteral("先别打");
    QTest::newRow("不用来人") << QStringLiteral("不用来人");
    QTest::newRow("没事，好多了") << QStringLiteral("没事，好多了");
    QTest::newRow("我没事") << QStringLiteral("我没事");
    QTest::newRow("没事没事，你别打了") << QStringLiteral("没事没事，你别打了");
    QTest::newRow("不用了，谢谢") << QStringLiteral("不用了，谢谢");
    QTest::newRow("不用呀") << QStringLiteral("不用呀");
    QTest::newRow("不疼了，不用叫") << QStringLiteral("不疼了，不用叫");
    QTest::newRow("没事儿") << QStringLiteral("没事儿");
    QTest::newRow("没事儿，不用") << QStringLiteral("没事儿，不用");
    QTest::newRow("不用管我") << QStringLiteral("不用管我");
    QTest::newRow("不用麻烦了") << QStringLiteral("不用麻烦了");
    QTest::newRow("不用，我自己能起来") << QStringLiteral("不用，我自己能起来");
    QTest::newRow("我没摔倒") << QStringLiteral("我没摔倒");
    QTest::newRow("没摔，好着呢") << QStringLiteral("没摔，好着呢");
    QTest::newRow("不想打") << QStringLiteral("不想打");
}

void TestAssistantVm::crisisRefusalVariants()
{
    QFETCH(QString, answer);
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    vm->ask(QStringLiteral("我摔倒了"));
    vm->ask(answer);

    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(cancelled.count(), 1);
    QVERIFY(!vm->crisisPending());
    QVERIFY(!vm->m_crisisTimer->isActive()); // 不能稍后又自动呼救
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::crisisNotRefusal_data()
{
    QTest::addColumn<QString>("answer");
    QTest::addColumn<int>("expectConfirmed"); // 1 进呼救，0 重问
    QTest::newRow("别打电话了，快来人") << QStringLiteral("别打电话了，快来人") << 1;
    QTest::newRow("不用打120，快叫我女儿") << QStringLiteral("不用打120，快叫我女儿") << 1;
    QTest::newRow("我没力气，帮我叫人") << QStringLiteral("我没力气，帮我叫人") << 1;
    QTest::newRow("我不行了") << QStringLiteral("我不行了") << 1;
    QTest::newRow("没摔倒，就是胸口疼") << QStringLiteral("没摔倒，就是胸口疼") << 0;
    QTest::newRow("不用，我自己起不来") << QStringLiteral("不用，我自己起不来") << 0;
    QTest::newRow("没事儿吗") << QStringLiteral("没事儿吗") << 0;
    QTest::newRow("别不管我") << QStringLiteral("别不管我") << 0;
    QTest::newRow("不是没事") << QStringLiteral("不是没事") << 0;
    QTest::newRow("没事吗") << QStringLiteral("没事吗") << 0;
    QTest::newRow("不叫不行") << QStringLiteral("不叫不行") << 0;
    QTest::newRow("没让你帮我叫人") << QStringLiteral("没让你帮我叫人") << 0;
    QTest::newRow("别打电话，我就是有点头疼") << QStringLiteral("别打电话，我就是有点头疼") << 0;
}

void TestAssistantVm::crisisNotRefusal()
{
    QFETCH(QString, answer);
    QFETCH(int, expectConfirmed);
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    vm->ask(QStringLiteral("我摔倒了"));
    vm->ask(answer);

    QCOMPARE(cancelled.count(), 0);
    QCOMPARE(confirmed.count(), expectConfirmed);
    QCOMPARE(detected.count(), expectConfirmed ? 1 : 2);
    QCOMPARE(vm->crisisPending(), expectConfirmed == 0);
}

void TestAssistantVm::crisisLogWithoutCaregiver()
{
    AppCore *core = AppCore::instance();
    core->resetStorage();
    const auto latest = [core] {
        return core->operationLog().first().toMap().value(QStringLiteral("text")).toString();
    };
    core->setProfile(QStringLiteral("测试"), QString(), QString());
    AssistantVM *vm = new AssistantVM(this);
    vm->ask(QStringLiteral("我摔倒了"));
    vm->confirmCrisis();
    QVERIFY2(latest().contains(QStringLiteral("120")), qPrintable(latest()));
    QVERIFY2(!latest().contains(QStringLiteral("SOS")), qPrintable(latest()));

    // 两次没人答、自动进倒计时的那条也一样。
    vm->ask(QStringLiteral("我摔倒了"));
    vm->onCrisisTimeout();
    vm->onCrisisTimeout();
    QVERIFY2(latest().contains(QStringLiteral("120")), qPrintable(latest()));
    QVERIFY2(latest().contains(QStringLiteral("无人回答")), qPrintable(latest()));
    core->resetStorage();
}

void TestAssistantVm::confirmUnrelatedReasks()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy proposed(vm, &AssistantVM::planProposed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    QCOMPARE(proposed.count(), 1);
    vm->m_confirmTimer->stop(); // 停表后再答，才能看出重问时有没有重新计时
    vm->ask(QStringLiteral("我女儿是谁"));

    QCOMPARE(proposed.count(), 2);
    QCOMPARE(proposed.at(1).at(0), proposed.at(0).at(0));
    QVERIFY(vm->m_confirmTimer->isActive());
    QVERIFY(vm->confirmPending());
    QCOMPARE(cancelled.count(), 0);
}

void TestAssistantVm::failedWriteIsNotReportedAsDone()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->m_pendingPlan[QStringLiteral("title")] = QString(); // 让写库失败
    vm->confirmPlan();

    QCOMPARE(AppCore::instance()->plans().size(), before);
    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(cancelled.count(), 1);
    QVERIFY(!cancelled.at(0).at(0).toString().contains(QStringLiteral("已设好")));
    QVERIFY(!vm->confirmPending());
}

// ---- 反问后的草稿 ----

void TestAssistantVm::draftFilledThenConfirmed()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy clarify(vm, &AssistantVM::planClarify);
    QSignalSpy proposed(vm, &AssistantVM::planProposed);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    QCOMPARE(clarify.count(), 1);
    QVERIFY(vm->draftPending());
    QVERIFY(vm->m_draftTimer->isActive());
    QVERIFY(!vm->confirmPending());

    vm->ask(QStringLiteral("晚上"));                        // 语音和文字的下一句都走得通
    QVERIFY(!vm->draftPending());
    QVERIFY(!vm->m_draftTimer->isActive());
    QVERIFY(vm->confirmPending());
    QCOMPARE(proposed.count(), 1);
    QCOMPARE(AppCore::instance()->plans().size(), before);   // 确认前不写库

    vm->ask(QStringLiteral("对"));
    QCOMPARE(AppCore::instance()->plans().size(), before + 1);
    const QVariantMap rule = AppCore::instance()->plans().last().toMap().value(QStringLiteral("rule")).toMap();
    QCOMPARE(rule.value(QStringLiteral("times")).toStringList(), QStringList { QStringLiteral("20:00") });
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::draftAsksNextMissingPart()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy clarify(vm, &AssistantVM::planClarify);
    vm->proposePlan(QStringLiteral("每周八点提醒我吃药"));
    vm->proposePlan(QStringLiteral("星期三"));
    QCOMPARE(clarify.count(), 2);
    QVERIFY(clarify.at(0).at(0) != clarify.at(1).at(0));
    QVERIFY(vm->draftPending());
    vm->proposePlan(QStringLiteral("晚上"));
    QVERIFY(vm->confirmPending());
    QVERIFY(vm->pendingPlan().value(QStringLiteral("confirmText")).toString()
                .contains(QStringLiteral("每周三晚上")));
}

void TestAssistantVm::draftUnfitAnswerReasksOnceThenDrops()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy clarify(vm, &AssistantVM::planClarify);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    vm->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    vm->ask(QStringLiteral("今天天气怎么样"));
    QCOMPARE(clarify.count(), 2);
    QCOMPARE(clarify.at(1).at(0), clarify.at(0).at(0));
    QVERIFY(vm->draftPending());
    vm->ask(QStringLiteral("我女儿是谁"));
    QCOMPARE(clarify.count(), 2);
    QCOMPARE(cancelled.count(), 1);
    QVERIFY(!vm->draftPending());
    QVERIFY(!vm->confirmPending());
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::draftTimesOut()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    vm->m_draftTimer->setInterval(20); // 让定时器真的触发
    vm->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    QTRY_COMPARE(cancelled.count(), 1);
    QVERIFY(!vm->draftPending());
}

void TestAssistantVm::draftCancelled()
{
    for (const QString &answer : { QStringLiteral("算了"), QStringLiteral("不用了"), QStringLiteral("不设了吧") }) {
        AssistantVM *vm = new AssistantVM(this);
        QSignalSpy clarify(vm, &AssistantVM::planClarify);
        QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
        vm->proposePlan(QStringLiteral("每天早上八点提醒我"));
        vm->ask(answer);
        QVERIFY2(!vm->draftPending(), qPrintable(answer));
        QCOMPARE(cancelled.count(), 1);
        QCOMPARE(clarify.count(), 1);
        QVERIFY(!vm->confirmPending());
    }
}

void TestAssistantVm::draftDroppedByCrisis()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    vm->proposePlan(QStringLiteral("每天早上八点提醒我"));
    vm->ask(QStringLiteral("我胸口疼"));
    QCOMPARE(detected.count(), 1);
    QVERIFY(!vm->draftPending());
    QVERIFY(!vm->m_draftTimer->isActive());
    // 等危机回答时，建计划入口不能插进来。
    QVERIFY(!vm->proposePlan(QStringLiteral("明天早上八点提醒我吃药")).value(QStringLiteral("ok")).toBool());
    QVERIFY(!vm->confirmPending());
    QVERIFY(vm->crisisPending());
}

void TestAssistantVm::draftReplacedByFullSentence()
{
    AssistantVM *vm = new AssistantVM(this);
    vm->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    vm->proposePlan(QStringLiteral("明天早上九点提醒我去公园"));
    QVERIFY(!vm->draftPending());
    QVERIFY(vm->confirmPending());
    QCOMPARE(vm->pendingPlan().value(QStringLiteral("title")).toString(), QStringLiteral("去公园"));

    // 新的一句也缺东西：草稿换成新的，不是旧的。
    AssistantVM *vm2 = new AssistantVM(this);
    vm2->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    vm2->proposePlan(QStringLiteral("明天两点提醒我去医院"));
    QVERIFY(vm2->draftPending());
    vm2->proposePlan(QStringLiteral("下午"));
    QCOMPARE(vm2->pendingPlan().value(QStringLiteral("title")).toString(), QStringLiteral("去医院"));
    QCOMPARE(vm2->pendingPlan().value(QStringLiteral("time")).toString(), QStringLiteral("14:00"));
}

void TestAssistantVm::confirmParticles_data()
{
    QTest::addColumn<QString>("answer");
    QTest::addColumn<bool>("created");
    QTest::newRow("好呀") << QStringLiteral("好呀") << true;
    QTest::newRow("好嘛") << QStringLiteral("好嘛") << true;
    QTest::newRow("行呗") << QStringLiteral("行呗") << true;
    QTest::newRow("对的") << QStringLiteral("对的") << true;
    QTest::newRow("是嘛") << QStringLiteral("是嘛") << false;
    QTest::newRow("是嘛？") << QStringLiteral("是嘛？") << false;
}

void TestAssistantVm::confirmParticles()
{
    QFETCH(QString, answer);
    QFETCH(bool, created);
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(answer);
    QCOMPARE(AppCore::instance()->plans().size(), before + (created ? 1 : 0));
}

// ---- W2-2 本地意图 / W2-3 断网话术 ----

void TestAssistantVm::localParse_data()
{
    QTest::addColumn<Kind>("kind");
    QTest::addColumn<int>("amount");
    QTest::addColumn<QString>("topic");
    const auto row = [](const char *text, Kind kind, int amount = 1, const char *topic = "") {
        QTest::newRow(text) << kind << amount << QString::fromUtf8(topic);
    };
    for (const char *t : { "我今天还要干啥", "今天还要干什么？", "今天还有什么事", "我今天有啥安排",
                           "今天有什么提醒吗", "接下来要做什么呀", "我还有什么没做", "今天的安排",
                           "今天的安排是什么", "看看今天有哪些提醒", "今天的药吃完了吗", "今天还有药没吃吗",
                           "今天要吃什么药", "今天还剩什么事没做" })
        row(t, Kind::TodayQuery);
    for (const char *t : { "我刚喝了杯水", "我喝了杯水。", "喝水了", "我喝了一杯温水", "刚喝完水",
                           "我喝过水了", "水我喝了", "水喝完了", "我今天喝水了" })
        row(t, Kind::Water);
    row("我刚喝了两杯水", Kind::Water, 2);
    row("又喝了2杯水", Kind::Water, 2);
    for (const char *t : { "我要睡了", "我睡觉了", "我去睡觉了", "该睡觉了", "我准备睡觉啦" })
        row(t, Kind::SleepStart);
    for (const char *t : { "我睡醒了", "我起床了", "刚睡醒了", "我醒了" })
        row(t, Kind::SleepEnd);
    for (const char *t : { "不聊了", "好了不聊了。", "好啦，不说啦", "没事了", "没事了，谢谢你", "没别的事了",
                           "不用了", "再见", "拜拜！", "就这样吧", "那先这样", "今天就聊到这吧",
                           "下次再聊", "别说了", "不跟你聊了", "我不聊了，你歇着吧", "不想聊了", "我不想说了",
                           "算了不聊了", "不聊啦，拜拜", "不聊了不聊了", "我累了，不聊了", "不聊了，我去睡了",
                           "不聊了，晚安", "晚安", "再见小伴", "拜拜了您", "明天见", "待会儿再聊", "以后再聊",
                           "就到这吧", "没事儿了", "哎，不聊了", "今天就这样吧" })
        row(t, Kind::Goodbye);
    // 多半是在回答上一句，或者另有所指：接着聊
    for (const char *t : { "没事", "没有了", "谢谢你", "好的", "聊聊天吧", "不聊这个了", "我不想说了算了",
                           "女儿好久没跟我聊了", "他不说了", "再见到她是哪天", "药不用了吗", "这样行吗", "今天没什么事了",
                           "我就这样了", "我就这样", "明天见女儿", "我累了", "他说不聊了", "胸口疼不说了" })
        row(t, Kind::None);
    row("我散步回来了", Kind::Activity, 15);
    row("我散完步了", Kind::Activity, 15);
    row("我刚去散步了", Kind::Activity, 15);
    row("我散了半个小时步", Kind::Activity, 30);
    row("我刚散步20分钟", Kind::Activity, 20);
    row("我出去散步了一个半小时", Kind::None);
    row("家务做完了", Kind::Activity, 10);
    row("我刚扫完地", Kind::Activity, 10);
    row("药我吃过了", Kind::MarkDone, 1, "药");
    row("我吃过药了", Kind::MarkDone, 1, "药");
    row("我刚吃了药", Kind::MarkDone, 1, "药");
    row("降压药吃了", Kind::MarkDone, 1, "降压药");
    row("我把降压药吃了", Kind::MarkDone, 1, "降压药");
    row("降压药我已经吃过了", Kind::MarkDone, 1, "降压药");
    row("早上的降压药吃过了", Kind::MarkDone, 1, "降压药");
    row("我吃了两片降压药", Kind::MarkDone, 1, "降压药");
    row("血压量过了", Kind::MarkDone, 1, "血压");
    row("我量完血压了", Kind::MarkDone, 1, "血压");
    row("降压药吃过啦", Kind::MarkDone, 1, "降压药");
    row("吃过了", Kind::MarkDone);

    // 不能误记：没做、想做、问句、别人、闲聊。
    for (const char *t : { "我想喝水", "我要喝水", "我喝水", "水喝了吗", "我还没喝水", "没喝水了",
                           "别忘了喝水", "喝水了吗", "我女儿喝了杯水", "我今天喝了三杯水", "喝了十杯水",
                           "我喝了杯茶", "药还没吃", "我没吃药", "药吃了吗", "我女儿吃过药了",
                           "老伴把药吃了", "药吃了一半", "要不要吃药了", "我不想吃药了",
                           "我去散步了", "我想去散步", "我睡不着", "我不想睡了", "我昨晚没睡好",
                           "今天干啥了", "你今天要干啥", "今天有什么新闻", "今天天气怎么样",
                           "我女儿今天要干啥", "明天要干啥", "给我讲个笑话", "今天想出去走走",
                           "降压药改到九点", "", "吃" })
        row(t, Kind::None);
}

void TestAssistantVm::localParse()
{
    QFETCH(Kind, kind);
    QFETCH(int, amount);
    QFETCH(QString, topic);
    const LocalIntent::Result got = LocalIntent::parse(QString::fromUtf8(QTest::currentDataTag()));
    QCOMPARE(int(got.kind), int(kind));
    QCOMPARE(got.amount, amount);
    QCOMPARE(got.topic, topic);
}

void TestAssistantVm::memorySentByRole_data()
{
    QTest::addColumn<bool>("ollama");
    QTest::newRow("api") << false;
    QTest::newRow("ollama") << true;
}

// 记最近 10 轮，按角色分条发：system、旧的在前、这一句在最后且只出现一次
void TestAssistantVm::memorySentByRole()
{
    QFETCH(bool, ollama);
    freshAt(10);
    FakeModel server;
    QVERIFY(server.start());
    AppCore *core = AppCore::instance();
    const QString elder = core->elderName(), family = core->caregiverName(),
                  phone = core->caregiverPhone();
    AssistantVM vm;
    const int provider = vm.provider();
    const auto restore = qScopeGuard([&] {
        vm.setProvider(provider);
        core->setProfile(elder, family, phone);
    });
    core->setProfile(QStringLiteral("王奶奶"), QStringLiteral("小王"), QStringLiteral("13800000000"));
    QVERIFY(server.use(vm, ollama));
    QSignalSpy reply(&vm, &AssistantVM::replyReady);
    const auto question = [](int n) { return QStringLiteral("给我讲个故事") + QChar('A' + n - 1); };
    for (int n = 1; n <= 12; ++n) {
        if (n == 12)                             // 时间要按问的那一刻填，不是启动时的
            core->setClockForTests(QDateTime(QDate(2026, 12, 24), QTime(15, 5)).toMSecsSinceEpoch());
        vm.ask(question(n));
        QTRY_COMPARE(reply.count(), n);
    }

    QList<QJsonArray> requests;
    for (const QJsonObject &body : std::as_const(server.requests))
        requests << body.value(QStringLiteral("messages")).toArray();
    QCOMPARE(requests.size(), 12);
    QCOMPARE(requests.first().size(), 2);        // 第一句没有历史
    const QJsonArray last = requests.last();
    QCOMPARE(last.size(), 1 + 20 + 1);
    const auto field = [&](int i, const char *key) {
        return last.at(i).toObject().value(QLatin1String(key)).toString();
    };
    QCOMPARE(field(0, "role"), QStringLiteral("system"));
    QVERIFY(!field(0, "content").contains(QStringLiteral("给我讲个故事")));
    QVERIFY(field(0, "content").contains(QStringLiteral("小王")));
    QVERIFY2(field(0, "content").contains(QStringLiteral("【现在】2026年12月24日 星期四 15点5分")),
             qPrintable(field(0, "content")));
    for (const QJsonArray &messages : std::as_const(requests))   // 家人电话不发给第三方
        QVERIFY(!QJsonDocument(messages).toJson().contains("13800000000"));
    for (int i = 0; i < 10; ++i) {               // 第 12 句带的是第 2～11 轮
        QCOMPARE(field(1 + i * 2, "role"), QStringLiteral("user"));
        QCOMPARE(field(1 + i * 2, "content"), question(i + 2));
        QCOMPARE(field(2 + i * 2, "role"), QStringLiteral("assistant"));
        QCOMPARE(field(2 + i * 2, "content"), QStringLiteral("回答%1").arg(i + 2));
    }
    QCOMPARE(field(21, "role"), QStringLiteral("user"));
    QCOMPARE(field(21, "content"), question(12));
    QCOMPARE(vm.memory().size(), 20);

    vm.clearMemory();
    vm.ask(question(13));
    QTRY_COMPARE(reply.count(), 13);
    QCOMPARE(server.requests.last().value(QStringLiteral("messages")).toArray().size(), 2); // 清空后不再带旧对话
}

// ---------------------------------------------------------------- 大模型提出的动作

namespace {
QVariantMap planOf(qint64 id, const QString &title, const QVariantMap &rule)
{
    return { { QStringLiteral("planId"), id }, { QStringLiteral("title"), title },
             { QStringLiteral("dose"), QString() }, { QStringLiteral("rule"), rule } };
}
QVariantMap dailyAt(const QStringList &times)
{
    return { { QStringLiteral("kind"), QStringLiteral("daily") }, { QStringLiteral("times"), times } };
}
QStringList timesOfPlan(const QString &title)
{
    for (const QVariant &entry : AppCore::instance()->plans()) {
        if (entry.toMap().value(QStringLiteral("title")).toString() == title)
            return entry.toMap().value(QStringLiteral("rule")).toMap().value(QStringLiteral("times")).toStringList();
    }
    return {};
}
} // namespace

void TestAssistantVm::toolChecks_data()
{
    QTest::addColumn<QByteArray>("name");
    QTest::addColumn<QByteArray>("args");
    QTest::addColumn<QString>("said");
    QTest::addColumn<int>("proposals");
    QTest::addColumn<QString>("text");      // 确认语（1 个提案时完全一致），或回话里要有的字
    const auto row = [](const char *tag, const char *name, const QByteArray &args, const char *said, int n,
                        const char *text) {
        QTest::newRow(tag) << QByteArray(name) << args << QString::fromUtf8(said) << n
                           << QString::fromUtf8(text);
    };
    row("每天", "create_plan", R"({"title":"吃钙片","time":"8:05","repeat":"daily","dose":"1片"})",
        "以后早上八点零五喊我吃一片钙片", 1, "每天早上8点5分提醒您吃钙片，1片，对吗？");
    row("一次", "create_plan", R"({"title":"去医院","time":"14:00","repeat":"once","date":"2026-12-25"})",
        "", 1, "明天下午14点提醒您去医院，对吗？");
    row("远一点的日期", "create_plan", R"({"title":"去医院","time":"14:00","repeat":"once","date":"2027-01-03"})",
        "", 1, "2027年1月3号下午14点提醒您去医院，对吗？");
    row("每周", "create_plan", R"({"title":"量血压","time":"09:00","repeat":"weekly","weekdays":[3,"1",3]})",
        "", 1, "每周一、三早上9点提醒您量血压，对吗？");
    row("每月", "create_plan", R"({"title":"交水费","time":"09:00","repeat":"monthly","month_day":5})",
        "", 1, "每月5号早上9点提醒您交水费，对吗？");
    row("编的剂量", "create_plan", R"({"title":"吃钙片","time":"08:00","repeat":"daily","dose":"2片"})",
        "早上八点喊我吃钙片", 0, "吃多少");
    row("剂量只对上一截", "create_plan", R"({"title":"吃钙片","time":"08:00","repeat":"daily","dose":"1片"})",
        "吃11片", 0, "吃多少");
    row("时间过了", "create_plan", R"({"title":"去医院","time":"09:59","repeat":"once","date":"2026-12-24"})",
        "", 0, "已经过了");
    row("没有日期", "create_plan", R"({"title":"去医院","time":"14:00","repeat":"once"})", "", 0, "没听准");
    row("日期不存在", "create_plan", R"({"title":"去医院","time":"14:00","repeat":"once","date":"2026-02-30"})",
        "", 0, "没听准");
    row("星期八", "create_plan", R"({"title":"量血压","time":"09:00","repeat":"weekly","weekdays":[8]})", "", 0, "没听准");
    row("没有星期几", "create_plan", R"({"title":"量血压","time":"09:00","repeat":"weekly"})", "", 0, "没听准");
    row("三十二号", "create_plan", R"({"title":"交水费","time":"09:00","repeat":"monthly","month_day":32})", "", 0, "没听准");
    row("时间不对", "create_plan", R"({"title":"吃药","time":"25:00","repeat":"daily"})", "", 0, "没听准");
    row("不认识的重复", "create_plan", R"({"title":"吃药","time":"08:00","repeat":"hourly"})", "", 0, "没听准");
    row("没有名字", "create_plan", R"({"title":" ","time":"08:00","repeat":"daily"})", "", 0, "没听准");
    row("名字太长", "create_plan", R"({"title":"吃一二三四五六七八九十一二三四五六药","time":"08:00","repeat":"daily"})", "", 0, "太长");
    row("参数读不懂", "create_plan", "{}", "", 0, "没听准");

    row("改时间", "update_plan_time", R"({"keyword":"降压药","new_time":"09:00"})", "", 1,
        "每天早上8点的吃降压药，改到早上9点，对吗？");
    row("带多余的字", "update_plan_time", R"({"keyword":"吃降压药的提醒","new_time":"09:00"})", "", 1,
        "每天早上8点的吃降压药，改到早上9点，对吗？");
    row("一天两次没说哪次", "update_plan_time", R"({"keyword":"钙片","new_time":"09:00"})", "", 2, "");
    row("一天两次说了哪次", "update_plan_time", R"({"keyword":"钙片","new_time":"21:00","old_time":"20:00"})", "", 1,
        "每天晚上20点的钙片，改到晚上21点，对吗？");
    row("本来就是", "update_plan_time", R"({"keyword":"降压药","new_time":"08:00"})", "", 0, "不用改");
    row("那个点已经有了", "update_plan_time", R"({"keyword":"钙片","new_time":"20:00","old_time":"07:00"})", "", 0, "已经有");
    row("没有这条", "update_plan_time", R"({"keyword":"胰岛素","new_time":"09:00"})", "", 0, "没找到胰岛素");
    row("没有那个点", "update_plan_time", R"({"keyword":"降压药","new_time":"09:00","old_time":"12:00"})", "", 0, "没有中午12点");
    row("饭后的改不了", "update_plan_time", R"({"keyword":"消食片","new_time":"09:00"})", "", 0, "提醒页");
    row("过去的不算", "delete_plan", R"({"keyword":"复查"})", "", 0, "没找到复查");
    row("一次性的改到过去", "update_plan_time", R"({"keyword":"体检","new_time":"09:00"})", "", 0, "已经过了");
    row("一次性的", "update_plan_time", R"({"keyword":"体检","new_time":"16:30"})", "", 1,
        "今天下午15点的体检，改到下午16点30分，对吗？");
    // 名字只说了一半，或者只说了时间
    for (const char *k : { "吃药", "早上的药", "早上吃的药", "早上八点的药", "那个药", "药", "闹钟", "八点的闹钟", "" })
        row(qPrintable(QStringLiteral("叫法 ") + QString::fromUtf8(k)), "update_plan_time",
            QStringLiteral(R"({"keyword":"%1","new_time":"09:00","old_time":"08:00"})").arg(QString::fromUtf8(k)).toUtf8(),
            "把早上八点的改到九点", 1, "每天早上8点的吃降压药，改到早上9点，对吗？");
    row("八点没说早晚", "delete_plan", R"({"keyword":"钙片","time":"08:00"})", "把八点的钙片删掉", 1,
        "只删掉每天晚上20点的钙片，别的照旧，对吗？");
    row("只说晚上的", "delete_plan", R"({"keyword":"钙片"})", "把晚上的钙片删掉", 1,
        "只删掉每天晚上20点的钙片，别的照旧，对吗？");
    row("晚上的改到早上", "update_plan_time", R"({"keyword":"钙片","new_time":"09:00"})", "把晚上的钙片改到早上九点", 1,
        "每天晚上20点的钙片，改到早上9点，对吗？");
    row("新时间里的早上不算", "update_plan_time", R"({"keyword":"钙片","new_time":"09:00"})", "钙片改到早上九点", 2, "");
    row("钟点只在名字里", "delete_plan", R"({"keyword":"七点的钙片"})", "", 1, "只删掉每天早上7点的钙片，别的照旧，对吗？");
    row("钟点只在原话里", "delete_plan", R"({"keyword":"钙片"})", "把八点的钙片删了", 1, "只删掉每天晚上20点的钙片，别的照旧，对吗？");
    row("血压药不是量血压", "delete_plan", R"({"keyword":"血压药"})", "", 1, "要删掉每天早上8点吃降压药的提醒，对吗？");
    row("没有的药不能对上别的", "delete_plan", R"({"keyword":"体检药"})", "", 0, "没找到体检药");
    row("晚上没有这条", "delete_plan", R"({"keyword":"降压药"})", "把晚上的降压药删掉", 0, "没找到您说的");
    row("名字带括号", "delete_plan", R"({"keyword":"维生素"})", "", 1, "要删掉每周一到周五早上7点30分维生素饭后的提醒，对吗？");
    row("半夜改不了", "update_plan_time", R"({"keyword":"拔针","new_time":"00:00"})", "", 0, "半夜");
    row("名字里塞剂量", "create_plan", R"({"title":"吃降压药2片","time":"20:00","repeat":"daily"})", "每天晚上八点吃降压药", 0, "吃多少");
    row("括号里的不要", "create_plan", R"({"title":"吃降压药（2片）","time":"20:00","repeat":"daily"})", "每天晚上八点吃降压药", 1,
        "每天晚上20点提醒您吃降压药，对吗？");
    row("名字空的", "delete_plan", R"({"keyword":""})", "", 0, "没听准");

    row("删整条", "delete_plan", R"({"keyword":"降压药"})", "", 1, "要删掉每天早上8点吃降压药的提醒，对吗？");
    row("删整条说全几次", "delete_plan", R"({"keyword":"钙片"})", "", 1, "要删掉每天早上7点和晚上20点钙片的提醒，对吗？");
    row("只删一次", "delete_plan", R"({"keyword":"钙片","time":"20:00"})", "", 1, "只删掉每天晚上20点的钙片，别的照旧，对吗？");
    row("药对上好几条", "delete_plan", R"({"keyword":"药"})", "", 2, "");
    row("乱编的动作", "call_family", R"({"phone":"120"})", "", 0, "不会办");
}

// 模型给的参数一项一项查：合格的变成确认语，不合格的说清楚，绝不猜
void TestAssistantVm::toolChecks()
{
    QFETCH(QByteArray, name);
    QFETCH(QByteArray, args);
    QFETCH(QString, said);
    QFETCH(int, proposals);
    QFETCH(QString, text);
    const QString once = QStringLiteral("once"), kind = QStringLiteral("kind"), at = QStringLiteral("at");
    const QVariantList plans {
        planOf(1, QStringLiteral("吃降压药"), dailyAt({ QStringLiteral("08:00") })),
        planOf(2, QStringLiteral("钙片"), dailyAt({ QStringLiteral("07:00"), QStringLiteral("20:00") })),
        planOf(3, QStringLiteral("复查"), { { kind, once }, { at, QStringLiteral("2026-12-20T09:00:00") } }),
        planOf(4, QStringLiteral("体检"), { { kind, once }, { at, QStringLiteral("2026-12-24T15:00:00") } }),
        planOf(6, QStringLiteral("维生素（饭后）"), { { kind, QStringLiteral("weekly") },
                                              { QStringLiteral("weekdays"), QVariantList { 1, 2, 3, 4, 5 } },
                                              { QStringLiteral("times"), QStringList { QStringLiteral("07:30") } } }),
        planOf(8, QStringLiteral("量血压"), dailyAt({ QStringLiteral("06:30") })),
        planOf(7, QStringLiteral("拔针"), { { kind, once }, { at, QStringLiteral("2026-12-26T22:00:00") } }),
        planOf(5, QStringLiteral("消食片"), { { kind, QStringLiteral("meal_offset") },
                                              { QStringLiteral("anchor"), QStringList { QStringLiteral("12:00") } },
                                              { QStringLiteral("offset_minutes"), 30 } }),
    };
    const QJsonObject call { { "name", QString::fromUtf8(name) },
                             { "arguments", QJsonDocument::fromJson(args).object() } };
    const auto got = PlanTools::check({ call }, plans, said, said, QDateTime(QDate(2026, 12, 24), QTime(10, 0)));
    const QString shown = got.proposals.isEmpty()
        ? got.message : got.proposals.first().value(QStringLiteral("confirmText")).toString();
    QVERIFY2(got.proposals.size() == proposals, qPrintable(shown));
    if (proposals == 1)
        QCOMPARE(shown, text);
    else if (proposals == 0)
        QVERIFY2(shown.contains(text) && !shown.isEmpty(), qPrintable(shown));
    QVERIFY2(shown.size() <= 41, qPrintable(shown));    // 句尾标点不算，超过 40 字"对吗"会被截掉
}

void TestAssistantVm::toolUpdatesAfterConfirm_data()
{
    memorySentByRole_data();
}

// 模型听懂 → App 念出来核对 → 老人说"对"才改，而且只改一次
void TestAssistantVm::toolUpdatesAfterConfirm()
{
    QFETCH(bool, ollama);
    freshAt(10);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("11:00"));
    FakeModel model;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm, ollama));
    const auto restore = qScopeGuard([&] { vm.setProvider(0); });
    QSignalSpy proposed(&vm, &AssistantVM::planProposed);
    QSignalSpy confirmed(&vm, &AssistantVM::planConfirmed);
    QSignalSpy failed(&vm, &AssistantVM::failed);

    model.willCall("update_plan_time", { { "keyword", "降压药" }, { "new_time", "12:00" } });
    vm.ask(QStringLiteral("降压药改到中午十二点"));
    QTRY_COMPARE(proposed.count(), 1);
    QCOMPARE(failed.count(), 0);                 // content 是空的也不算出错
    QVERIFY(vm.confirmPending() && !vm.busy());
    QCOMPARE(timesOfPlan(QStringLiteral("吃降压药")), QStringList { QStringLiteral("11:00") }); // 还没同意
    vm.ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(timesOfPlan(QStringLiteral("吃降压药")), QStringList { QStringLiteral("12:00") });
    vm.confirmPlan();
    QCOMPARE(confirmed.count(), 1);

    // 带了工具；老人现有的提醒没有随请求发出去，确认语也不进记忆
    QCOMPARE(model.requests.size(), 1);
    QCOMPARE(model.requests.first().value(QStringLiteral("tools")).toArray().size(), 3);
    QVERIFY(!QJsonDocument(model.requests.first()).toJson().contains("11:00"));
    QVERIFY(vm.memory().isEmpty());

    // 说"不对"就不改
    model.willCall("update_plan_time", { { "keyword", "降压药" }, { "new_time", "13:00" } });
    vm.ask(QStringLiteral("降压药改到下午一点"));
    QTRY_COMPARE(proposed.count(), 2);
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);
    vm.ask(QStringLiteral("不对"));
    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(cancelled.first().first().toString(), QStringLiteral("好的，那就不改了"));
    QCOMPARE(timesOfPlan(QStringLiteral("吃降压药")), QStringList { QStringLiteral("12:00") });
}

void TestAssistantVm::toolCreatesAndDeletes()
{
    freshAt(10);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("11:00"));
    FakeModel model;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm));
    QSignalSpy proposed(&vm, &AssistantVM::planProposed);
    QSignalSpy confirmed(&vm, &AssistantVM::planConfirmed);

    model.willCall("create_plan", { { "title", "量血压" }, { "time", "15:00" }, { "repeat", "weekly" },
                                    { "weekdays", QJsonArray { 1, 4 } } });
    vm.ask(QStringLiteral("往后周一周四下午三点我得量血压，你喊着我点"));
    QTRY_COMPARE(proposed.count(), 1);
    vm.ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(timesOfPlan(QStringLiteral("量血压")), QStringList { QStringLiteral("15:00") });
    QCOMPARE(AppCore::instance()->occurrencesToday().size(),
             QDate::currentDate().dayOfWeek() == 1 || QDate::currentDate().dayOfWeek() == 4 ? 2 : 1);

    // "把……的提醒取消"：配了大模型就交给它，不再说"我还不会"
    model.willCall("delete_plan", { { "keyword", "降压药" } });
    vm.ask(QStringLiteral("把降压药的提醒取消"));
    QTRY_COMPARE(proposed.count(), 2);
    QCOMPARE(AppCore::instance()->plans().size(), 2);

    // 问和答之间，家人在手机上改了这一条：不能照旧的删
    const auto plans = AppCore::instance()->plans();
    for (const QVariant &entry : plans) {
        if (entry.toMap().value(QStringLiteral("title")) == QStringLiteral("吃降压药"))
            QVERIFY(AppCore::instance()->updatePlan(entry.toMap().value(QStringLiteral("planId")).toLongLong(),
                                                    { { QStringLiteral("rule"), dailyAt({ QStringLiteral("12:00") }) } }));
    }
    vm.ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(AppCore::instance()->plans().size(), 2);

    model.willCall("delete_plan", { { "keyword", "降压药" } });
    vm.ask(QStringLiteral("把降压药的提醒取消"));
    QTRY_COMPARE(proposed.count(), 3);
    vm.ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 2);
    QCOMPARE(AppCore::instance()->plans().size(), 1);
}

void TestAssistantVm::toolDoses_data()
{
    QTest::addColumn<QString>("said");
    QTest::addColumn<QString>("dose");
    QTest::addColumn<bool>("ok");
    const auto row = [](const char *said, const char *dose, bool ok) {
        QTest::addRow("%s / %s", said, dose) << QString::fromUtf8(said) << QString::fromUtf8(dose) << ok;
    };
    row("吃一片", "1片", true);
    row("吃一片半", "1.5片", true);
    row("吃一点五片", "1.5片", true);
    row("早上八点三片", "三片", true);
    row("下午两点两片", "2片", true);
    row("喝十五毫升", "15ml", true);
    row("吃半片", "0.5片", true);
    row("吃两颗", "2粒", true);
    row("吃三分之一片", "三分之一片", true);
    row("吃一片半", "一片", false);
    row("吃三分之一片", "1片", false);
    row("吃一点五片", "5片", false);
    row("吃十一片", "一片", false);
    row("吃五百毫克阿莫西林", "500毫克", true);
    row("喝二百五十毫升牛奶", "250毫升", true);
    row("喝杯水", "1杯", true);
    row("吃片降压药", "一片", true);
    row("吃五百毫克", "5毫克", false);
    row("吃一片", "1粒", false);
    row("吃降压药", "适量", false);
}

// 剂量按数和单位比，写法不同没关系；老人没说过的数一律不设
void TestAssistantVm::toolDoses()
{
    QFETCH(QString, said);
    QFETCH(QString, dose);
    QFETCH(bool, ok);
    const QJsonObject call { { "name", "create_plan" },
                             { "arguments", QJsonObject { { "title", "吃药" }, { "time", "08:00" },
                                                          { "repeat", "daily" }, { "dose", dose } } } };
    const auto got = PlanTools::check({ call }, {}, said, said, QDateTime(QDate(2026, 12, 24), QTime(10, 0)));
    QCOMPARE(got.proposals.size(), ok ? 1 : 0);
}

// 一天两次的药，中午那次吃过了：去掉或改动一次，另一次的进度不能跟着错位
void TestAssistantVm::toolKeepsTodayProgress()
{
    AppCore *core = AppCore::instance();
    const auto stateAt = [&](int hour) {
        for (const QVariant &entry : core->occurrencesToday()) {
            const QVariantMap occ = entry.toMap();
            if (QDateTime::fromMSecsSinceEpoch(occ.value(QStringLiteral("dueTs")).toLongLong()).time().hour() == hour)
                return occ.value(QStringLiteral("state")).toString();
        }
        return QString();
    };
    const auto start = [&] {
        freshAt(13);
        QVERIFY(core->createPlan({ { QStringLiteral("title"), QStringLiteral("钙片") },
            { QStringLiteral("rule"), dailyAt({ QStringLiteral("12:00"), QStringLiteral("20:00") }) } }) > 0);
        QVERIFY(core->confirm(core->occurrencesToday().first().toMap().value(QStringLiteral("occurrenceId")).toLongLong()));
        QCOMPARE(stateAt(12), QStringLiteral("confirmed"));
        QCOMPARE(stateAt(20), QStringLiteral("pending"));
    };
    AssistantVM vm;
    const auto act = [&](const char *name, const QJsonObject &args) {
        vm.handleTools({ QJsonObject { { "name", name }, { "arguments", args } } });
        QVERIFY(vm.confirmPending());
        vm.ask(QStringLiteral("对"));
    };
    start();
    act("delete_plan", { { "keyword", "钙片" }, { "time", "12:00" } });
    QCOMPARE(core->occurrencesToday().size(), 1);
    QCOMPARE(stateAt(20), QStringLiteral("pending"));      // 晚上照样会响

    start();
    act("update_plan_time", { { "keyword", "钙片" }, { "old_time", "20:00" }, { "new_time", "08:00" } });
    QCOMPARE(stateAt(12), QStringLiteral("confirmed"));    // 吃过的不会再叫一遍
    QVERIFY(stateAt(8) != QStringLiteral("confirmed"));

    start();
    act("update_plan_time", { { "keyword", "钙片" }, { "old_time", "12:00" }, { "new_time", "21:00" } });
    QCOMPARE(stateAt(20), QStringLiteral("pending"));

    // 管理页把两次改成一次（21:00）：早上吃过的不能算成晚上吃过
    start();
    const qint64 planId = core->plans().first().toMap().value(QStringLiteral("planId")).toLongLong();
    QVERIFY(core->updatePlan(planId, { { QStringLiteral("rule"), dailyAt({ QStringLiteral("21:00") }) } }));
    QCOMPARE(stateAt(21), QStringLiteral("pending"));

    // 云端还留着改之前的那一次（编号一样，12:00 已完成 / 已错过）：不能盖到 21:00 头上，
    // 家人之后又改了备注（计划整个换成云端的）也一样
    const QVariantMap occ = core->occurrencesToday().first().toMap();
    const auto stale = [&] {
        core->applyServerOccurrences({ QVariantMap {
            { QStringLiteral("occurrenceId"), occ.value(QStringLiteral("occurrenceId")) },
            { QStringLiteral("dueTs"), occ.value(QStringLiteral("dueTs")).toLongLong() - 9 * 3600 * 1000 },
            { QStringLiteral("state"), QStringLiteral("missed") } } });
        return stateAt(21);
    };
    QCOMPARE(stale(), QStringLiteral("pending"));
    QVariantMap server = core->plans().first().toMap();
    core->markPlanSynced(planId, server.value(QStringLiteral("syncRev")).toLongLong(), 9);
    for (const auto *key : { "syncRev", "syncedRev", "syncedVersion", "localOnly" })
        server.remove(QString::fromLatin1(key));
    server[QStringLiteral("version")] = 10;
    server[QStringLiteral("note")] = QStringLiteral("饭后");
    core->applyServerPlans({ server });
    QCOMPARE(stale(), QStringLiteral("pending"));

    // 暂停期过后把提醒改到今天晚些时候：要响
    freshAt(8);
    addDaily(QStringLiteral("量血压"), QStringLiteral("08:30"));
    QVERIFY(core->pauseUntil(todayAt(10)));
    core->setClockForTests(todayAt(10, 5));
    core->tickForTests();
    act("update_plan_time", { { "keyword", "量血压" }, { "new_time", "11:00" } });
    QVERIFY(!core->occurrencesToday().first().toMap().value(QStringLiteral("paused")).toBool());
}

void TestAssistantVm::toolChoiceNotHijacked_data()
{
    QTest::addColumn<QString>("next");
    for (const char *t : { "降压药吃过了", "早上的药吃了", "早上七点叫我吃钙片", "我刚喝了杯水" })
        QTest::newRow(t) << QString::fromUtf8(t);
}

// 问了"是哪一条"之后说的是另一件事：不能变成删提醒；没人回答时过一会儿就作废
void TestAssistantVm::toolChoiceNotHijacked()
{
    QFETCH(QString, next);
    freshAt(10);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("10:30"));
    addDaily(QStringLiteral("吃胃药"), QStringLiteral("20:00"));
    AssistantVM vm;
    const QJsonArray calls { QJsonObject { { "name", "delete_plan" }, { "arguments", QJsonObject { { "keyword", "药" } } } } };
    vm.handleTools(calls);
    QCOMPARE(vm.m_planChoices.size(), 2);
    vm.ask(next);
    QVERIFY(vm.m_planChoices.isEmpty());
    QVERIFY(vm.pendingPlan().value(QStringLiteral("action")).toString() != QStringLiteral("delete_plan"));
    vm.cancelPlan();

    vm.handleTools(calls);
    QVERIFY(vm.m_choiceTimer->isActive());
    QVERIFY(vm.proposePlan(QStringLiteral("早上八点那个提醒")).isEmpty()); // 打字的也要先当回答
    vm.m_choiceTimer->start(1);
    QTRY_VERIFY(vm.m_planChoices.isEmpty());
}

// 正在补一条新提醒时说到改、删：分清是放弃这条、在回答，还是说别的提醒
void TestAssistantVm::draftVersusManage()
{
    freshAt(6);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("11:00"));
    FakeModel model;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm));
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);
    QSignalSpy proposed(&vm, &AssistantVM::planProposed);
    const auto draft = [&] {
        vm.ask(QStringLiteral("八点提醒我量血压"));
        QVERIFY(vm.draftPending());
    };
    draft();
    vm.ask(QStringLiteral("不用提醒我了"));
    QCOMPARE(cancelled.count(), 1);
    QVERIFY(!vm.draftPending());

    draft();
    vm.ask(QStringLiteral("改成早上八点提醒我"));
    QCOMPARE(proposed.count(), 1);
    QVERIFY(proposed.last().first().toString().contains(QStringLiteral("量血压")));
    vm.cancelPlan();
    QCOMPARE(model.requests.size(), 0);

    draft();
    model.willCall("delete_plan", { { "keyword", "降压药" } });
    vm.ask(QStringLiteral("把降压药的提醒取消"));
    QTRY_COMPARE(proposed.count(), 2);
    QVERIFY(proposed.last().first().toString().contains(QStringLiteral("要删掉")));

    // 大模型还没回，人已经道别：迟到的动作不再追着问
    vm.cancelPlan();
    model.hold = true;
    model.willCall("delete_plan", { { "keyword", "降压药" } });
    vm.ask(QStringLiteral("把降压药的提醒取消"));
    QTRY_COMPARE(model.requests.size(), 2);
    vm.ask(QStringLiteral("不聊了"));
    model.release();
    QTRY_VERIFY(!vm.busy());
    QCOMPARE(proposed.count(), 2);
}

// 工具调用写成了文字、偶尔一次没写对、用 500 拒绝：都不能让聊天坏掉
void TestAssistantVm::toolTextAndFlakyErrors()
{
    freshAt(10);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("11:00"));
    FakeModel model;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm));
    QSignalSpy proposed(&vm, &AssistantVM::planProposed);
    QSignalSpy reply(&vm, &AssistantVM::replyReady);
    QSignalSpy failed(&vm, &AssistantVM::failed);
    model.replies << QJsonObject { { "content", R"(<tool_call>{"name":"delete_plan","arguments":{"keyword":"降压药"}}</tool_call>)" } };
    vm.ask(QStringLiteral("降压药以后别响了"));
    QTRY_COMPARE(proposed.count(), 1);
    vm.cancelPlan();
    model.replies << QJsonObject { { "content", R"({"name":"rm","arguments":{}})" } };
    vm.ask(QStringLiteral("给我讲个故事"));
    QTRY_COMPARE(failed.count(), 1);             // 看不懂的代码不能念出来
    QCOMPARE(reply.count(), 0);

    model.rejectTools = true;
    model.rejectWith = "Failed to call a function. Please adjust your prompt.";
    vm.ask(QStringLiteral("给我讲个故事"));
    QTRY_COMPARE(reply.count(), 1);
    model.rejectTools = false;
    vm.ask(QStringLiteral("再讲一个"));
    QTRY_COMPARE(reply.count(), 2);
    QVERIFY(model.requests.last().contains(QStringLiteral("tools")));   // 只是那一次没写对，还能用

    model.rejectTools = true;
    model.rejectStatus = "500 Internal Server Error";
    model.rejectWith = "tools param requires --jinja flag";
    vm.ask(QStringLiteral("再讲一个"));
    QTRY_COMPARE(reply.count(), 3);
    QSignalSpy clarify(&vm, &AssistantVM::planClarify);
    vm.ask(QStringLiteral("把降压药的提醒取消"));                        // 用不了工具：本地说清楚办不了
    QCOMPARE(clarify.count(), 1);
}

void TestAssistantVm::toolAsksWhichOne_data()
{
    QTest::addColumn<QString>("answer");
    QTest::addColumn<QStringList>("times");      // 空 = 没有进入确认
    const QStringList morning { QStringLiteral("09:00"), QStringLiteral("20:00") };
    const QStringList evening { QStringLiteral("07:00"), QStringLiteral("09:00") };
    for (const char *t : { "早上的", "早上那个", "七点的", "早上七点那次", "第一个", "7:00的那个", "每天早上七点的",
                           "每天早上的", "早上那一次", "就早上那个", "改早上的", "早上七点那个提醒", "早上的钙片", "早上吃的",
                           "早上吃的那个", "第一个吧", "我说的是早上的", "把早上的改了", "早上那个不要了" })
        QTest::newRow(t) << QString::fromUtf8(t) << morning;
    for (const char *t : { "晚上的", "是晚上那次", "八点的", "晚上八点的那个吧", "第二个", "每天晚上20点的", "就是晚上那一条" })
        QTest::newRow(t) << QString::fromUtf8(t) << evening;
    for (const char *t : { "算了", "第三个", "今天天气怎么样" })
        QTest::newRow(t) << QString::fromUtf8(t) << QStringList();
}

// 一天两次，没说改哪次：先问，用回答来挑，再确认
void TestAssistantVm::toolAsksWhichOne()
{
    QFETCH(QString, answer);
    QFETCH(QStringList, times);
    freshAt(6);
    QVERIFY(AppCore::instance()->createPlan({ { QStringLiteral("title"), QStringLiteral("钙片") },
        { QStringLiteral("rule"), dailyAt({ QStringLiteral("07:00"), QStringLiteral("20:00") }) } }) > 0);
    FakeModel model;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm));
    QSignalSpy clarify(&vm, &AssistantVM::planClarify);
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);
    model.willCall("update_plan_time", { { "keyword", "钙片" }, { "new_time", "09:00" } });
    vm.ask(QStringLiteral("钙片改到九点"));
    QTRY_COMPARE(clarify.count(), 1);
    QCOMPARE(clarify.first().first().toString(), QStringLiteral("您说的是每天早上7点的，还是每天晚上20点的？"));
    QVERIFY(!vm.confirmPending());

    vm.ask(answer);
    QCOMPARE(vm.confirmPending(), !times.isEmpty());
    if (times.isEmpty()) {
        QCOMPARE(cancelled.count(), answer == QStringLiteral("算了") ? 1 : 0);
        QVERIFY(vm.m_planChoices.isEmpty());     // 只管下一句
        return;
    }
    vm.ask(QStringLiteral("对"));
    QCOMPARE(timesOfPlan(QStringLiteral("钙片")), times);
}

void TestAssistantVm::toolNeverActsAlone_data()
{
    QTest::addColumn<QByteArray>("message");
    QTest::newRow("一次两件") << QByteArray(R"({"tool_calls":[
        {"function":{"name":"delete_plan","arguments":"{\"keyword\":\"降压药\"}"}},
        {"function":{"name":"delete_plan","arguments":"{\"keyword\":\"钙片\"}"}}]})");
    QTest::newRow("参数不是 JSON") << QByteArray(R"({"tool_calls":[{"function":{"name":"delete_plan","arguments":"降压药"}}]})");
    QTest::newRow("没有参数") << QByteArray(R"({"tool_calls":[{"function":{"name":"delete_plan"}}]})");
    QTest::newRow("空的一项") << QByteArray(R"({"tool_calls":[{}]})");
    QTest::newRow("乱编动作") << QByteArray(R"({"content":"好的","tool_calls":[{"function":{"name":"sos","arguments":"{}"}}]})");
}

// 模型乱来时：不改数据、不进确认、不停在"忙"，还要有句话回给老人
void TestAssistantVm::toolNeverActsAlone()
{
    QFETCH(QByteArray, message);
    freshAt(10);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("11:00"));
    const QVariantList before = AppCore::instance()->plans();
    FakeModel model;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm));
    QSignalSpy clarify(&vm, &AssistantVM::planClarify);
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);
    model.replies << QJsonDocument::fromJson(message).object();
    QVERIFY(!model.replies.first().isEmpty());
    vm.ask(QStringLiteral("降压药别弄了"));
    QTRY_COMPARE(clarify.count() + cancelled.count(), 1);
    QVERIFY(!vm.confirmPending() && !vm.busy());
    QCOMPARE(AppCore::instance()->plans(), before);
}

// 等大模型时进了呼救，或已经在问别的事：迟到的动作不能插进来
void TestAssistantVm::toolIgnoredWhenStale()
{
    freshAt(10);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("11:00"));
    FakeModel model;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm));
    QSignalSpy proposed(&vm, &AssistantVM::planProposed);
    const auto askAndHold = [&] {
        const qsizetype sent = model.requests.size();
        model.hold = true;
        model.willCall("delete_plan", { { "keyword", "降压药" } });
        vm.ask(QStringLiteral("把降压药的提醒取消"));
        QTRY_COMPARE(model.requests.size(), sent + 1);
    };
    askAndHold();
    vm.endCrisisForSos();                        // 按了呼救键
    model.release();
    QTRY_VERIFY(!vm.busy());
    QCOMPARE(proposed.count(), 0);

    askAndHold();
    vm.ask(QStringLiteral("我胸口疼"));
    model.release();
    QTRY_VERIFY(!vm.busy());
    QCOMPARE(proposed.count(), 0);
    QVERIFY(vm.crisisPending());
    vm.cancelCrisis();

    askAndHold();
    vm.ask(QStringLiteral("我刚喝了杯水"));      // 正在问"给您记上1杯水，对吗"
    QCOMPARE(proposed.count(), 1);
    model.release();
    QTRY_VERIFY(!vm.busy());
    QCOMPARE(proposed.count(), 1);
    vm.ask(QStringLiteral("对"));
    QCOMPARE(AppCore::instance()->waterCups(), 1);
    QCOMPARE(AppCore::instance()->plans().size(), 1);
}

void TestAssistantVm::toolConfirmWords_data()
{
    QTest::addColumn<bool>("remove");
    QTest::addColumn<QString>("answer");
    QTest::addColumn<bool>("done");
    const auto row = [](bool remove, const char *answer, bool done) {
        QTest::addRow("%s %s", remove ? "删" : "改", answer) << remove << QString::fromUtf8(answer) << done;
    };
    for (const char *t : { "对", "删了吧", "对，删掉", "不用提醒了", "好的，删了", "对，不要了", "把它删了", "对，没错", "没问题" })
        row(true, t, true);
    for (const char *t : { "别删", "不删", "不对", "不要删掉", "取消", "改了吧" })
        row(true, t, false);
    for (const char *t : { "对", "改吧", "对，改", "好，改了吧", "可以改", "改过来吧", "对，改到十二点", "对，改到中午十二点" })
        row(false, t, true);
    for (const char *t : { "别改", "不改了", "改成十点", "删了吧", "不用提醒了", "对，改到十点", "对，改到十二点半", "对，不要了" })
        row(false, t, false);
}

void TestAssistantVm::toolConfirmWords()
{
    QFETCH(bool, remove);
    QFETCH(QString, answer);
    QFETCH(bool, done);
    freshAt(10);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("11:00"));
    AssistantVM vm;
    QSignalSpy confirmed(&vm, &AssistantVM::planConfirmed);
    vm.handleTools({ QJsonObject { { "name", remove ? "delete_plan" : "update_plan_time" },
                                   { "arguments", QJsonObject { { "keyword", "降压药" }, { "new_time", "12:00" } } } } });
    QVERIFY(vm.confirmPending());
    vm.ask(answer);
    QCOMPARE(confirmed.count(), done ? 1 : 0);
    QCOMPARE(AppCore::instance()->plans().size(), done && remove ? 0 : 1);
}

// 模型不支持工具：去掉重发，照常聊天；之后不再试，换了设置再试
void TestAssistantVm::toolsUnsupportedFallsBack()
{
    freshAt(10);
    FakeModel model;
    model.rejectTools = true;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm));
    QSignalSpy reply(&vm, &AssistantVM::replyReady);
    QSignalSpy failed(&vm, &AssistantVM::failed);
    vm.ask(QStringLiteral("给我讲个故事"));
    QTRY_COMPARE(reply.count(), 1);
    vm.ask(QStringLiteral("再讲一个"));
    QTRY_COMPARE(reply.count(), 2);
    QCOMPARE(failed.count(), 0);
    QCOMPARE(model.requests.size(), 3);
    const auto prompt = [&](int i) {
        return model.requests.at(i).value(QStringLiteral("messages")).toArray().first().toObject()
            .value(QStringLiteral("content")).toString();
    };
    QVERIFY(model.requests.at(0).contains(QStringLiteral("tools")) && prompt(0).contains(QStringLiteral("工具")));
    for (int i : { 1, 2 }) // 没有工具就别提工具，否则它会嘴上说"已经帮您办了"
        QVERIFY(!model.requests.at(i).contains(QStringLiteral("tools")) && !prompt(i).contains(QStringLiteral("工具")));
    QVERIFY(model.use(vm));
    vm.ask(QStringLiteral("再讲一个"));
    QTRY_COMPARE(reply.count(), 3);
    QCOMPARE(model.requests.size(), 5);
}

// 没有真的办，嘴上却说办好了：不能照念
void TestAssistantVm::falseClaimCorrected()
{
    freshAt(10);
    FakeModel model;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm));
    QSignalSpy reply(&vm, &AssistantVM::replyReady);
    int n = 0;
    for (const char *t : { "好的，已经给您设好提醒了。", "提醒帮您改好了", "降压药的闹钟已取消了，您放心", "好的，提醒设好了。",
                           "好的，降压药的提醒取消了。", "降压药的提醒改到九点了", "已为您设置每天早上8点的吃药提醒。", "提醒已设置完成。",
                           "提醒已经给您设好啦", "已经帮您把降压药的提醒改到九点了，对吗？", "好的，设好了。",
                           "好的，明天早上八点准时提醒您去医院。" }) {
        model.replies << QJsonObject { { "content", t } };
        vm.ask(QStringLiteral("往后早点喊我起来"));
        ++n;
        QTRY_COMPARE(reply.count(), n);
        QVERIFY2(reply.last().at(1).toString().contains(QStringLiteral("还没办成")), t);
        QVERIFY(vm.memory().isEmpty());
    }
    for (const char *t : { "您想几点提醒呢？", "提醒已经设好了吗？", "要改提醒请到「提醒」页", "今天都过去大半了",
                           "您都记得按提醒吃药了，真棒", "医生给您加了药，要不要设个提醒",
                           "我不能帮您删提醒了，请到提醒页改", "提醒还没设好呢" }) {
        model.replies << QJsonObject { { "content", t } };
        vm.ask(QStringLiteral("往后早点喊我起来"));
        ++n;
        QTRY_COMPARE(reply.count(), n);
        QCOMPARE(reply.last().at(1).toString(), QString::fromUtf8(t));
    }
}

// 先问几点、再答时间：第二句里没有"提醒"，说"设好了"一样是假的
void TestAssistantVm::falseClaimAcrossTurns()
{
    freshAt(10);
    FakeModel model;
    QVERIFY(model.start());
    AssistantVM vm;
    QVERIFY(model.use(vm));
    QSignalSpy reply(&vm, &AssistantVM::replyReady);
    const auto say = [&](const char *question, const char *answer) {
        const qsizetype n = reply.count() + 1;
        model.replies << QJsonObject { { "content", answer } };
        vm.ask(QString::fromUtf8(question));
        [&] { QTRY_COMPARE(reply.count(), n); }();
        return reply.last().at(1).toString();
    };
    QCOMPARE(say("你以后叫我老张", "好的，以后我会叫您老张。"), QStringLiteral("好的，以后我会叫您老张。"));
    QCOMPARE(say("提醒我吃药", "好的，您想几点吃呢？"), QStringLiteral("好的，您想几点吃呢？"));
    QVERIFY(say("晚上九点", "好的，已经设好了，晚上九点准时提醒您吃药。").contains(QStringLiteral("还没办成")));
}

// 没配大模型：改和删还是在本地说清楚办不了，不发请求
void TestAssistantVm::manageStaysLocalWithoutModel()
{
    freshAt(10);
    QSettings().clear();
    AssistantVM vm;
    QVERIFY(!vm.configured());
    QSignalSpy clarify(&vm, &AssistantVM::planClarify);
    vm.ask(QStringLiteral("把降压药的提醒取消"));
    QCOMPARE(clarify.count(), 1);
    QVERIFY(clarify.first().first().toString().contains(QStringLiteral("页里改")));
    QCOMPARE(vm.sentRequestCount(), 0);
}

// 道别在本地答，不发大模型；先发 chatEnded，语音那边念完就不再接着听
void TestAssistantVm::goodbyeEndsChat()
{
    freshAt(10);
    AssistantVM vm;
    QStringList order;
    connect(&vm, &AssistantVM::chatEnded, &vm, [&] { order << QStringLiteral("ended"); });
    connect(&vm, &AssistantVM::replyReady, &vm, [&] { order << QStringLiteral("reply"); });
    connect(&vm, &AssistantVM::planCancelled, &vm, [&] { order << QStringLiteral("cancelled"); });
    connect(&vm, &AssistantVM::planConfirmed, &vm, [&] { order << QStringLiteral("confirmed"); });

    vm.ask(QStringLiteral("好了，不聊了"));
    QCOMPARE(order, QStringList({ QStringLiteral("ended"), QStringLiteral("reply") }));
    QCOMPARE(vm.sentRequestCount(), 0);
    QVERIFY(vm.memory().isEmpty());

    // 等确认时说"不用了"是在拒绝这条，不是道别
    order.clear();
    vm.ask(QStringLiteral("我刚喝了杯水"));
    vm.ask(QStringLiteral("不用了"));
    QCOMPARE(order, QStringList({ QStringLiteral("cancelled") }));

    // 问到一半说不聊了：这件事不办，不重问，也不能当成提醒的名字
    for (const char *said : { "我刚喝了杯水", "明天早上八点提醒我", "每天八点提醒我喝水" }) {
        order.clear();
        vm.ask(QString::fromUtf8(said));
        QVERIFY2(vm.confirmPending() || vm.draftPending(), said);
        vm.ask(QStringLiteral("不聊了"));
        QCOMPARE(order, QStringList({ QStringLiteral("ended"), QStringLiteral("cancelled") }));
        QVERIFY2(!vm.confirmPending() && !vm.draftPending(), said);
    }

    // 要睡了：记完就不再接着听
    order.clear();
    vm.ask(QStringLiteral("我要睡了"));
    vm.ask(QStringLiteral("对"));
    QCOMPARE(order, QStringList({ QStringLiteral("ended"), QStringLiteral("confirmed") }));
}

void TestAssistantVm::todayAnsweredLocally()
{
    freshAt(10);
    AssistantVM vm;
    QSignalSpy reply(&vm, &AssistantVM::replyReady);
    const auto answer = [&] {
        reply.clear();
        vm.ask(QStringLiteral("我今天还要干啥"));
        return reply.count() == 1 ? reply.at(0).at(1).toString() : QString();
    };
    QVERIFY(answer().contains(QStringLiteral("没有安排")));

    addDaily(QStringLiteral("吃降压药"), QStringLiteral("11:00"));
    QCOMPARE(answer(), QStringLiteral("今天还有1件事：早上11点吃降压药。"));
    addDaily(QStringLiteral("测血压"), QStringLiteral("18:00"));
    addDaily(QStringLiteral("喝牛奶"), QStringLiteral("20:30"));
    const QString three = answer();
    QVERIFY(three.startsWith(QStringLiteral("今天还有3件事：早上11点吃降压药，晚上18点测血压")));
    QVERIFY2(three.size() <= 40, qPrintable(three)); // 播报超过 40 字会被截断

    for (const QVariant &occ : AppCore::instance()->occurrencesToday())
        QVERIFY(AppCore::instance()->confirm(occ.toMap().value(QStringLiteral("occurrenceId")).toLongLong()));
    QVERIFY(answer().contains(QStringLiteral("都做完了")));
    QCOMPARE(vm.sentRequestCount(), 0);
    QVERIFY(!vm.confirmPending()); // 只是查，不用确认
}

void TestAssistantVm::waterNeedsConfirm()
{
    freshAt(10);
    AppCore *core = AppCore::instance();
    AssistantVM vm;
    QSignalSpy proposed(&vm, &AssistantVM::planProposed);
    QSignalSpy confirmed(&vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);

    vm.ask(QStringLiteral("我刚喝了两杯水"));
    QCOMPARE(proposed.count(), 1);
    QVERIFY(vm.confirmPending());
    QCOMPARE(core->waterCups(), 0);        // 确认前不记
    vm.ask(QStringLiteral("对"));
    QCOMPARE(core->waterCups(), 2);
    QCOMPARE(core->records().size(), 2);   // 一杯一条
    vm.confirmPlan();                      // 连点不重复记
    QCOMPARE(core->waterCups(), 2);
    QCOMPARE(confirmed.count(), 1);

    vm.ask(QStringLiteral("我喝了杯水"));
    vm.ask(QStringLiteral("不对"));
    QCOMPARE(core->waterCups(), 2);
    QCOMPARE(cancelled.count(), 1);
    QVERIFY(cancelled.at(0).at(0).toString().contains(QStringLiteral("不记")));

    vm.ask(QStringLiteral("我喝了杯水"));
    vm.onConfirmTimeout();
    QCOMPARE(core->waterCups(), 2);
    QCOMPARE(core->plans().size(), 0);     // 不会走到建计划
    QCOMPARE(vm.sentRequestCount(), 0);
}

void TestAssistantVm::waterStopsAtGoal()
{
    freshAt(10);
    AppCore *core = AppCore::instance();
    AssistantVM vm;
    QSignalSpy reply(&vm, &AssistantVM::replyReady);
    for (int i = 0; i < core->waterGoal() - 1; ++i)
        core->addRecord(QStringLiteral("water"), 1, QStringLiteral("杯"));
    vm.ask(QStringLiteral("我刚喝了三杯水"));
    QVERIFY(vm.pendingPlan().value(QStringLiteral("confirmText")).toString().contains(QStringLiteral("记1杯")));
    vm.ask(QStringLiteral("对"));
    QCOMPARE(core->waterCups(), core->waterGoal()); // 说的 = 存的
    vm.ask(QStringLiteral("我喝了杯水"));
    QVERIFY(!vm.confirmPending());
    QCOMPARE(reply.count(), 1);
    QCOMPARE(core->waterCups(), core->waterGoal());
}

void TestAssistantVm::sleepAndActivityRecorded()
{
    freshAt(10);
    AppCore *core = AppCore::instance();
    AssistantVM vm;
    vm.ask(QStringLiteral("我要睡了"));
    vm.ask(QStringLiteral("对"));
    QCOMPARE(core->sleepStartText(), QStringLiteral("10:00"));
    core->setClockForTests(todayAt(11, 30));
    vm.ask(QStringLiteral("我睡醒了"));
    vm.ask(QStringLiteral("对"));
    QCOMPARE(core->sleepMinutes(), 90);
    vm.ask(QStringLiteral("我散了半个小时步"));
    QCOMPARE(core->activityMinutes(), 0);
    vm.ask(QStringLiteral("对"));
    QCOMPARE(core->activityMinutes(), 30);
}

void TestAssistantVm::doneNeedsConfirm()
{
    freshAt(8, 5);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("08:00"));
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("20:00"));
    AssistantVM vm;
    QSignalSpy confirmed(&vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);

    vm.ask(QStringLiteral("药我吃过了"));
    QVERIFY(vm.pendingPlan().value(QStringLiteral("confirmText")).toString()
                .contains(QStringLiteral("早上8点吃降压药")));
    QVERIFY(stateOf(QStringLiteral("吃降压药")) != QStringLiteral("confirmed"));
    vm.ask(QStringLiteral("对"));
    QCOMPARE(stateOf(QStringLiteral("吃降压药")), QStringLiteral("confirmed"));
    QVERIFY(stateOf(QStringLiteral("吃降压药"), 1) != QStringLiteral("confirmed")); // 晚上那条不动
    QCOMPARE(confirmed.count(), 1);

    // 同一条不重复确认。
    QSignalSpy reply(&vm, &AssistantVM::replyReady);
    vm.ask(QStringLiteral("药我吃过了"));
    QVERIFY(!vm.confirmPending());
    QVERIFY(reply.at(0).at(1).toString().contains(QStringLiteral("已经记过")));
    vm.ask(QStringLiteral("晚上的药吃过了"));
    QVERIFY(!vm.confirmPending());
    QVERIFY(reply.at(1).at(1).toString().contains(QStringLiteral("还没到时间")));

    // 等确认时在首页点掉了：如实说没再记。
    AppCore::instance()->setClockForTests(todayAt(20, 5));
    vm.ask(QStringLiteral("晚上的药吃过了"));
    QVERIFY(vm.confirmPending());
    QVERIFY(AppCore::instance()->confirm(
        vm.pendingPlan().value(QStringLiteral("occurrenceId")).toLongLong()));
    vm.ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(vm.sentRequestCount(), 0);
}

void TestAssistantVm::doneAsksWhichOne()
{
    for (const QString &answer : { QStringLiteral("钙片"), QStringLiteral("是钙片"),
                                   QStringLiteral("钙片吃过了"), QStringLiteral("第二个") }) {
        freshAt(8, 30);
        addDaily(QStringLiteral("吃降压药"), QStringLiteral("08:00"));
        addDaily(QStringLiteral("吃钙片"), QStringLiteral("08:10"));
        AssistantVM vm;
        QSignalSpy clarify(&vm, &AssistantVM::planClarify);
        vm.ask(QStringLiteral("药吃过了"));
        QCOMPARE(clarify.count(), 1);
        QVERIFY(!vm.confirmPending());       // 不猜
        vm.ask(answer);
        QVERIFY2(vm.confirmPending(), qPrintable(answer));
        vm.ask(QStringLiteral("对"));
        QCOMPARE(stateOf(QStringLiteral("吃钙片")), QStringLiteral("confirmed"));
        QVERIFY(stateOf(QStringLiteral("吃降压药")) != QStringLiteral("confirmed"));
    }

    // "都吃了"：一次只记一条，再问一遍；答别的就放下。
    freshAt(8, 30);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("08:00"));
    addDaily(QStringLiteral("吃钙片"), QStringLiteral("08:10"));
    AssistantVM vm;
    QSignalSpy clarify(&vm, &AssistantVM::planClarify);
    vm.ask(QStringLiteral("药吃过了"));
    vm.ask(QStringLiteral("都吃了"));
    QCOMPARE(clarify.count(), 2);
    vm.ask(QStringLiteral("我喝了杯水"));
    QCOMPARE(vm.pendingPlan().value(QStringLiteral("action")).toString(), QStringLiteral("water"));
    QVERIFY(vm.m_doneChoices.isEmpty());
}

void TestAssistantVm::doneChoiceAfterExternalConfirm_data()
{
    QTest::addColumn<QString>("answer");
    QTest::addColumn<bool>("chooseSecond");
    QTest::newRow("first") << QStringLiteral("第一条") << false;
    QTest::newRow("second") << QStringLiteral("第二个") << true;
    QTest::newRow("name") << QStringLiteral("降压药") << false;
    QTest::newRow("numeric") << QStringLiteral("第2条") << true;
    QTest::newRow("invalid") << QStringLiteral("第三条") << false;
}

void TestAssistantVm::doneChoiceAfterExternalConfirm()
{
    freshAt(8, 15);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("08:00"));
    addDaily(QStringLiteral("吃钙片"), QStringLiteral("08:10"));
    auto *core = AppCore::instance();
    AssistantVM vm;
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);
    const auto rows = core->occurrencesToday();
    QCOMPARE(rows.size(), 2);
    vm.ask(QStringLiteral("药吃过了"));
    QVERIFY(core->confirm(rows.first().toMap().value("occurrenceId").toLongLong()));
    QFETCH(QString, answer);
    QFETCH(bool, chooseSecond);
    vm.ask(answer);
    QCOMPARE(vm.sentRequestCount(), 0);
    QCOMPARE(vm.confirmPending(), chooseSecond);
    QCOMPARE(cancelled.count(), chooseSecond ? 0 : 1);
    if (chooseSecond)
        QCOMPARE(vm.pendingPlan().value("occurrenceId"), rows.last().toMap().value("occurrenceId"));
    vm.confirmPlan();
    QCOMPARE(stateOf(QStringLiteral("吃钙片")) == QStringLiteral("confirmed"), chooseSecond);
}

void TestAssistantVm::doneChangedBeforeWrite()
{
    freshAt(8, 15);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("08:00"));
    auto *core = AppCore::instance();
    AssistantVM vm;
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);
    vm.ask(QStringLiteral("药吃过了"));
    QVERIFY(vm.confirmPending());
    const auto plan = core->occurrencesToday().first().toMap().value("planId").toLongLong();
    QVERIFY(core->updatePlan(plan, {{"title", "吃钙片"}}));
    vm.ask(QStringLiteral("对"));
    QCOMPARE(cancelled.count(), 1);
    QVERIFY(stateOf(QStringLiteral("吃钙片")) != QStringLiteral("confirmed"));
    QCOMPARE(vm.sentRequestCount(), 0);
}

void TestAssistantVm::doneChoiceAfterEdit()
{
    freshAt(8, 15);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("08:00"));
    addDaily(QStringLiteral("吃钙片"), QStringLiteral("08:10"));
    auto *core = AppCore::instance();
    AssistantVM vm;
    vm.ask(QStringLiteral("药吃过了"));
    const auto plan = core->occurrencesToday().first().toMap().value("planId").toLongLong();
    QVERIFY(core->updatePlan(plan, {{"dose", "两片"}}));
    vm.ask(QStringLiteral("第一条"));
    QVERIFY(!vm.confirmPending());
    QCOMPARE(vm.sentRequestCount(), 0);
}

void TestAssistantVm::doneContextChanges()
{
    freshAt(8, 15);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("08:00"));
    addDaily(QStringLiteral("吃钙片"), QStringLiteral("08:10"));
    AssistantVM vm;
    vm.ask(QStringLiteral("药吃过了"));
    QCOMPARE(vm.m_doneChoices.size(), 2);
    vm.proposePlan(QStringLiteral("明天早上八点提醒我喝水"));
    QVERIFY(vm.confirmPending());
    QVERIFY(vm.m_doneChoices.isEmpty());
    vm.cancelPlan();

    vm.ask(QStringLiteral("药吃过了"));
    vm.ask(QStringLiteral("第一条"));
    QVERIFY(vm.confirmPending());
    auto *core = AppCore::instance();
    core->setDemoMode(true);
    core->setDemoMode(false);
    QVERIFY(!vm.confirmPending());
    vm.confirmPlan();
    QVERIFY(stateOf(QStringLiteral("吃降压药")) != QStringLiteral("confirmed"));
    QCOMPARE(vm.sentRequestCount(), 0);
}

void TestAssistantVm::doneDuringEscalation()
{
    freshAt(8);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("08:00"));
    auto *core = AppCore::instance();
    core->setAutoReminders(true);
    core->tickForTests();
    AssistantVM vm;
    vm.ask(QStringLiteral("药吃过了"));
    QVERIFY(vm.confirmPending());
    QVERIFY(core->escalate(core->activeOccurrenceId()));
    vm.ask(QStringLiteral("对"));
    QCOMPARE(stateOf(QStringLiteral("吃降压药")), QStringLiteral("confirmed"));
}

void TestAssistantVm::doneNotGuessed()
{
    freshAt(13);
    addDaily(QStringLiteral("吃降糖药"), QStringLiteral("12:00"), false); // 错过不能补
    AppCore::instance()->tickForTests();
    QCOMPARE(stateOf(QStringLiteral("吃降糖药")), QStringLiteral("missed"));
    AssistantVM vm;
    QSignalSpy reply(&vm, &AssistantVM::replyReady);
    vm.ask(QStringLiteral("降糖药吃过了"));
    QVERIFY(!vm.confirmPending());
    QVERIFY(reply.at(0).at(1).toString().contains(QStringLiteral("不能再补记")));
    vm.ask(QStringLiteral("感冒药吃过了"));                 // 没有这条提醒
    QVERIFY(reply.at(1).at(1).toString().contains(QStringLiteral("没有这个药")));
    QVERIFY(!vm.confirmPending());
    QVERIFY(!vm.handleLocal(QStringLiteral("我吃过苹果了"))); // 闲聊，交给模型
    QVERIFY(!vm.handleLocal(QStringLiteral("吃过了")));       // 没有正在响的提醒，多半说的是吃饭
}

void TestAssistantVm::localWorksWhileModelBusy()
{
    freshAt(10);
    AssistantVM vm;
    QSignalSpy rejected(&vm, &AssistantVM::commandRejected);
    vm.setBusy(true);
    vm.ask(QStringLiteral("我喝了杯水"));
    QVERIFY(vm.confirmPending());
    QCOMPARE(rejected.count(), 0);
}

void TestAssistantVm::localNotInModelMemory()
{
    freshAt(10);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("11:00"));
    AssistantVM vm;
    vm.ask(QStringLiteral("我今天还要干啥"));
    QVERIFY(vm.memory().isEmpty()); // 药名不随下一句闲聊发给大模型
}

void TestAssistantVm::doneChoiceDroppedByCrisis()
{
    freshAt(8, 30);
    addDaily(QStringLiteral("吃降压药"), QStringLiteral("08:00"));
    addDaily(QStringLiteral("吃钙片"), QStringLiteral("08:10"));
    AssistantVM vm;
    vm.ask(QStringLiteral("药吃过了"));
    vm.ask(QStringLiteral("我胸口疼"));
    QVERIFY(vm.crisisPending());
    QVERIFY(vm.m_doneChoices.isEmpty());
}

void TestAssistantVm::sosDiscardsLocalDialog()
{
    freshAt(8, 15);
    addDaily("吃降压药", "08:00");
    addDaily("吃钙片", "08:10");
    AssistantVM vm;
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);
    vm.ask("药吃过了");
    QCOMPARE(vm.m_doneChoices.size(), 2);
    vm.endCrisisForSos();
    QVERIFY(vm.m_doneChoices.isEmpty());
    vm.proposePlan("每天早上八点提醒我");
    QVERIFY(vm.draftPending());
    vm.endCrisisForSos();
    QVERIFY(!vm.draftPending());
    QVERIFY(!vm.m_draftTimer->isActive());
    vm.ask("钙片吃过了");
    QVERIFY(vm.confirmPending());
    vm.endCrisisForSos();
    QVERIFY(!vm.m_confirmTimer->isActive());
    QVERIFY(vm.pendingPlan().isEmpty());
    vm.confirmPlan();
    QVERIFY(stateOf("吃钙片") != "confirmed");
    QVERIFY(cancelled.isEmpty());
    QCOMPARE(vm.sentRequestCount(), 0);
}

void TestAssistantVm::crisisEndedByVoiceSos()
{
    freshAt(8, 30);
    AssistantVM vm;
    vm.m_crisisTimer->setInterval(20);
    QSignalSpy asked(&vm, &AssistantVM::crisisDetected);
    QSignalSpy confirmed(&vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(&vm, &AssistantVM::crisisCancelled);
    vm.ask(QStringLiteral("我摔倒了"));
    QCOMPARE(asked.count(), 1);
    vm.endCrisisForSos();
    QVERIFY(!vm.crisisPending());
    QTest::qWait(150); // 够原来的"重问 + 自动呼救"跑完两轮
    QCOMPARE(asked.count(), 1);
    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(cancelled.count(), 0); // 不能念"那我先不叫了"
}

void TestAssistantVm::planBySpeech()
{
    freshAt(9);
    AssistantVM vm;
    QSignalSpy proposed(&vm, &AssistantVM::planProposed);
    QSignalSpy clarify(&vm, &AssistantVM::planClarify);
    QSignalSpy confirmed(&vm, &AssistantVM::planConfirmed);

    // 语音识别的结果没有标点
    vm.ask(QStringLiteral("明天早上八点提醒我吃降压药"));
    QCOMPARE(proposed.count(), 1);
    QVERIFY(vm.confirmPending());
    QCOMPARE(AppCore::instance()->plans().size(), 0);   // 确认前不写库
    vm.ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(AppCore::instance()->plans().size(), 1);

    vm.ask(QStringLiteral("每天八点提醒我喝水"));        // 没说早晚：追问，只补这一项
    QCOMPARE(clarify.count(), 1);
    QVERIFY(vm.draftPending());
    vm.ask(QStringLiteral("晚上"));
    QCOMPARE(proposed.count(), 2);
    vm.ask(QStringLiteral("不对"));
    QCOMPARE(AppCore::instance()->plans().size(), 1);
    QCOMPARE(vm.sentRequestCount(), 0);
}

void TestAssistantVm::planBySpeechWhileModelBusy()
{
    freshAt(9);
    AssistantVM vm;
    vm.setBusy(true);
    vm.ask(QStringLiteral("明天早上八点提醒我吃降压药"));
    QVERIFY(vm.confirmPending());
    QCOMPARE(vm.sentRequestCount(), 0);
}

void TestAssistantVm::confirmReaskIsCapped()
{
    freshAt(9);
    AssistantVM vm;
    QSignalSpy proposed(&vm, &AssistantVM::planProposed);
    QSignalSpy cancelled(&vm, &AssistantVM::planCancelled);
    for (int round = 1; round <= 2; ++round) {           // 第二轮：计数要从头算
        vm.ask(QStringLiteral("明天早上八点提醒我吃降压药"));
        vm.ask(QStringLiteral("欢迎收看新闻联播"));
        vm.ask(QStringLiteral("欢迎收看新闻联播"));
        QVERIFY(vm.confirmPending());
        QCOMPARE(proposed.count(), 3 * round);
        vm.ask(QStringLiteral("欢迎收看新闻联播"));
        QVERIFY(!vm.confirmPending());
        QCOMPARE(cancelled.count(), round);
    }
    QCOMPARE(AppCore::instance()->plans().size(), 0);
    QCOMPARE(vm.sentRequestCount(), 0);
}

void TestAssistantVm::crisisUnclearGoesToSos()
{
    AssistantVM vm;
    QSignalSpy detected(&vm, &AssistantVM::crisisDetected);
    QSignalSpy confirmed(&vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(&vm, &AssistantVM::crisisCancelled);
    vm.ask(QStringLiteral("我摔倒了"));
    vm.ask(QStringLiteral("欢迎收看新闻联播"));
    QCOMPARE(detected.count(), 2);
    QCOMPARE(confirmed.count(), 0);
    vm.ask(QStringLiteral("欢迎收看新闻联播"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(cancelled.count(), 0);
    QVERIFY(!vm.crisisPending());
    QVERIFY(!vm.m_crisisTimer->isActive());
}

void TestAssistantVm::answerTimerRestarts()
{
    freshAt(9);
    AssistantVM vm;
    vm.m_confirmTimer->setTimerType(Qt::PreciseTimer);   // 默认的粗计时有 5% 误差，比不出来
    vm.restartAnswerTimer();                             // 没在等回答：什么都不启动
    QVERIFY(!vm.m_confirmTimer->isActive() && !vm.m_crisisTimer->isActive()
            && !vm.m_draftTimer->isActive());
    vm.ask(QStringLiteral("明天早上八点提醒我吃降压药"));
    QTest::qWait(60);
    const int before = vm.m_confirmTimer->remainingTime();
    vm.restartAnswerTimer();
    QVERIFY(vm.m_confirmTimer->remainingTime() > before);
}

void TestAssistantVm::failureHasNoTechnicalWords_data()
{
    QTest::addColumn<QString>("question");
    QTest::addColumn<bool>("configured");
    QTest::addColumn<QString>("expected");
    QTest::newRow("没配置") << QStringLiteral("给我讲个笑话") << false << QStringLiteral("家里人");
    QTest::newRow("连不上") << QStringLiteral("给我讲个笑话") << true << QStringLiteral("连不上");
    QTest::newRow("建提醒") << QStringLiteral("提醒我吃药") << true << QStringLiteral("没有改动");
    QTest::newRow("改提醒") << QStringLiteral("降压药改到九点") << true << QStringLiteral("没有改动");
}

void TestAssistantVm::failureHasNoTechnicalWords()
{
    QFETCH(QString, question);
    QFETCH(bool, configured);
    QFETCH(QString, expected);
    AppCore::instance()->resetStorage();
    AppCore::instance()->clearOperationLog();
    AssistantVM vm;
    if (configured) // 本机没人监听的端口：真的走一次连接失败，不出本机
        QVERIFY(vm.saveApiConfig(QStringLiteral("http://127.0.0.1:1"), QStringLiteral("test"),
                                 QStringLiteral("test")));
    const int plans = AppCore::instance()->plans().size();
    QSignalSpy failed(&vm, &AssistantVM::failed);
    QSignalSpy detail(&vm, &AssistantVM::failureDetail);
    vm.ask(question);
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);

    const QString said = failed.at(0).at(0).toString();
    QVERIFY2(said.contains(expected), qPrintable(said));
    QVERIFY2(said.size() <= 40, qPrintable(said));
    static const QRegularExpression technical(QStringLiteral("[A-Za-z]|配置|接口|密钥|服务器|模型|请求"));
    QVERIFY2(!said.contains(technical), qPrintable(said));
    QCOMPARE(detail.count(), 1); // 看护人仍看得到原因
    QVERIFY(!detail.at(0).at(0).toString().isEmpty());
    QCOMPARE(AppCore::instance()->plans().size(), plans);
    for (const QVariant &entry : AppCore::instance()->operationLog()) // 日志不写对话原文
        QVERIFY(!entry.toMap().value(QStringLiteral("text")).toString().contains(question));
    QVERIFY(!vm.busy());
}

QTEST_MAIN(TestAssistantVm)
#include "tst_assistant_vm.moc"
