#include "settings.h"
#include "helper.h"

#include "einkd_proto.h"
#include "../../ui/battlog.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QNetworkInterface>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QTimeZone>
#include <QUrl>

#include <algorithm>

#include <cstring>
#include <fts.h>
#include <memory>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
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

Settings::Settings(Helper *helper, QObject *parent) : QObject(parent), m_helper(helper)
{
    m_updEmit.setSingleShot(true);
    m_updEmit.setInterval(400);
    connect(&m_updEmit, &QTimer::timeout, this, &Settings::updateChanged);
    m_updPoll.setInterval(2000);
    connect(&m_updPoll, &QTimer::timeout, this, &Settings::updateOpen);
    m_rescue = QFile::exists(sys(QStringLiteral("/etc/b6-rescue")));
}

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

static const QStringList SLEEP_MODES = { QStringLiteral("app"), QStringLiteral("gc16"), QStringLiteral("hd"),
                                         QStringLiteral("regal") };   // EINKD_CTL_SLEEP_MODE arg

QString Settings::sleepMode()
{
    QByteArray r;
    if (ctl(EINKD_CTL_SLEEP_MODE, EINKD_PROFILE_BACK, QByteArray(), &r) != 0) return QString();
    return QString::fromUtf8(r).trimmed();
}

void Settings::setSleepMode(const QString &name)
{
    const int i = SLEEP_MODES.indexOf(name);
    if (i >= 0) ctl(EINKD_CTL_SLEEP_MODE, i);
}

QString Settings::sleepScreenOption(const QString &key)
{
    QByteArray r;
    if (ctl(EINKD_CTL_SLEEP_SCREEN, 0, QByteArray(), &r) != 0) return QString();
    for (const QString &w : QString::fromUtf8(r).split(QLatin1Char(' '), Qt::SkipEmptyParts))
        if (w.startsWith(key + QLatin1Char('='))) return w.mid(key.size() + 1);
    return QString();
}

void Settings::setSleepScreenOption(const QString &key, const QString &value)
{
    static const QRegularExpression ok(QStringLiteral("^[a-z0-9]+$"));
    if (ok.match(key).hasMatch() && ok.match(value).hasMatch())
        ctl(EINKD_CTL_SLEEP_SCREEN, 0, (key + QLatin1Char('=') + value).toUtf8());
}

QString Settings::keyboardLayout()
{
    QByteArray r;
    if (ctl(EINKD_CTL_KEYBOARD, 0, QByteArray(), &r) != 0 || !r.startsWith("layout=")) return QString();
    return QString::fromUtf8(r.mid(7).split(' ').first());
}

void Settings::setKeyboardLayout(const QString &layout)
{
    if (layout == QLatin1String("us") || layout == QLatin1String("de")) ctl(EINKD_CTL_KEYBOARD, 0, layout.toUtf8());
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
    add(tr("System version"), systemVersion());
    const long up = long(readLine(sys(QStringLiteral("/proc/uptime"))).section(QLatin1Char(' '), 0, 0).toDouble());
    add(tr("Uptime"), ago(up));
    return out;
}

// ---------------------------------------------------------------- system updates

static QString sizeText(qint64 bytes)
{
    if (bytes <= 0) return QString();
    if (bytes < 1000 * 1000) return Settings::tr("%1 kB").arg(qMax<qint64>(1, (bytes + 500) / 1000));
    return Settings::tr("%1 MB").arg(QLocale().toString(bytes / 1e6, 'f', 1));
}

