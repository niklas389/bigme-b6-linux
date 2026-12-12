// b6-system: system state for the status bar (docs/system-app.md section 5). Event-driven, no polling loop:
//   battery %, charging   /sys/class/power_supply/battery (our gauge sends a uevent on every change)
//   USB to a computer     /sys/class/udc/*/state == "configured" (sysfs_notify -> POLLPRI)
//   WiFi                  /sys/class/net/wlan0/operstate == "up" (rtnetlink RTMGRP_LINK)
//   clock                 timerfd on CLOCK_REALTIME at the next minute (absolute: fires at once after a sleep;
//                         cancelled and re-armed when the time is set); 24/12 h from CLOCK_FORMAT in
//                         /etc/b6-time.conf, time zone from /etc/localtime (glibc re-reads it)
//   fallback              re-read everything every 5 min (env B6_POLL_MS for tests)
// Env (tests): B6_SYS (prefix for /sys), B6_APPS (app list dir), B6_TIME_CONF, B6_POLL_MS, B6_ICON_FONT.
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
    Q_PROPERTY(QString iconFamily READ iconFamily CONSTANT)

public:
    explicit SystemState(QObject *parent = nullptr);
    ~SystemState() override;
    QString clock() const { return m_clock; }
    int battery() const { return m_battery; }
    bool charging() const { return m_charging; }
    bool usb() const { return m_usb; }
    bool wifi() const { return m_wifi; }
    QString iconFamily() const { return m_iconFamily; }

    Q_INVOKABLE void refresh();
    // status bar title for einkd's focused client: the app list's name, "Home" for the launcher
    Q_INVOKABLE QString appTitle(const QString &client, int role) const;

signals:
    void clockChanged();
    void changed();

private:
    QByteArray readSys(const QString &path) const;
    void updateClock();
    void armClock();
    void setupEvents();
    void loadApps();

    QString m_sys, m_clock, m_iconFamily;
    int m_battery = -1;
    bool m_charging = false, m_usb = false, m_wifi = false;
    int m_clockFd = -1, m_ueventFd = -1, m_routeFd = -1;
    QList<int> m_udcFds;
    QList<QSocketNotifier *> m_notifiers;
    QTimer m_debounce, m_fallback;
    QHash<QString, QString> m_apps;    // client -> name
};
