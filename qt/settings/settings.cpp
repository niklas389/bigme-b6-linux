#include "settings.h"
#include "helper.h"

#include "einkd_proto.h"
#include "../../ui/battlog.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkInterface>
#include <QProcess>
#include <QRegularExpression>
#include <QTimeZone>

#include <cstring>
#include <memory>
#include <poll.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <unistd.h>

static QString env(const char *k, const char *d)
{
    const QString v = qEnvironmentVariable(k);
    return v.isEmpty() ? QString::fromLatin1(d) : v;
}
static QString sys(const QString &p) { return qEnvironmentVariable("B6_SYS") + p; }
static QString readLine(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readLine()).trimmed() : QString();
}
static QString powerConf() { return env("B6_POWER_CONF", "/etc/b6-power.conf"); }
static QString timeConf() { return env("B6_TIME_CONF", "/etc/b6-time.conf"); }

static const QStringList PROFILES = { QStringLiteral("default"), QStringLiteral("magazine"), QStringLiteral("comic"),
                                      QStringLiteral("video") };

Settings::Settings(Helper *helper, QObject *parent) : QObject(parent), m_helper(helper) {}

// One einkd control request on its own connection (as b6-system's Actions::ctl).
int Settings::ctl(int op, int arg, const QByteArray &text, QByteArray *reply)
{
    const QByteArray path = env("EINKD_SOCK", EINKD_SOCK_PATH).toLocal8Bit();
    const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    sockaddr_un a = {};
    a.sun_family = AF_UNIX;
    if (fd < 0 || path.size() >= int(sizeof a.sun_path)) { if (fd >= 0) ::close(fd); return -1; }
    memcpy(a.sun_path, path.constData(), path.size());
    int status = -1;
    einkd_hello h = {};
    h.h = { EINKD_MAGIC2, EINKD_HELLO, sizeof h };
    h.version = EINKD_PROTO_VERSION;
    h.role = EINKD_ROLE_CONTROL;
    strncpy(h.name, "b6-settings", sizeof h.name - 1);
    einkd_ctl_text c = {};
    c.h = { EINKD_MAGIC2, EINKD_CTL, uint16_t(text.isEmpty() ? sizeof(einkd_ctl) : 12 + text.size() + 1) };
    c.op = uint16_t(op);
    c.arg = uint16_t(arg);
    memcpy(c.text, text.constData(), qMin<qsizetype>(text.size(), EINKD_CTL_TEXT_MAX - 1));
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 &&
        send(fd, &h, sizeof h, MSG_NOSIGNAL) == sizeof h && send(fd, &c, c.h.len, MSG_NOSIGNAL) == c.h.len) {
        pollfd p = { fd, POLLIN, 0 };
        einkd_ctl_reply r = {};
        if (poll(&p, 1, 3000) == 1 && recv(fd, &r, sizeof r, 0) >= int(offsetof(einkd_ctl_reply, text)) &&
            r.h.type == EINKD_CTL_REPLY) {
            status = r.status;
            if (reply) *reply = QByteArray(r.text, int(strnlen(r.text, sizeof r.text)));
        }
    }
    ::close(fd);
    return status;
}

void Settings::run(const QString &prog, const QStringList &args, std::function<void(int, const QString &)> done)
{
    auto *p = new QProcess(this);
    p->setProcessChannelMode(QProcess::MergedChannels);
    connect(p, &QProcess::finished, this, [p, done](int code, QProcess::ExitStatus st) {
        const QString out = QString::fromUtf8(p->readAll()).trimmed();
        p->deleteLater();
        if (done) done(st == QProcess::NormalExit ? code : -1, out);
    });
    connect(p, &QProcess::errorOccurred, this, [p, done](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        p->deleteLater();
        if (done) done(-1, QString());
    });
    p->start(prog, args);
}

// ---------------------------------------------------------------- display, keys

QString Settings::profile()
{
    QByteArray r;
    if (ctl(EINKD_CTL_PROFILE, EINKD_PROFILE_BACK, QByteArray(), &r) != 0) return QString();
    return QString::fromUtf8(r).trimmed();
}

