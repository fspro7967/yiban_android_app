#include "wifi_link.h"
#include <QtTest>
#include <QNetworkAccessManager>
#include <QNetworkReply>

class TestWifi : public QObject {
    Q_OBJECT
private slots:
    void burstLimit() {
        WifiLink link;
        link.resume();
        QVERIFY(link.bound());
        QNetworkAccessManager net;
        net.setProxy(QNetworkProxy::NoProxy);
        qint64 elapsed = 0;
        link.elapsedForTests = [&elapsed] { return elapsed; };
        auto send = [&](QString path, bool post = false) {
            QNetworkRequest req(QUrl(QString("http://127.0.0.1:%1/home/").arg(link.testPort()) + path));
            req.setTransferTimeout(2000);
            req.setRawHeader("X-Board-Key", BOARD_PAIR_KEY);
            auto *reply = !post ? net.get(req) : net.post(req, QByteArray("{}"));
            QEventLoop wait;
            connect(reply, &QNetworkReply::finished, &wait, &QEventLoop::quit);
            wait.exec();
            reply->deleteLater();
            return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        };
        // Advance only monotonic time. A wall-clock limiter sees a single burst.
        for (int i = 0; i < 25; ++i) {
            QCOMPARE(send("display"), 200);
            elapsed += 200;
        }
        elapsed += 1000;
        QCOMPARE(send("unknown"), 404);
        QCOMPARE(send("display", true), 404);
        for (int i = 0; i < 18; ++i)
            QCOMPARE(send("display"), 200);
        QCOMPARE(send("presence", true), 429);
        QCOMPARE(send("ack", true), 429);
        QCOMPARE(send("unknown"), 429);
        QCOMPARE(send("display", true), 429);
        elapsed += 999;
        QCOMPARE(send("display"), 429);
        ++elapsed;
        QCOMPARE(send("display"), 200);
    }
    void hotspot() {
        WifiLink link;
        link.handleAck = [](const QJsonObject &) { return QString(); };
        link.resume();
        QVERIFY(link.bound());
        QNetworkAccessManager net;
        net.setProxy(QNetworkProxy::NoProxy);
        QJsonObject result;
        auto call = [&](QString path, QJsonObject body = {}, bool key = true, bool panel = false) {
            QTest::qWait(60); // stay below the production request limit
            QNetworkRequest req(QUrl(QString("http://127.0.0.1:%1/home/").arg(link.testPort()) + path));
            req.setTransferTimeout(2000);
            if (key) req.setRawHeader("X-Board-Key", BOARD_PAIR_KEY);
            if (panel) req.setRawHeader("X-Board-Role", "panel");
            req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
            auto *r = body.isEmpty() ? net.get(req) :
                net.post(req,QJsonDocument(body).toJson(QJsonDocument::Compact));
            QEventLoop wait;
            connect(r,&QNetworkReply::finished,&wait,&QEventLoop::quit);
            wait.exec();
            result = QJsonDocument::fromJson(r->readAll()).object();
            r->deleteLater();
            return r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        };
        QCOMPARE(call("presence", {{"padding", QString(5000, 'x')}}, false),413);
        QCOMPARE(call("display", {}, false),403);
        QCOMPARE(call("display", {}, true, true),200);
        QVERIFY(link.panelUp());
        QVERIFY(!link.isUp());
        QCOMPARE(call("display"),200);
        QVERIFY(link.isUp());
        QCOMPARE(result.value("mode").toString(),"off");
        QSignalSpy rx(&link,&DeviceLink::received);
        QCOMPARE(call("presence",{{"presence",1},{"moving",0},{"dist_cm",42},{"still_s",73}}),200);
        QCOMPARE(rx.size(),1);
        auto p = rx.first().last().toJsonObject();
        QVERIFY(p.value("present").toBool() && p.value("moving").isBool());
        QCOMPARE(p.value("dist_cm").toInt(),42);
        QCOMPARE(call("presence",{{"presence",2}}),400);
        link.setDemo(true);
        QJsonObject sample{{"presence",1},{"moving",0},{"dist_cm",55},{"still_s",14}};
        QCOMPARE(call("presence",sample),200);
        QCOMPARE(call("display",{},true,true),200);
        QCOMPARE(result.value("color").toString(),"green");
        sample["still_s"]=15;
        QCOMPARE(call("presence",sample),200);
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("mode").toString(),"flash");
        QCOMPARE(result.value("color").toString(),"red");
        QJsonObject demoAck{{"revision",result.value("revision")},{"occurrence_id",-1},{"action","confirm"}};
        QCOMPARE(call("ack",demoAck,true,true),403);
        QCOMPARE(call("ack",demoAck),200);
        QCOMPARE(call("ack",demoAck),409);
        QCOMPARE(call("display",{},true,true),200);
        QCOMPARE(result.value("color").toString(),"blue");
        QTRY_VERIFY_WITH_TIMEOUT(!link.demoEnabled(),2500);
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("mode").toString(),"off");
        QCOMPARE(rx.size(),3);
        rx.clear();
        qint64 id = 12000000881LL;
        auto show = [&](QString state, QString color) {
            return link.send("home/reminder/S3",{{"occurrence_id",id},{"state",state},{"light_color",color}});
        };
        link.setDemo(true);
        QVERIFY(link.demoEnabled());
        QVERIFY(show("notified","yellow"));
        QVERIFY(!link.demoEnabled());
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("occurrence_id").toInteger(),id);
        QCOMPARE(result.value("color").toString(),"yellow");
        QJsonObject ack{{"revision",result.value("revision")},{"occurrence_id",id},{"action","snooze"}};
        QCOMPARE(call("ack",ack,false),403);
        QCOMPARE(call("ack",ack),200);
        QCOMPARE(call("ack",ack),409);
        QCOMPARE(rx.size(),1);
        QCOMPARE(rx.last().first().toString(),"home/ack/S3");
        QVERIFY(show("snoozed","breath"));
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("mode").toString(),"breath");
        QCOMPARE(result.value("occurrence_id").toInteger(), 0);
        QVERIFY(show("escalated","red"));
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("color").toString(),"red");
        ack["revision"]=result.value("revision");
        ack["action"]="confirm";
        QCOMPARE(call("ack",ack),200);
        QVERIFY(show("confirmed","green"));
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("color").toString(),"green");
        QCOMPARE(result.value("occurrence_id").toInteger(),0);
        QTest::qWait(3300);
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("mode").toString(),"off");
        link.forget();
        QVERIFY(!link.bound() && !link.isUp());
        link.resume();
        QCOMPARE(call("display"),200);
        QTRY_VERIFY_WITH_TIMEOUT(!link.isUp(),17000);
        QCOMPARE(call("display"),200);
        QVERIFY(link.isUp());
    }
};
QTEST_GUILESS_MAIN(TestWifi)
#include "tst_wifi.moc"
