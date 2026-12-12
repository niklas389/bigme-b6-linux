#include "actions.h"

#include "einkd_proto.h"

#include <QFile>
#include <QProcess>

#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static QString env(const char *k, const char *d)
{
    const QString v = qEnvironmentVariable(k);
    return v.isEmpty() ? QString::fromLatin1(d) : v;
}

// ---- frontlight mapping (ui/light.h, koreader/frontend/device/b6/powerd.lua) ----
static const int CURVE[37] = { 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 102, 108, 114, 120, 126, 132, 138, 144, 150,
                               156, 162, 168, 174, 180, 184, 188, 190, 192, 194, 196, 198, 200, 202, 204, 206, 208,
                               210 };
static int lightLevelOf(int pct)
{
    if (pct <= 0) return 0;
    if (pct >= 100) return 210;
    const int x = pct * 36, i = x / 100, f = x % 100;
    return CURVE[i] + ((CURVE[i + 1] - CURVE[i]) * f + 50) / 100;
}
static int lightPctOf(int level)
{
    if (level <= 0) return 0;
    int best = 100, bd = 1 << 30;
    for (int p = 1; p <= 100; p++) {
        const int d = qAbs(lightLevelOf(p) - level);
        if (d <= bd) { bd = d; best = p; }
    }
    return best;
}
static bool readPair(const QString &path, int *c, int *w)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QList<QByteArray> v = f.readAll().simplified().split(' ');
    bool a = false, b = false;
    if (v.size() < 2) return false;
    *c = v[0].toInt(&a);
    *w = v[1].toInt(&b);
    return a && b && *c >= 0 && *w >= 0;
}

Actions::Actions(QObject *parent) : QObject(parent)
{
    m_wifiPoll.setInterval(500);
    connect(&m_wifiPoll, &QTimer::timeout, this, [this] {
        readWifi();
        if (m_wifiWant < 0) m_wifiPoll.stop();
    });
    refresh();
}

void Actions::refresh()
{
    readWifi();
    readUsb();
    readLight();
    readPolicy();
}

// ---- einkd control: one short connection per request, as einkctl ----
int Actions::ctl(int op, int arg, const QByteArray &text, QByteArray *reply)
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
    strncpy(h.name, "b6-system", sizeof h.name - 1);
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

void Actions::readPolicy()
{
    QByteArray r;
    QVariantMap m;
    if (ctl(EINKD_CTL_APP_POLICY, 0, QByteArray(), &r) == 0)
        for (const QByteArray &kv : r.simplified().split(' ')) {
            const int i = kv.indexOf('=');
            if (i > 0) m.insert(QString::fromUtf8(kv.left(i)), QString::fromUtf8(kv.mid(i + 1)));
        }
    if (m != m_policy) {
        m_policy = m;
        emit policyChanged();
    }
}

void Actions::setPolicy(const QString &key, const QString &value, bool keepOpen)
{
    ctl(EINKD_CTL_APP_POLICY, keepOpen ? EINKD_POLICY_KEEP_OVERLAY : 0, (key + QLatin1Char('=') + value).toUtf8());
    if (keepOpen) readPolicy();
    else closeOverlay();
}

void Actions::closeOverlay() { ctl(EINKD_CTL_OVERLAY, 0); }
void Actions::openOverlay() { ctl(EINKD_CTL_OVERLAY, 1); }
void Actions::setOverlayHeight(int h) { ctl(EINKD_CTL_OVERLAY_HEIGHT, h); }
void Actions::launch(const QString &app) { ctl(EINKD_CTL_LAUNCH, 0, app.toUtf8()); }

void Actions::fullRefresh()
{
    closeOverlay();
    ctl(EINKD_CTL_CLEAN, 0);
}

// ---- systemctl (polkit decides; tests: B6_SYSTEMCTL) ----
void Actions::systemctl(const QStringList &args, bool track)
{
    auto *p = new QProcess(this);
    connect(p, &QProcess::finished, this, [this, p, track] {
        p->deleteLater();
        if (track) refresh();
    });
    p->start(env("B6_SYSTEMCTL", "systemctl"), args);
}

void Actions::readWifi()
{
    const bool on = QFile::exists(qEnvironmentVariable("B6_SYS") + QStringLiteral("/run/openrc/started/b6-wifi"));
    const bool was = wifiBusy();
    if (m_wifiWant >= 0 && int(on) == m_wifiWant) m_wifiWant = -1;
    if (on != m_wifiOn || was != wifiBusy()) {
        m_wifiOn = on;
        emit wifiChanged();
    }
}