void Settings::setProfile(const QString &name)
{
    const int i = PROFILES.indexOf(name);
    if (i >= 0) ctl(EINKD_CTL_PROFILE, i);
}

QStringList Settings::keys()
{
    QStringList k(5);
    QByteArray r;
    if (ctl(EINKD_CTL_KEYS, 0, QByteArray(), &r) != 0) return k;
    for (const QByteArray &l : r.split('\n'))
        if (l.size() > 2 && l[0] >= '1' && l[0] <= '5' && l[1] == '=') k[l[0] - '1'] = QString::fromUtf8(l.mid(2));
    return k;
}

void Settings::setKey(int key, const QString &action)
{
    if (key < 1 || key > 5 || action.contains(QLatin1Char('\n'))) return;
    ctl(EINKD_CTL_KEYS, 0, QStringLiteral("%1=%2").arg(key).arg(action).toUtf8());
}

QStringList Settings::apps() const
{
    QStringList out;
    const QDir dir(env("B6_APPS", "/usr/share/b6/apps"));
    for (const QString &f : dir.entryList({ QStringLiteral("*.app") }, QDir::Files, QDir::Name)) {
        QFile af(dir.filePath(f));
        if (!af.open(QIODevice::ReadOnly)) continue;
        for (const QByteArray &l : af.readAll().split('\n'))
            if (l.startsWith("name=")) out.append(QString::fromUtf8(l.mid(5)).trimmed());
    }
    return out;
}

// ---------------------------------------------------------------- config files

QString Settings::confGet(const QString &path, const QString &key, const QString &def) const
{
    QFile f(path);
    QString v = def;
    if (!f.open(QIODevice::ReadOnly)) return v;
    const QByteArray k = key.toUtf8() + '=';
    for (const QByteArray &l : f.readAll().split('\n'))
        if (l.startsWith(k)) {
            v = QString::fromUtf8(l.mid(k.size())).trimmed();
            if (v.size() >= 2 && (v[0] == QLatin1Char('"') || v[0] == QLatin1Char('\''))) v = v.mid(1, v.size() - 2);
        }
    return v;
}

bool Settings::confSet(const QString &key, const QString &value)
{
    QByteArray err;
    if (m_helper->call({ QStringLiteral("conf"), key, value }, &err)) return true;
    emit message(tr("Not saved: %1").arg(QString::fromUtf8(err)));
    return false;
}

// ---------------------------------------------------------------- sleep and power

static int battRead(batt_rec *r, int max)
{
    const QByteArray p = env("B6_BATTLOG_FILE", "/var/lib/b6/battery.log").toLocal8Bit();
    return batt_read(p.constData(), r, max);
}

static QString ago(long s)
{
    if (s < 0) s = 0;
    if (s >= 86400) return QObject::tr("%1 d %2 h").arg(s / 86400).arg(s % 86400 / 3600);
    if (s >= 3600) return QObject::tr("%1 h %2 min").arg(s / 3600).arg(s % 3600 / 60);
    return QObject::tr("%1 min").arg(s / 60);
}

void Settings::readPower()
{
    static batt_rec r[4000];
    QVariantMap m;
    const QString b = sys(QStringLiteral("/sys/class/power_supply/battery/"));
    m[QStringLiteral("battery")] = readLine(b + QStringLiteral("capacity")).toInt();
    m[QStringLiteral("status")] = readLine(b + QStringLiteral("status"));
    const int n = battRead(r, 4000);
    const long now = long(QDateTime::currentSecsSinceEpoch());
    struct batt_usage u;
    batt_usage(r, n, now, 86400, &u);
    m[QStringLiteral("awake")] = u.awake_ph;              // % per hour, < 0 = not enough data
    m[QStringLiteral("asleep")] = u.asleep_ph;
    m[QStringLiteral("charging")] = bool(u.charging_now);
    m[QStringLiteral("lastCharge")] = u.last_charge ? ago(now - u.last_charge) : QString();
    QByteArray idle;
    int minutes = confGet(powerConf(), QStringLiteral("AUTO_SLEEP"), QStringLiteral("10")).toInt();
    if (ctl(EINKD_CTL_IDLE, EINKD_PROFILE_BACK, QByteArray(), &idle) == 0) minutes = idle.trimmed().toInt();
    m[QStringLiteral("sleep")] = minutes;
    for (const char *k : { "USB_STAY_AWAKE", "USB_WAKE", "COVER_WAKE" })    // b6-suspend's defaults: yes
        m[QString::fromLatin1(k)] = confGet(powerConf(), QString::fromLatin1(k), QStringLiteral("yes")) == QLatin1String("yes");
    m_power = m;
    emit powerChanged();
}

