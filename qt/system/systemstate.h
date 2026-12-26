// b6-system: system state for the status bar (docs/system-app.md section 5). Event-driven, no polling loop:
//   battery %, charging   /sys/class/power_supply/battery (our gauge sends a uevent on every change)
//   USB to a computer     /sys/class/udc/*/state == "configured" (sysfs_notify -> POLLPRI)
//   WiFi                  /sys/class/net/wlan0/operstate == "up" (rtnetlink RTMGRP_LINK)
//   Bluetooth             /sys/class/bluetooth/hci0 = on, hci0:HANDLE = a connected device (uevents "bluetooth")
//   WiFi fault            /sys/bus/platform/devices/18002000.wifi-consys/fault == "1" (b6-consys: the chip does
//                         not power on; change uevent of that device); wifiFaultNotice() once when it begins
//   clock                 timerfd on CLOCK_REALTIME at the next minute (absolute: fires at once after a sleep;
//                         cancelled and re-armed when the time is set); 24/12 h from CLOCK_FORMAT in
//                         /etc/b6-time.conf, time zone from /etc/localtime (glibc re-reads it)
//   fallback              re-read everything every 5 min (env B6_POLL_MS for tests)
// Battery watch (Q5, docs/system-app.md section 12), only while the battery status is "Discharging":
//   batteryNotice(level)  once when the capacity reaches 15 % and 5 % (again after it rose 3 points above)
//   batteryEmpty()        once at <= 2 %, or when voltage_now stays below 3.45 V on two reads in a row (the
//                         gauge's percent is not yet checked against the cutoff under load); below 5 % the state
//                         is re-read every 30 s
// Env (tests): B6_SYS (prefix for /sys), B6_APPS (app list dir), B6_TIME_CONF, B6_POLL_MS, B6_ICON_FONT,
//   B6_LOW_POLL_MS, B6_BATT_FLOOR_MV.
#pragma once
#include <QHash>
#include <QObject>
#include <QString>
#include <QTimer>

class QSocketNotifier;

class SystemState : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString clock READ clock NOTIFY clockChanged)
    Q_PROPERTY(int battery READ battery NOTIFY changed)
    Q_PROPERTY(bool charging READ charging NOTIFY changed)
    Q_PROPERTY(bool usb READ usb NOTIFY changed)
    Q_PROPERTY(bool wifi READ wifi NOTIFY changed)
    Q_PROPERTY(bool bluetooth READ bluetooth NOTIFY changed)
    Q_PROPERTY(bool btConnected READ btConnected NOTIFY changed)
    Q_PROPERTY(bool wifiFault READ wifiFault NOTIFY changed)
    Q_PROPERTY(bool rescue READ rescue CONSTANT)          // the rescue system (/etc/b6-rescue)
    Q_PROPERTY(QString iconFamily READ iconFamily CONSTANT)

public:
    explicit SystemState(QObject *parent = nullptr);
    ~SystemState() override;
    QString clock() const { return m_clock; }
    int battery() const { return m_battery; }
    bool charging() const { return m_charging; }
    bool usb() const { return m_usb; }
    bool wifi() const { return m_wifi; }
    bool bluetooth() const { return m_bt; }
    bool btConnected() const { return m_btConnected; }
    bool wifiFault() const { return m_wifiFault; }
    bool rescue() const { return m_rescue; }
    QString iconFamily() const { return m_iconFamily; }
    static constexpr int NoticeHigh = 15, NoticeLow = 5, EmptyPercent = 2, FloorMv = 3450;

    Q_INVOKABLE void refresh();
    // status bar title for einkd's focused client: the app list's name, "Home" for the launcher
    Q_INVOKABLE QString appTitle(const QString &client, int role) const;

signals:
    void clockChanged();
    void changed();
    void batteryNotice(int level);
    void batteryEmpty();
    void wifiFaultNotice();

private:
    QByteArray readSys(const QString &path) const;
    void updateClock();
    void armClock();
    void setupEvents();
    void loadApps();
    void watchBattery(int cap, bool discharging, int mv);

    QString m_sys, m_clock, m_iconFamily;
    int m_battery = -1;
    bool m_charging = false, m_usb = false, m_wifi = false, m_wifiFault = false, m_bt = false, m_btConnected = false;
    int m_clockFd = -1, m_ueventFd = -1, m_routeFd = -1;
    QList<int> m_udcFds;
    QList<QSocketNotifier *> m_notifiers;
    QTimer m_debounce, m_fallback, m_lowPoll;
    int m_noticed = 100, m_lowVolt = 0, m_floorMv = FloorMv;
    bool m_empty = false, m_rescue = false;
    QHash<QString, QString> m_apps;    // client -> name
};