QVariantList Settings::parseUpgrade(const QString &uris, const QString &dpkgStatus, qint64 *bytes)
{
    // installed versions: stanzas "Package: N", "Status: install ok installed", "Version: V"
    QHash<QString, QString> have;
    for (const QString &st : dpkgStatus.split(QStringLiteral("\n\n"), Qt::SkipEmptyParts)) {
        QString name, ver;
        bool installed = false;
        for (const QString &l : st.split(QLatin1Char('\n'))) {
            if (l.startsWith(QLatin1String("Package: "))) name = l.mid(9).trimmed();
            else if (l.startsWith(QLatin1String("Version: "))) ver = l.mid(9).trimmed();
            else if (l.startsWith(QLatin1String("Status: "))) installed = l.endsWith(QLatin1String(" installed"));
        }
        if (installed && !name.isEmpty()) have.insert(name, ver);
    }
    // 'http://deb.debian.org/.../libfoo1_1.1_arm64.deb' libfoo1_1%3a1.1_arm64.deb 123456 SHA256:...
    QVariantList out;
    qint64 all = 0;
    static const QRegularExpression ur(QStringLiteral("^'[^']*' ([^_\\s]+)_([^_\\s]+)_\\S+ (\\d+)(?: |$)"),
                                       QRegularExpression::MultilineOption);
    for (auto it = ur.globalMatch(uris); it.hasNext();) {
        const auto m = it.next();
        const QString name = m.captured(1);
        const qint64 n = m.captured(3).toLongLong();
        all += n;
        out.append(QVariantMap{ { QStringLiteral("name"), name }, { QStringLiteral("from"), have.value(name) },
                                { QStringLiteral("to"), QUrl::fromPercentEncoding(m.captured(2).toLatin1()) },
                                { QStringLiteral("bytes"), n }, { QStringLiteral("size"), sizeText(n) } });
    }
    std::sort(out.begin(), out.end(), [](const QVariant &x, const QVariant &y) {
        return x.toMap().value(QStringLiteral("name")).toString() < y.toMap().value(QStringLiteral("name")).toString();
    });
    if (bytes) *bytes = all;
    return out;
}

QString Settings::updateSize() const { return sizeText(m_updBytes); }

QString Settings::updateLog() const
{
    QStringList l = m_updLog.mid(qMax(0, m_updLog.size() - 60));
    if (!m_updLine.isEmpty()) l << m_updLine;
    return l.join(QLatin1Char('\n'));
}

QString Settings::updateChecked() const
{
    const QFileInfo fi(sys(QStringLiteral("/var/lib/b6/apt-checked")));
    if (!fi.exists()) return QString();
    const QDateTime t = fi.lastModified();
    // the clock format of Date and time (12/24)
    const bool h12 = confGet(timeConf(), QStringLiteral("CLOCK_FORMAT"), QStringLiteral("24")) == QLatin1String("12");
    const QString clock = QLocale().toString(t.time(), h12 ? QStringLiteral("h:mm AP") : QStringLiteral("HH:mm"));
    if (t.date() == QDate::currentDate()) return tr("today, %1").arg(clock);
    return QLocale().toString(t.date(), QLocale::ShortFormat) + QStringLiteral(", ") + clock;
}

// The USB network keeps its default route without a cable (a serial line has no carrier): requests would then wait for
// their timeouts. It counts only while a computer has configured the USB device.
bool Settings::online() const
{
    QFile f(sys(QStringLiteral("/proc/net/route")));
    if (!f.open(QIODevice::ReadOnly)) return true;                 // not known: apt finds out
    const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
    for (const QString &l : lines) {
        const QStringList c = l.split(QLatin1Char('\t'));
        if (c.size() < 4 || c[1] != QLatin1String("00000000") || !(c[3].toUInt(nullptr, 16) & 1)) continue;
        if (!c[0].startsWith(QLatin1String("usb"))) return true;
        const QDir udc(sys(QStringLiteral("/sys/class/udc")));
        for (const QString &u : udc.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            if (readLine(udc.filePath(u) + QStringLiteral("/state")) == QLatin1String("configured")) return true;
    }
    return false;
}

// /etc/b6-release is written once, with the image; the package b6-release carries the version from then on. Read again only when
// dpkg's status file changed (the Info page asks every 5 s).
QString Settings::systemVersion() const
{
    static QDateTime at;
    static QString version;
    const QString path = sys(QStringLiteral("/var/lib/dpkg/status"));
    const QDateTime now = QFileInfo(path).lastModified();
    if (!at.isValid() || at != now) {
        at = now;
        version.clear();
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            QByteArray package;
            while (!f.atEnd()) {
                const QByteArray l = f.readLine().trimmed();
                if (l.startsWith("Package: ")) package = l.mid(9);
                else if (l.startsWith("Version: ") && package == "b6-release") version = QString::fromUtf8(l.mid(9));
            }
        }
    }
    return version.isEmpty() ? readLine(sys(QStringLiteral("/etc/b6-release"))) : version;
}