QVariantList Settings::series() const
{
    static batt_rec r[4000];
    int32_t pts[145];
    const int n = battRead(r, 4000);
    batt_series(r, n, long(QDateTime::currentSecsSinceEpoch()), 86400, 145, pts, -1);
    QVariantList out;
    for (int v : pts) out.append(v);
    return out;
}

void Settings::setAutoSleep(int minutes)
{
    if (confSet(QStringLiteral("AUTO_SLEEP"), QString::number(minutes))) ctl(EINKD_CTL_IDLE, minutes);
    readPower();
}

void Settings::setPowerFlag(const QString &key, bool on)
{
    confSet(key, on ? QStringLiteral("yes") : QStringLiteral("no"));
    readPower();
}

// ---------------------------------------------------------------- date and time

void Settings::readTime()
{
    QVariantMap m;
    QProcess p;
    p.start(env("B6_TIMEDATECTL", "timedatectl"), { QStringLiteral("show") });
    p.waitForFinished(3000);
    for (const QByteArray &l : p.readAllStandardOutput().split('\n')) {
        const int i = l.indexOf('=');
        if (i > 0) m[QString::fromUtf8(l.left(i))] = QString::fromUtf8(l.mid(i + 1));
    }
    QVariantMap t;
    t[QStringLiteral("zone")] = m.value(QStringLiteral("Timezone")).toString();
    t[QStringLiteral("ntp")] = m.value(QStringLiteral("NTP")).toString() == QLatin1String("yes");
    t[QStringLiteral("synced")] = m.value(QStringLiteral("NTPSynchronized")).toString() == QLatin1String("yes");
    const QFileInfo clock(env("B6_TIMESYNC_CLOCK", "/var/lib/systemd/timesync/clock"));   // touched at each sync
    t[QStringLiteral("lastSync")] = clock.exists()
        ? ago(long(clock.lastModified().secsTo(QDateTime::currentDateTime()))) : QString();
    t[QStringLiteral("format")] = confGet(timeConf(), QStringLiteral("CLOCK_FORMAT"), QStringLiteral("24")).toInt();
    m_time = t;
    emit timeChanged();
}

QStringList Settings::zoneRegions() const
{
    static const QStringList regions = { QStringLiteral("Africa"), QStringLiteral("America"), QStringLiteral("Antarctica"),
        QStringLiteral("Arctic"), QStringLiteral("Asia"), QStringLiteral("Atlantic"), QStringLiteral("Australia"),
        QStringLiteral("Europe"), QStringLiteral("Indian"), QStringLiteral("Pacific") };
    QStringList out;
    for (const QByteArray &id : QTimeZone::availableTimeZoneIds()) {
        const QString r = QString::fromUtf8(id).section(QLatin1Char('/'), 0, 0);
        if (regions.contains(r) && !out.contains(r)) out.append(r);
    }
    out.sort();
    out.append(QStringLiteral("UTC"));
    return out;
}

QStringList Settings::zoneCities(const QString &region) const
{
    QStringList out;
    const QString pre = region + QLatin1Char('/');
    for (const QByteArray &id : QTimeZone::availableTimeZoneIds()) {
        const QString z = QString::fromUtf8(id);
        if (z.startsWith(pre)) out.append(z.mid(pre.size()));
    }
    out.sort();
    return out;
}

