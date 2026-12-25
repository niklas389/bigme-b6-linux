// b6-system: the quick menu's and power menu's state and actions (docs/system-app.md sections 5, 6, 12).
//   einkd       control requests on their own connection (role CONTROL): app policy, overlay close/height,
//               full refresh, launch
//   frontlight  shared singleton Frontlight (qt/common/frontlight.h)
//   WiFi        systemctl start/stop b6-wifi.service; on = /run/openrc/started/b6-wifi (the unit's marker)
//   Bluetooth   systemctl restart/stop b6-bluetooth.service (restart: also when the unit counts as started but the
//               chip is off); on = /sys/class/bluetooth/hci0
//   USB         off = flag /var/lib/b6/usb-off (kept until switched on again; the owner 2026-12-12), applied by
//               systemctl restart b6-usb.service (b6-usb unbinds the whole gadget while the flag exists)
//   power       systemctl start b6-power@{shutdown,reboot,fastboot}.service
// systemctl runs as user b6; polkit allows exactly these units and verbs (debian/overlay .../50-b6.rules).
// Env (tests): EINKD_SOCK, B6_SYS (prefix for /run/openrc, /sys), B6_STATE_DIR, B6_SYSTEMCTL.
#pragma once
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantMap>

class Actions : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool wifiOn READ wifiOn NOTIFY wifiChanged)
    Q_PROPERTY(bool wifiBusy READ wifiBusy NOTIFY wifiChanged)
    Q_PROPERTY(bool btOn READ btOn NOTIFY btChanged)
    Q_PROPERTY(bool btBusy READ btBusy NOTIFY btChanged)
    Q_PROPERTY(bool usbOn READ usbOn NOTIFY usbChanged)
    Q_PROPERTY(QVariantMap policy READ policy NOTIFY policyChanged)

public:
    explicit Actions(QObject *parent = nullptr);
    bool wifiOn() const { return m_wifiOn; }
    bool wifiBusy() const { return m_wifiWant >= 0; }
    bool btOn() const { return m_btOn; }
    bool btBusy() const { return m_btWant >= 0; }
    bool usbOn() const { return m_usbOn; }
    QVariantMap policy() const { return m_policy; }

    Q_INVOKABLE void refresh();                         // all states (overlay opened, focus changed)
    Q_INVOKABLE void toggleWifi();
    Q_INVOKABLE void toggleBt();
    Q_INVOKABLE void toggleUsb();
    Q_INVOKABLE void fullRefresh();                      // closes the overlay, then a GC16 of the screen
    Q_INVOKABLE void rotate(int rotation);               // system rotation (EINKD_ROT_*; einkd closes the overlay)
    Q_INVOKABLE void setPolicy(const QString &key, const QString &value, bool keepOpen);
    Q_INVOKABLE void closeOverlay();
    Q_INVOKABLE void openOverlay();                      // the page is set by the overlay itself (notices)
    Q_INVOKABLE void setOverlayHeight(int h);
    Q_INVOKABLE void launch(const QString &app);
    Q_INVOKABLE void power(const QString &action);       // shutdown, reboot, fastboot, empty (battery)

signals:
    void wifiChanged();
    void btChanged();
    void usbChanged();
    void policyChanged();

private:
    int ctl(int op, int arg, const QByteArray &text = QByteArray(), QByteArray *reply = nullptr);
    void systemctl(const QStringList &args, bool track = false);
    void readWifi();
    void readBt();
    void readUsb();
    void readPolicy();

    bool m_wifiOn = false, m_btOn = false, m_usbOn = true;
    int m_wifiWant = -1, m_btWant = -1;
    QVariantMap m_policy;
    QTimer m_wifiPoll, m_btPoll;
};