bool Settings::restartAdvised() const { return QFile::exists(sys(QStringLiteral("/run/reboot-required"))); }

void Settings::updSet(const QString &state)
{
    m_updState = state;
    m_updEmit.stop();
    emit updateChanged();
}

void Settings::updLater()
{
    if (!m_updEmit.isActive()) m_updEmit.start();
}

void Settings::updOutput(const QByteArray &text)
{
    const QString t = QString::fromUtf8(text);
    if (m_updPhase == QLatin1String("list")) { m_updUris += t; return; }   // the download list: not for the log
    m_updLine += t;
    QStringList l = m_updLine.split(QLatin1Char('\n'));
    m_updLine = l.takeLast();
    for (const QString &x : l) {
        const QString y = x.section(QLatin1Char('\r'), -1);            // a rewritten progress line: its last state
        if (y.startsWith(QLatin1String("E: ")) || y.startsWith(QLatin1String("dpkg: error"))) m_updError = y;
        if (!y.trimmed().isEmpty()) m_updLog << y;
    }
    if (m_updLog.size() > 400) m_updLog = m_updLog.mid(m_updLog.size() - 300);
    updLater();
}

// "b6:phase:NAME" (helper), "dlstatus:N:PERCENT:TEXT" (downloads), "pmstatus:PACKAGE:PERCENT:TEXT" (dpkg),
// "pmerror:PACKAGE:PERCENT:TEXT"
void Settings::updStatus(const QByteArray &line)
{
    const QString l = QString::fromUtf8(line);
    const QString kind = l.section(QLatin1Char(':'), 0, 0), what = l.section(QLatin1Char(':'), 1, 1);
    const double pct = qBound(0.0, l.section(QLatin1Char(':'), 2, 2).toDouble(), 100.0);
    const bool installing = m_updState == QLatin1String("installing");
    double p = m_updProgress;
    QString stage = m_updStage;
    if (kind == QLatin1String("b6")) {
        m_updPhase = l.section(QLatin1Char(':'), 2, 2);
        if (m_updPhase == QLatin1String("update")) stage = tr("Loading the package lists …");
        else if (m_updPhase == QLatin1String("list")) {
            stage = tr("Looking for updates …");
            p = 0.5;
        } else if (m_updPhase == QLatin1String("upgrade")) stage = tr("Preparing …");
        else if (m_updPhase == QLatin1String("rescue")) stage = tr("Updating the rescue system …");
    } else if (kind == QLatin1String("dlstatus")) {
        m_updDl = int(pct);
        if (installing) stage = tr("Downloading the packages …");
    } else if (kind == QLatin1String("pmstatus")) {
        m_updPm = int(pct);
        stage = what.isEmpty() || what == QLatin1String("dpkg-exec") ? tr("Installing …")
                                                                     : tr("Installing %1 …").arg(what);
    } else if (kind == QLatin1String("pmerror")) {
        m_updError = l.section(QLatin1Char(':'), 3);
    }
    if (installing) {
        // downloads first (a third of the bar when there is something to download), then dpkg
        const double dlPart = m_updBytes > 0 ? 0.3 : 0.0;
        if (m_updPm >= 0) p = dlPart + (1 - dlPart) * m_updPm / 100.0;
        else if (m_updDl >= 0) p = dlPart * m_updDl / 100.0;
    } else if (kind == QLatin1String("dlstatus")) {
        p = 0.5 * pct / 100.0;                                     // the lists: about half of a check's time
    }
    p = qMax(p, m_updProgress);                                    // the bar never goes back
    // e-ink: only steps of 2 % and a new stage are worth an update
    if (int(p * 50) != int(m_updProgress * 50) || stage != m_updStage) {
        m_updProgress = p;
        m_updStage = stage;
        updLater();
    }
}