void Settings::setZone(const QString &zone)
{
    if (!QTimeZone::isTimeZoneIdAvailable(zone.toUtf8())) return;
    run(env("B6_TIMEDATECTL", "timedatectl"), { QStringLiteral("set-timezone"), zone }, [this](int code, const QString &out) {
        if (code != 0) emit message(tr("Time zone not set: %1").arg(out));
        readTime();
    });
}

void Settings::setNtp(bool on)
{
    run(env("B6_TIMEDATECTL", "timedatectl"), { QStringLiteral("set-ntp"), on ? QStringLiteral("true") : QStringLiteral("false") },
        [this](int code, const QString &out) {
            if (code != 0) emit message(tr("Not changed: %1").arg(out));
            readTime();
        });
}

void Settings::syncNow()
{
    run(env("B6_SYSTEMCTL", "systemctl"), { QStringLiteral("restart"), QStringLiteral("systemd-timesyncd.service") },
        [this](int, const QString &) { QTimer::singleShot(5000, this, &Settings::readTime); });
}

void Settings::setClock(int year, int month, int day, int hour, int minute)
{
    const QDateTime t(QDate(year, month, day), QTime(hour, minute));
    if (!t.isValid()) return;
    const QString when = t.toString(QStringLiteral("yyyy-MM-dd HH:mm:00"));
    const QString tdc = env("B6_TIMEDATECTL", "timedatectl");
    auto set = [this, tdc, when] {
        run(tdc, { QStringLiteral("set-time"), when }, [this](int code, const QString &out) {
            if (code != 0) emit message(tr("Clock not set: %1").arg(out));
            readTime();
        });
    };
    if (m_time.value(QStringLiteral("ntp")).toBool())        // timedated refuses set-time while NTP is on
        run(tdc, { QStringLiteral("set-ntp"), QStringLiteral("false") }, [set](int, const QString &) { set(); });
    else set();
}

void Settings::setClockFormat(int hours)
{
    if (hours == 12 || hours == 24) confSet(QStringLiteral("CLOCK_FORMAT"), QString::number(hours));
    readTime();
}

// ---------------------------------------------------------------- language

QString Settings::language() const
{
    const QString lang = confGet(sys(QStringLiteral("/etc/default/locale")), QStringLiteral("LANG"), QString());
    return lang.startsWith(QLatin1String("de")) ? QStringLiteral("de") : QStringLiteral("en");
}

void Settings::setLanguage(const QString &code)
{
    const QString lang = code == QLatin1String("de") ? QStringLiteral("de_DE.UTF-8") : QStringLiteral("en_US.UTF-8");
    run(env("B6_LOCALECTL", "localectl"), { QStringLiteral("set-locale"), QStringLiteral("LANG=") + lang },
        [this](int code, const QString &out) {
            if (code != 0) { emit message(tr("Language not set: %1").arg(out)); return; }
            // the UI programs read LANG at start (EnvironmentFile=/etc/default/locale): restart them, Settings last
            const QString sc = env("B6_SYSTEMCTL", "systemctl");
            run(sc, { QStringLiteral("restart"), QStringLiteral("b6-system.service"), QStringLiteral("b6-launcher.service") },
                [this, sc](int, const QString &) {
                    run(sc, { QStringLiteral("restart"), QStringLiteral("--no-block"), QStringLiteral("b6-settings.service") });
                });
        });
}

// ---------------------------------------------------------------- info, updates

