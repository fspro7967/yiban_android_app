#pragma once
#include "device_link.h"
#include <QHttpServer>
#include <QElapsedTimer>
#include <QHash>
#include <QQueue>
#include <functional>
#include <QTimer>
#include <QTcpServer>
#include <QVariantList>

#ifdef YIBAN_WIFI_TEST
inline constexpr char BOARD_PAIR_KEY[] = "loopback-test-only";
#endif

// The phone hosts the hotspot. Only an authenticated display poll brings
// the board online. No personal reminder title is sent over HTTP.
class WifiLink : public DeviceLink {
    Q_OBJECT
public:
    explicit WifiLink(QObject *parent = nullptr);
    // 返回空串表示 AppCore 已接受本次按键，否则返回错误码。
    std::function<QString(const QJsonObject &)> handleAck;
    void resume();
    void forget();
    bool isUp() const override { return online; }
    bool send(const QString &topic, const QJsonObject &payload) override;
    QString state() const { return online ? "ready" : "idle"; }
    QString deviceName() const { return "S3"; }
    QString detail() const { return info; }
    QString problem() const { return info; }
    int sentCount() const { return sent; }
    int receivedCount() const { return receivedCountValue; }
    bool bound() const { return listener.isListening(); }
#ifdef YIBAN_WIFI_TEST
    std::function<qint64()> elapsedForTests;
    quint16 testPort() const { return listener.serverPort(); }
#endif
    bool panelUp() const { return panelTimeout.isActive(); }
    bool demoEnabled() const { return demo; }
    void setDemo(bool enabled);
    bool scanning() const { return false; }
    QVariantList devices() const { return {}; }
    void startScan() { resume(); }
    void stopScan() {}
    void connectDevice(const QString &) {}
signals:
    void radarExpired();
    void stateChanged();
    void countersChanged();
    void detailChanged();
private:
    QElapsedTimer requestClock;
    QHash<QHostAddress, QQueue<qint64>> recentRequests;
    bool allowRequest(const QHostAddress &source);
    QHttpServer server;
    QTcpServer listener;
    QTimer timeout, expiry, radarTimeout, panelTimeout, blueTimeout;
    bool demo = false;
    QJsonObject preview;
    void previewState(const QString &color);
    bool online = false;
    bool attached = false;
    int sent = 0, receivedCountValue = 0;
    QString info;
    QJsonObject display;
    void resetDisplay();
    void disconnectBoard();
    bool authorized(const QHttpServerRequest &req) const;
};
