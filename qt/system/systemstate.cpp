#include "systemstate.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QSocketNotifier>

#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>

static QString env(const char *k, const char *d)
{
    const QString v = qEnvironmentVariable(k);
    return v.isEmpty() ? QString::fromLatin1(d) : v;
}

SystemState::SystemState(QObject *parent) : QObject(parent)
{
    m_sys = qEnvironmentVariable("B6_SYS");
    m_rescue = QFile::exists(m_sys + QStringLiteral("/etc/b6-rescue"));
    const int id = QFontDatabase::addApplicationFont(
        env("B6_ICON_FONT", "/usr/share/fonts/material/MaterialSymbolsRounded.ttf"));
    const QStringList fam = id >= 0 ? QFontDatabase::applicationFontFamilies(id) : QStringList();
    m_iconFamily = fam.isEmpty() ? QStringLiteral("Material Symbols Rounded") : fam.first();
    if (id < 0) qWarning("b6-system: icon font missing");

    m_debounce.setSingleShot(true);
    m_debounce.setInterval(150);                       // a plug-in sends several uevents at once
    connect(&m_debounce, &QTimer::timeout, this, &SystemState::refresh);
    bool ok = false;
    const int poll = qEnvironmentVariableIntValue("B6_POLL_MS", &ok);
    m_fallback.setInterval(ok && poll > 0 ? poll : 300000);
    connect(&m_fallback, &QTimer::timeout, this, &SystemState::refresh);
    m_fallback.start();
    const int low = qEnvironmentVariableIntValue("B6_LOW_POLL_MS", &ok);
    m_lowPoll.setInterval(ok && low > 0 ? low : 30000);
    connect(&m_lowPoll, &QTimer::timeout, this, &SystemState::refresh);
    const int floor = qEnvironmentVariableIntValue("B6_BATT_FLOOR_MV", &ok);
    if (ok && floor > 0) m_floorMv = floor;

    loadApps();
    setupEvents();
    updateClock();
    refresh();
}

SystemState::~SystemState()
{
    qDeleteAll(m_notifiers);
    for (int fd : m_udcFds) ::close(fd);
    for (int fd : { m_clockFd, m_ueventFd, m_routeFd })
        if (fd >= 0) ::close(fd);
}

QByteArray SystemState::readSys(const QString &path) const
{
    QFile f(m_sys + path);
    return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
}

void SystemState::refresh()
{
    bool ok = false;
    int cap = readSys(QStringLiteral("/sys/class/power_supply/battery/capacity")).toInt(&ok);
    if (!ok) cap = -1;
    const QByteArray status = readSys(QStringLiteral("/sys/class/power_supply/battery/status"));
    const bool charging = status == "Charging";
    const int uv = readSys(QStringLiteral("/sys/class/power_supply/battery/voltage_now")).toInt(&ok);
    watchBattery(cap, status == "Discharging", ok && uv > 0 ? uv / 1000 : 0);
    const bool wifi = readSys(QStringLiteral("/sys/class/net/wlan0/operstate")) == "up";
    const bool fault = readSys(QStringLiteral("/sys/bus/platform/devices/18002000.wifi-consys/fault")) == "1";
    const bool faultBegins = fault && !m_wifiFault;
    bool usb = false;
    const QDir udc(m_sys + QStringLiteral("/sys/class/udc"));
    for (const QString &d : udc.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System))
        usb |= readSys(QStringLiteral("/sys/class/udc/") + d + QStringLiteral("/state")) == "configured";
    const QStringList bts = QDir(m_sys + QStringLiteral("/sys/class/bluetooth"))
                                .entryList({ QStringLiteral("hci0*") }, QDir::AllEntries | QDir::System);
    const bool bt = !bts.isEmpty();
    const bool btConnected = bts.size() > 1;
    if (bt != m_bt || btConnected != m_btConnected || cap != m_battery || charging != m_charging || wifi != m_wifi || usb != m_usb || fault != m_wifiFault) {
        m_battery = cap;
        m_charging = charging;
        m_wifi = wifi;
        m_usb = usb;
        m_wifiFault = fault;
        m_bt = bt;
        m_btConnected = btConnected;
        emit changed();
    }
    if (faultBegins) emit wifiFaultNotice();
    updateClock();      // after a sleep or a time zone change: right away, not at the next minute
}

void SystemState::watchBattery(int cap, bool discharging, int mv)
{
    if (!discharging || cap < 0) {                               // charger in: all armed again
        m_noticed = 100;
        m_empty = false;
        m_lowVolt = 0;
        m_lowPoll.stop();
        return;
    }
    if (cap > NoticeHigh + 2) m_noticed = 100;                   // hysteresis: a rise of 3 points re-arms
    else if (cap > NoticeLow + 2 && m_noticed < NoticeHigh) m_noticed = NoticeHigh;
    if (cap <= NoticeLow) m_lowPoll.start(); else m_lowPoll.stop();
    m_lowVolt = mv > 0 && mv < m_floorMv ? m_lowVolt + 1 : 0;
    if (!m_empty && (cap <= EmptyPercent || m_lowVolt >= 2)) {
        m_empty = true;
        qWarning("b6-system: battery empty (%d %%, %d mV): power off", cap, mv);
        emit batteryEmpty();
        return;
    }
    for (int level : { NoticeLow, NoticeHigh })
        if (cap <= level && m_noticed > level) {
            m_noticed = level;
            emit batteryNotice(cap);
            return;
        }
}

