// Settings → Bluetooth (QML: Bt). BlueZ over the system bus (org.bluez), as user b6 (BlueZ's D-Bus policy allows it):
//   on/off      systemctl restart/stop b6-bluetooth.service (polkit); on = /sys/class/bluetooth/hci0
//   devices     GetManagedObjects after BlueZ's change signals (at most every 400 ms): paired ones by name, then
//               the found ones in the order they were seen (rows do not jump while searching); found devices without
//               a name are left out
//   search      StartDiscovery for 30 s; at once when nothing is paired yet
//   pair        Pair, Trusted (reconnects by itself), Connect. Our agent (org.bluez.Agent1, DisplayYesNo) is
//               registered while a Bluetooth page is shown and answers only for the device being paired: code to
//               type on the device or to compare (code, codeKind). The adapter is pairable only during a pairing.
//   connect     a failed first attempt is repeated once (the link is sometimes not established, docs/bluetooth.md)
//   remove      RemoveDevice (forgets the keys)
// Pages call enter()/leave(): the new page is made before the old one is gone, so they are counted.
// Env (tests): B6_SYS, B6_SYSTEMCTL, B6_BT_BUS (bus address instead of the system bus).
#pragma once
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

class QDBusPendingCallWatcher;

class Bluetooth : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool on READ on NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)            // BlueZ has the adapter
    Q_PROPERTY(bool searching READ searching NOTIFY changed)
    Q_PROPERTY(QString working READ working NOTIFY changed)     // device path being paired / connected
    Q_PROPERTY(bool pairing READ pairing NOTIFY changed)
    Q_PROPERTY(QString code READ code NOTIFY changed)
    Q_PROPERTY(QString codeKind READ codeKind NOTIFY changed)   // "type" on the device, "confirm" here
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY changed)

public:
    explicit Bluetooth(QObject *parent = nullptr);
    bool on() const { return m_on; }
    bool busy() const { return m_want >= 0; }
    bool ready() const { return m_on && !m_adapter.isEmpty(); }
    bool searching() const { return m_searchEnd.isActive(); }
    QString working() const { return m_working; }
    bool pairing() const { return m_pairing; }
    QString code() const { return m_code; }
    QString codeKind() const { return m_codeKind; }
    QString message() const { return m_message; }
    QVariantList devices() const { return m_devices; }

    Q_INVOKABLE void enter();
    Q_INVOKABLE void leave();
    Q_INVOKABLE void update();
    Q_INVOKABLE void setOn(bool on);
    Q_INVOKABLE void search();
    Q_INVOKABLE void pair(const QString &path);
    Q_INVOKABLE void connectTo(const QString &path);
    Q_INVOKABLE void disconnectFrom(const QString &path);
    Q_INVOKABLE void remove(const QString &path);
    Q_INVOKABLE void confirm(bool yes);                         // the compared code
    Q_INVOKABLE void cancel();                                  // the running pairing

signals:
    void changed();
    void removed(const QString &path);

private slots:
    void onSignal();                                            // any change in BlueZ: read again soon

private:
    friend class BluetoothAgent;
    QDBusPendingCallWatcher *call(const QString &path, const char *iface, const char *method,
                                  const QVariantList &args = {}, int timeout = 20000);
    void setProperty(const QString &path, const char *iface, const char *name, const QVariant &value);
    void setActive(bool a);
    void read();
    void parse(const QDBusMessage &reply);
    void registerAgent();
    void stopSearch();
    void doConnect(const QString &path, int tries);
    void finish(const QString &message);
    void clearCode();
    QString nameOf(const QString &path) const;

    QDBusConnection m_bus;
    QObject *m_agent;
    QTimer m_poll, m_soon, m_idle, m_searchEnd;
    int m_users = 0, m_want = -1;
    bool m_active = false, m_on = false, m_agentDone = false, m_reading = false, m_again = false, m_pairing = false;
    bool m_searchFirst = false, m_canceled = false;
    qint64 m_wantUntil = 0;
    QString m_adapter, m_working, m_code, m_codeKind, m_message;
    QStringList m_seen;                                         // found devices in the order they appeared
    QDBusMessage m_confirm;
    QVariantList m_devices;
};

// BlueZ's questions during a pairing.
class BluetoothAgent : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.bluez.Agent1")
public:
    explicit BluetoothAgent(Bluetooth *bt) : QObject(bt), m_bt(bt) {}

public slots:
    void Release();
    QString RequestPinCode(const QDBusObjectPath &device);
    void DisplayPinCode(const QDBusObjectPath &device, const QString &pin);
    uint RequestPasskey(const QDBusObjectPath &device);
    void DisplayPasskey(const QDBusObjectPath &device, uint passkey, ushort entered);
    void RequestConfirmation(const QDBusObjectPath &device, uint passkey);
    void RequestAuthorization(const QDBusObjectPath &device);
    void AuthorizeService(const QDBusObjectPath &device, const QString &uuid);
    void Cancel();

private:
    bool ours(const QDBusObjectPath &device);                   // else the call is rejected
    void show(const QString &kind, const QString &code);
    Bluetooth *m_bt;
};