void Actions::toggleWifi()
{
    if (m_wifiWant >= 0) return;                       // still switching
    m_wifiWant = m_wifiOn ? 0 : 1;
    emit wifiChanged();
    systemctl({ m_wifiWant ? QStringLiteral("start") : QStringLiteral("stop"), QStringLiteral("b6-wifi.service") });
    m_wifiPoll.start();
    QTimer::singleShot(30000, this, [this] {           // the unit failed: show the real state again
        if (m_wifiWant >= 0) { m_wifiWant = -1; emit wifiChanged(); }
    });
}

static QString usbFlag() { return env("B6_STATE_DIR", "/var/lib/b6") + QStringLiteral("/usb-off"); }

void Actions::readUsb()
{
    const bool on = !QFile::exists(usbFlag());
    if (on != m_usbOn) {
        m_usbOn = on;
        emit usbChanged();
    }
}

void Actions::toggleUsb()
{
    if (m_usbOn) {
        QFile f(usbFlag());
        if (!f.open(QIODevice::WriteOnly)) { qWarning("b6-system: %s not writable", qPrintable(usbFlag())); return; }
        f.write("USB gadget off (quick menu); remove this file or use the quick menu to switch it on\n");
    } else {
        QFile::remove(usbFlag());
    }
    readUsb();
    systemctl({ QStringLiteral("restart"), QStringLiteral("b6-usb.service") });
}

void Actions::power(const QString &action)
{
    static const QStringList ok = { QStringLiteral("shutdown"), QStringLiteral("reboot"), QStringLiteral("fastboot"),
                                    QStringLiteral("empty") };
    if (!ok.contains(action)) return;
    systemctl({ QStringLiteral("start"), QStringLiteral("--no-block"),
                QStringLiteral("b6-power@%1.service").arg(action) });
}

// ---- frontlight ----
void Actions::readLight()
{
    const QString st = qEnvironmentVariable("B6LIGHT_STATE");
    const QString state = st.isEmpty() ? QStringLiteral("/run/b6light") : st;
    const QString on = st.isEmpty() ? QStringLiteral("/var/lib/b6light/on") : st + QStringLiteral(".on");
    const QString presets = st.isEmpty() ? QStringLiteral("/var/lib/b6light/presets") : st + QStringLiteral(".presets");
    int c = 0, w = 0, level = 21, warmth = 50;
    bool lit = false;
    auto to = [&](int cold, int warm) {
        const int b = qMax(cold, warm);
        level = lightPctOf(b);
        if (b <= 0) return;
        warmth = cold >= warm ? (warm * 50 + b / 2) / b : 100 - (cold * 50 + b / 2) / b;
    };
    if (readPair(state, &c, &w) && c + w > 0) { lit = true; to(c, w); }
    else if (readPair(on, &c, &w) && c + w > 0) to(c, w);
    QString preset;
    QFile pf(presets);
    if (pf.open(QIODevice::ReadOnly))
        for (const QByteArray &l : pf.readAll().split('\n'))
            if (l.startsWith("active ")) preset = QString::fromUtf8(l.mid(7)).trimmed();
    if (lit != m_lightOn || level != m_lightLevel || warmth != m_lightWarmth || preset != m_lightPreset) {
        m_lightOn = lit;
        m_lightLevel = level;
        m_lightWarmth = warmth;
        m_lightPreset = preset;
        emit lightChanged();
    }
}

void Actions::light(const QStringList &args)
{
    auto *p = new QProcess(this);
    connect(p, &QProcess::finished, this, [this, p] { p->deleteLater(); readLight(); });
    p->start(env("B6_LIGHT", "/usr/local/bin/b6light"), args);
}

void Actions::lightSet(int level, int warmth)
{
    level = qBound(0, level, 100);
    warmth = qBound(0, warmth, 100);
    const int b = lightLevelOf(level);
    const int cold = warmth <= 50 ? b : (b * (100 - warmth) * 2 + 50) / 100;
    const int warm = warmth >= 50 ? b : (b * warmth * 2 + 50) / 100;
    light({ QStringLiteral("set"), QString::number(cold), QString::number(warm) });
}

void Actions::toggleLight()
{
    if (m_lightOn) light({ QStringLiteral("off") });
    else light({ QStringLiteral("toggle") });          // on at exactly the kept level (no percent round trip)
}

void Actions::setLight(int level)
{
    if (level < 1) light({ QStringLiteral("off") });
    else lightSet(level, m_lightWarmth);
}

void Actions::setWarmth(int warmth) { lightSet(qMax(1, m_lightLevel), warmth); }

void Actions::setLightPreset(const QString &name)
{
    static const QStringList ok = { QStringLiteral("day"), QStringLiteral("evening"), QStringLiteral("night"),
                                    QStringLiteral("custom") };
    if (ok.contains(name)) light({ QStringLiteral("preset"), name });
}