QVariantList Settings::info() const
{
    QVariantList out;
    auto add = [&out](const QString &k, const QString &v) { out.append(QVariant(QStringList{ k, v })); };
    const QString b = sys(QStringLiteral("/sys/class/power_supply/battery/"));
    const QString st = readLine(b + QStringLiteral("status"));
    add(tr("Battery"), readLine(b + QStringLiteral("capacity")) + QStringLiteral(" %") +
                           (st.isEmpty() ? QString() : QStringLiteral(" (") + st + QLatin1Char(')')));
    struct statvfs v;
    const QByteArray fs = env("B6_ROOT_FS", "/").toLocal8Bit();
    if (statvfs(fs.constData(), &v) == 0) {
        const double gb = 1e9, freeB = double(v.f_bavail) * v.f_frsize, all = double(v.f_blocks) * v.f_frsize;
        add(tr("Storage"), tr("%1 GB free of %2 GB").arg(freeB / gb, 0, 'f', 1).arg(all / gb, 0, 'f', 1));
    }
    for (const QNetworkInterface &i : QNetworkInterface::allInterfaces()) {
        if (i.type() == QNetworkInterface::Loopback) continue;
        QStringList parts;
        parts << (i.flags() & QNetworkInterface::IsUp ? tr("up") : tr("down"));
        for (const QNetworkAddressEntry &e : i.addressEntries())
            if (e.ip().protocol() == QAbstractSocket::IPv4Protocol) parts << e.ip().toString();
        if (!i.hardwareAddress().isEmpty()) parts << i.hardwareAddress();
        add(i.name(), parts.join(QStringLiteral(", ")));
    }
    add(tr("Kernel"), readLine(sys(QStringLiteral("/proc/sys/kernel/osrelease"))));
    add(tr("Debian"), readLine(sys(QStringLiteral("/etc/debian_version"))));
    add(tr("System build"), readLine(sys(QStringLiteral("/etc/b6-release"))));
    const long up = long(readLine(sys(QStringLiteral("/proc/uptime"))).section(QLatin1Char(' '), 0, 0).toDouble());
    add(tr("Uptime"), ago(up));
    return out;
}

static QString tail(const QString &text, int lines)
{
    const QStringList l = text.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    return l.mid(qMax(0, l.size() - lines)).join(QLatin1Char('\n'));
}

void Settings::checkUpdates()
{
    if (m_updateBusy) return;
    auto all = std::make_shared<QString>();
    m_updateBusy = true;
    m_updateCount = -1;
    m_updateText = tr("Checking …");
    emit updateChanged();
    const bool started = m_helper->stream({ QStringLiteral("apt"), QStringLiteral("check") },
        [this, all](const QByteArray &o) { *all += QString::fromUtf8(o); m_updateText = tail(*all, 12); emit updateChanged(); },
        [this, all](bool ok, const QByteArray &) {
            m_updateBusy = false;
            const QRegularExpression re(QStringLiteral("^(\\d+) upgraded,"), QRegularExpression::MultilineOption);
            const auto mt = re.match(*all);
            m_updateCount = ok && mt.hasMatch() ? mt.captured(1).toInt() : -1;
            QStringList pkgs;
            for (const QString &l : all->split(QLatin1Char('\n')))
                if (l.startsWith(QLatin1String("Inst "))) pkgs << l.section(QLatin1Char(' '), 1, 1);
            if (!ok) m_updateText = tail(*all, 12) + QLatin1Char('\n') + tr("Check failed.");
            else if (m_updateCount == 0) m_updateText = tr("The system is up to date.");
            else m_updateText = pkgs.join(QStringLiteral(", "));
            emit updateChanged();
        });
    if (!started) { m_updateBusy = false; emit updateChanged(); }
}

void Settings::installUpdates()
{
    if (m_updateBusy) return;
    auto all = std::make_shared<QString>();
    m_updateBusy = true;
    m_updateText = tr("Installing …");
    emit updateChanged();
    m_helper->stream({ QStringLiteral("apt"), QStringLiteral("upgrade") },
        [this, all](const QByteArray &o) { *all += QString::fromUtf8(o); m_updateText = tail(*all, 12); emit updateChanged(); },
        [this, all](bool ok, const QByteArray &code) {
            m_updateBusy = false;
            m_updateCount = -1;
            m_updateText = tail(*all, 10) + QLatin1Char('\n') +
                (ok && code.trimmed() == "0" ? tr("Updates installed.") : tr("Update failed."));
            emit updateChanged();
        });
}