void SystemState::updateClock()
{
    bool h12 = false;
    QFile f(env("B6_TIME_CONF", "/etc/b6-time.conf"));
    if (f.open(QIODevice::ReadOnly))
        for (const QByteArray &l : f.readAll().split('\n'))
            if (l.startsWith("CLOCK_FORMAT="))
                h12 = l.mid(13).replace('"', "").trimmed() == "12";
    const QTime t = QDateTime::currentDateTime().time();
    const QString c = h12 ? QStringLiteral("%1:%2 %3").arg((t.hour() + 11) % 12 + 1).arg(t.minute(), 2, 10, QLatin1Char('0'))
                                .arg(t.hour() < 12 ? QStringLiteral("AM") : QStringLiteral("PM"))
                          : t.toString(QStringLiteral("HH:mm"));
    if (c != m_clock) {
        m_clock = c;
        emit clockChanged();
    }
}

void SystemState::armClock()
{
    timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    itimerspec it = {};
    it.it_value.tv_sec = (now.tv_sec / 60 + 1) * 60;
    timerfd_settime(m_clockFd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &it, nullptr);
}

void SystemState::setupEvents()
{
    m_clockFd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (m_clockFd >= 0) {
        armClock();
        auto *n = new QSocketNotifier(m_clockFd, QSocketNotifier::Read);
        connect(n, &QSocketNotifier::activated, this, [this] {
            uint64_t v;
            if (::read(m_clockFd, &v, sizeof v) < 0 && errno != ECANCELED && errno != EAGAIN) return;
            updateClock();                   // minute reached, or the time was set (ECANCELED)
            armClock();
        });
        m_notifiers.append(n);
    }
    // kernel uevents: power_supply (battery %, charging, charger plug), b6-consys (WiFi fault begins / ends),
    // bluetooth (hci0 and its connections come and go)
    m_ueventFd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    sockaddr_nl a = {};
    a.nl_family = AF_NETLINK;
    a.nl_groups = 1;
    if (m_ueventFd >= 0 && bind(m_ueventFd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0) {
        auto *n = new QSocketNotifier(m_ueventFd, QSocketNotifier::Read);
        connect(n, &QSocketNotifier::activated, this, [this] {
            char buf[4096];
            ssize_t k;
            while ((k = ::recv(m_ueventFd, buf, sizeof buf - 1, 0)) > 0) {
                buf[k] = 0;
                const QByteArray ev = QByteArray::fromRawData(buf, int(k));
                if (ev.contains("SUBSYSTEM=power_supply") || ev.contains("B6_CONSYS_FAULT=") ||
                    ev.contains("SUBSYSTEM=bluetooth")) m_debounce.start();
            }
        });
        m_notifiers.append(n);
    }
    // link up/down (WiFi)
    m_routeFd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);
    a.nl_groups = RTMGRP_LINK;
    if (m_routeFd >= 0 && bind(m_routeFd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0) {
        auto *n = new QSocketNotifier(m_routeFd, QSocketNotifier::Read);
        connect(n, &QSocketNotifier::activated, this, [this] {
            char buf[8192];
            bool any = false;
            while (::recv(m_routeFd, buf, sizeof buf, 0) > 0) any = true;
            if (any) m_debounce.start();
        });
        m_notifiers.append(n);
    }
    // USB gadget state: the udc "state" attribute signals changes with sysfs_notify (POLLPRI)
    const QDir udc(m_sys + QStringLiteral("/sys/class/udc"));
    for (const QString &d : udc.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        const QByteArray p = (udc.absoluteFilePath(d) + QStringLiteral("/state")).toLocal8Bit();
        const int fd = ::open(p.constData(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char b[64];
        (void)!::read(fd, b, sizeof b);      // arm: sysfs reports changes after a read
        m_udcFds.append(fd);
        auto *n = new QSocketNotifier(fd, QSocketNotifier::Exception);
        connect(n, &QSocketNotifier::activated, this, [this, fd] {
            char b[64];
            ::lseek(fd, 0, SEEK_SET);
            (void)!::read(fd, b, sizeof b);
            m_debounce.start();
        });
        m_notifiers.append(n);
    }
}

void SystemState::loadApps()
{
    const QDir dir(env("B6_APPS", "/usr/share/b6/apps"));
    for (const QString &f : dir.entryList({ QStringLiteral("*.app") }, QDir::Files, QDir::Name)) {
        QFile file(dir.absoluteFilePath(f));
        if (!file.open(QIODevice::ReadOnly)) continue;
        QString name, client;
        for (const QByteArray &l : file.readAll().split('\n')) {
            if (l.startsWith("name=")) name = QString::fromUtf8(l.mid(5)).trimmed();
            else if (l.startsWith("client=")) client = QString::fromUtf8(l.mid(7)).trimmed();
        }
        if (!client.isEmpty() && !name.isEmpty()) m_apps.insert(client, name);
    }
}

QString SystemState::appTitle(const QString &client, int role) const
{
    if (role == 2) return tr("Home");                  // EINKD_ROLE_LAUNCHER
    return m_apps.value(client, client);
}