// An upgrade the helper still runs for an app that is gone (this one was restarted): shown from its status file,
// polled until it is finished; then a new check tells what is left.
void Settings::updateOpen()
{
    if (m_helper->streaming()) return;
    const QString line = readLine(sys(QStringLiteral("/run/b6-update.status")));
    const bool was = m_updPoll.isActive();
    if (line.isEmpty()) {
        m_updPoll.stop();
        if (was) { m_updState = QStringLiteral("unknown"); checkUpdates(); }
        else if (m_updState == QLatin1String("offline") && online()) updSet(QStringLiteral("unknown"));
        return;
    }
    m_updState = QStringLiteral("installing");
    if (!was) { m_updProgress = 0; m_updDl = m_updPm = -1; m_updStage = tr("Installing …"); m_updPoll.start(); }
    updStatus(line.toUtf8());
    emit updateChanged();
}

void Settings::checkUpdates()
{
    if (updateBusy() || m_helper->streaming()) return;
    m_updLog.clear();
    m_updLine.clear();
    m_updUris.clear();
    m_updError.clear();
    m_updPhase = QStringLiteral("update");
    m_updProgress = 0;
    m_updDl = m_updPm = -1;
    m_updStage = tr("Loading the package lists …");
    m_updateCount = -1;
    if (!online()) { updSet(QStringLiteral("offline")); return; }
    updSet(QStringLiteral("checking"));
    const bool started = m_helper->stream({ QStringLiteral("apt"), QStringLiteral("check") },
        [this](const QByteArray &o) { updOutput(o); },
        [this](bool ok, const QByteArray &code) {
            if (ok && code.trimmed() == "0") {
                QFile dpkg(sys(QStringLiteral("/var/lib/dpkg/status")));
                const QString have = dpkg.open(QIODevice::ReadOnly) ? QString::fromUtf8(dpkg.readAll()) : QString();
                m_updPackages = parseUpgrade(m_updUris, have, &m_updBytes);
                m_updateCount = m_updPackages.size();
                m_updProgress = 1;
                updSet(m_updateCount ? QStringLiteral("available") : QStringLiteral("uptodate"));
            } else {
                if (!ok && m_updError.isEmpty()) m_updError = QString::fromUtf8(code);
                updSet(QStringLiteral("check-failed"));
            }
        },
        [this](const QByteArray &st) { updStatus(st); });
    if (!started) updSet(QStringLiteral("unknown"));
}

void Settings::installUpdates()
{
    if (updateBusy() || m_helper->streaming()) return;
    m_updLog.clear();
    m_updLine.clear();
    m_updError.clear();
    m_updPhase = QStringLiteral("upgrade");
    m_updProgress = 0;
    m_updDl = m_updPm = -1;
    m_updStage = tr("Preparing …");
    if (!online()) { updSet(QStringLiteral("offline")); return; }
    updSet(QStringLiteral("installing"));
    const bool started = m_helper->stream({ QStringLiteral("apt"), QStringLiteral("upgrade") },
        [this](const QByteArray &o) { updOutput(o); },
        [this](bool ok, const QByteArray &code) {
            if (ok && code.trimmed() == "0") {
                m_updProgress = 1;
                m_updBytes = 0;
                updSet(QStringLiteral("done"));
            } else {
                if (!ok && m_updError.isEmpty()) m_updError = QString::fromUtf8(code);
                m_updateCount = -1;
                updSet(QStringLiteral("install-failed"));
            }
        },
        [this](const QByteArray &st) { updStatus(st); });
    if (!started) updSet(QStringLiteral("unknown"));
}

