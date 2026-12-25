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

Actions::Actions(QObject *parent) : QObject(parent)
{
    m_wifiPoll.setInterval(500);
    connect(&m_wifiPoll, &QTimer::timeout, this, [this] {
        readWifi();
        if (m_wifiWant < 0) m_wifiPoll.stop();
    });
    m_btPoll.setInterval(500);
    connect(&m_btPoll, &QTimer::timeout, this, [this] {
        readBt();
        if (m_btWant < 0) m_btPoll.stop();
    });
    refresh();
}

void Actions::refresh()
{
    readWifi();
    readBt();
    readUsb();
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

void Actions::rotate(int rotation) { ctl(EINKD_CTL_ROTATE, rotation & 3); }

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

void Actions::readBt()
{
    const bool on = QFile::exists(qEnvironmentVariable("B6_SYS") + QStringLiteral("/sys/class/bluetooth/hci0"));
    const bool was = btBusy();
    if (m_btWant >= 0 && int(on) == m_btWant) m_btWant = -1;
    if (on != m_btOn || was != btBusy()) {
        m_btOn = on;
        emit btChanged();
    }
}

void Actions::toggleBt()
{
    if (m_btWant >= 0) return;                         // still switching
    m_btWant = m_btOn ? 0 : 1;
    emit btChanged();
    systemctl({ m_btWant ? QStringLiteral("restart") : QStringLiteral("stop"), QStringLiteral("b6-bluetooth.service") });
    m_btPoll.start();
    QTimer::singleShot(15000, this, [this] {
        if (m_btWant >= 0) { m_btWant = -1; emit btChanged(); }
    });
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