// ---------------------------------------------------------------- storage

// Space a folder takes on its own file system (blocks, not sizes); links are not followed (an SD card is linked into
// the books folder). -1 = not there.
static qint64 folderBytes(const QByteArray &dir)
{
    char *paths[] = { const_cast<char *>(dir.constData()), nullptr };
    FTS *f = fts_open(paths, FTS_PHYSICAL | FTS_XDEV | FTS_NOCHDIR, nullptr);
    if (!f) return -1;
    qint64 n = 0;
    bool any = false;
    while (FTSENT *e = fts_read(f)) {
        if (e->fts_info == FTS_DP || e->fts_info == FTS_NS || e->fts_info == FTS_ERR) continue;
        n += qint64(e->fts_statp->st_blocks) * 512;
        any = true;
    }
    fts_close(f);
    return any ? n : -1;
}

static QString spaceText(double b)
{
    return b < 1e9 ? Settings::tr("%1 MB").arg(QLocale().toString(b / 1e6, 'f', b < 1e7 ? 1 : 0))
                   : Settings::tr("%1 GB").arg(QLocale().toString(b / 1e9, 'f', 1));
}

void Settings::readStorage()
{
    if (m_counting) return;
    struct statvfs v;
    if (statvfs(env("B6_ROOT_FS", "/").toLocal8Bit().constData(), &v) != 0) return;
    const double unit = v.f_frsize, total = v.f_blocks * unit, used = (double(v.f_blocks) - v.f_bfree) * unit,
                 avail = v.f_bavail * unit;
    m_storage[QStringLiteral("total")] = total;
    m_storage[QStringLiteral("used")] = used;
    m_storage[QStringLiteral("free")] = avail;
    m_storage[QStringLiteral("text")] = tr("%1 free of %2").arg(spaceText(avail), spaceText(total));
    m_storage[QStringLiteral("counting")] = true;
    m_storage.remove(QStringLiteral("card"));
    const QString card = env("B6_SD", "/media/sdcard");
    QFile mounts(sys(QStringLiteral("/proc/mounts")));
    if (mounts.open(QIODevice::ReadOnly) && mounts.readAll().contains(' ' + card.toLocal8Bit() + ' ') &&
        statvfs(card.toLocal8Bit().constData(), &v) == 0 && v.f_blocks) {
        const double ct = double(v.f_blocks) * v.f_frsize, ca = double(v.f_bavail) * v.f_frsize;
        m_storage[QStringLiteral("card")] = QVariantMap{ { QStringLiteral("total"), ct },
            { QStringLiteral("used"), (double(v.f_blocks) - v.f_bfree) * v.f_frsize },
            { QStringLiteral("text"), tr("%1 free of %2").arg(spaceText(ca), spaceText(ct)) } };
    }
    emit storageChanged();
    m_counting = true;
    const QByteArray home = env("B6_HOME", "/home/b6").toLocal8Bit();
    QThread *t = QThread::create([this, home, used] {
        const double books = qMax<qint64>(0, folderBytes(home + "/Books"));
        const double ko = qMax<qint64>(0, folderBytes(home + "/.config/koreader"));
        const double all = qMax<qint64>(0, folderBytes(home));
        QMetaObject::invokeMethod(this, [this, books, ko, all, used] {
            QVariantList parts;
            auto add = [&parts](const char *key, const QString &name, double b) {
                parts << QVariantMap{ { QStringLiteral("key"), QLatin1String(key) }, { QStringLiteral("name"), name },
                                      { QStringLiteral("bytes"), b }, { QStringLiteral("text"), spaceText(b) } };
            };
            add("books", tr("Books"), books);
            add("koreader", tr("KOReader: settings and add-ons"), ko);
            add("other", tr("Other files and app data"), qMax(0.0, all - books - ko));
            add("system", tr("System"), qMax(0.0, used - all));
            m_storage[QStringLiteral("parts")] = parts;
            m_storage[QStringLiteral("counting")] = false;
            m_counting = false;
            emit storageChanged();
        }, Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    connect(qApp, &QCoreApplication::aboutToQuit, t, [t] { t->wait(5000); });
    t->start(QThread::LowPriority);
}

// ---------------------------------------------------------------- factory reset (b6-factory-reset through the helper)

void Settings::factory(const QString &verb)
{
    auto out = std::make_shared<QString>();
    const bool started = m_helper->stream({ QStringLiteral("factory"), verb },
        [out](const QByteArray &o) { *out += QString::fromUtf8(o); },
        [this, out, verb](bool ok, const QByteArray &code) {
            const QString text = ok ? out->trimmed() : QString::fromUtf8(code);
            if (ok && code.trimmed() == "0") {
                if (verb == QLatin1String("reset")) return;      // "working" stays until the restart
                m_facState = QStringLiteral("ready");
                m_facText = text.mid(3);                         // "ok RELEASE"
            } else {
                m_facState = QStringLiteral("no");
                m_facText = text.contains(QLatin1String("battery"))
                                ? tr("The battery is too low. Charge it to at least 30 % or connect a charger.")
                            : text.contains(QLatin1String("no factory image"))
                                ? tr("This reader has no stored system image, so it cannot be reset here.")
                                : tr("A reset is not possible: %1").arg(text);
            }
            emit factoryChanged();
        });
    if (!started) {
        m_facState = QStringLiteral("no");
        m_facText = tr("Another system task is still running.");
    }
    emit factoryChanged();
}

void Settings::factoryCheck()
{
    if (m_facState == QLatin1String("working")) return;
    m_facState = QStringLiteral("checking");
    m_facText.clear();
    factory(QStringLiteral("check"));
}

void Settings::factoryReset()
{
    if (m_facState != QLatin1String("ready")) return;
    m_facState = QStringLiteral("working");
    factory(QStringLiteral("reset"));
}

// ---------------------------------------------------------------- rescue system (b6-rescue through the helper)

void Settings::rescueCheck()
{
    if (m_resState == QLatin1String("starting")) return;
    auto out = std::make_shared<QString>();
    m_helper->stream({ QStringLiteral("rescue"), QStringLiteral("status") },
        [out](const QByteArray &o) { *out += QString::fromUtf8(o); },
        [this, out](bool ok, const QByteArray &code) {
            // no real answer (the home screen is up before the helper's socket): not "broken", the page asks again
            if (!ok || code.trimmed() != "0" || !out->contains(QLatin1String("main "))) return;
            m_resState = out->contains(QLatin1String("main ok")) ? QStringLiteral("ok") : QStringLiteral("broken");
            m_resWhy = out->section(QStringLiteral("why "), 1).trimmed();
            emit rescueChanged();
        });
}

void Settings::rescueStart()
{
    if (m_resState != QLatin1String("ok")) return;
    auto out = std::make_shared<QString>();
    const bool started = m_helper->stream({ QStringLiteral("rescue"), QStringLiteral("start") },
        [out](const QByteArray &o) { *out += QString::fromUtf8(o); },
        [this, out](bool ok, const QByteArray &code) {
            if (ok && code.trimmed() == "0") return;             // "starting" stays until the restart
            m_resState = QStringLiteral("broken");
            emit rescueChanged();
            emit message(tr("The normal system cannot be started: %1").arg(out->trimmed()));
        });
    if (!started) return;
    m_resState = QStringLiteral("starting");
    emit rescueChanged();
}

void Settings::switchOff()
{
    run(env("B6_SYSTEMCTL", "systemctl"), { QStringLiteral("start"), QStringLiteral("--no-block"),
                                            QStringLiteral("b6-power@shutdown.service") });
}
