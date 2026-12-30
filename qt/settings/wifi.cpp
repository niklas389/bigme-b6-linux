#include "wifi.h"
#include "helper.h"

#include <QDateTime>
#include <QFile>
#include <QNetworkInterface>
#include <QProcess>
#include <algorithm>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "../../ui/wpa.h"            // shared with the LVGL Settings and the helper (C)
#pragma GCC diagnostic pop

static QString env(const char *k, const char *d)
{
    const QString v = qEnvironmentVariable(k);
    return v.isEmpty() ? QString::fromLatin1(d) : v;
}

static qint64 now() { return QDateTime::currentSecsSinceEpoch(); }

static QString field(const QByteArray &reply, const char *key)
{
    char out[256];
    wpa_field(reply.constData(), key, out, sizeof out);
    return QString::fromUtf8(out);
}

Wifi::Wifi(Helper *helper, QObject *parent) : QObject(parent), m_helper(helper)
{
    m_poll.setInterval(2000);
    connect(&m_poll, &QTimer::timeout, this, &Wifi::update);
}

void Wifi::setActive(bool a)
{
    if (a == m_active) return;
    m_active = a;
    if (a) {
        m_message.clear();
        update();
        if (m_up) scan();
        m_poll.start();
    } else {
        m_poll.stop();
    }
    emit changed();
}

QString Wifi::ssidText(const QString &escaped)
{
    char out[160];
    wpa_ssid_text(escaped.toUtf8().constData(), out, sizeof out);
    return QString::fromUtf8(out);
}

bool Wifi::wpa(const QString &cmd, QByteArray *reply)
{
    return m_helper->call({ QStringLiteral("wpa"), cmd }, reply);
}

bool Wifi::wpaOk(const QString &cmd)
{
    QByteArray r;
    return wpa(cmd, &r) && r.startsWith("OK");
}

void Wifi::update()
{
    m_on = QFile::exists(env("B6_SYS", "") + QStringLiteral("/run/openrc/started/b6-wifi"));
    if (m_want >= 0 && m_on == bool(m_want)) m_want = -1;
    QFile ff(env("B6_SYS", "") + QStringLiteral("/sys/bus/platform/devices/18002000.wifi-consys/fault"));
    m_fault = ff.open(QIODevice::ReadOnly) && ff.readAll().trimmed() == "1";
    QByteArray st;
    m_up = m_on && wpa(QStringLiteral("STATUS"), &st);
    const QString state = field(st, "wpa_state"), ssid = field(st, "ssid"), ip = field(st, "ip_address"),
                  id = field(st, "id");
    const bool completed = state == QLatin1String("COMPLETED");

    if (m_pending >= 0 && m_up) {
        if (completed && !id.isEmpty() && id.toInt() == m_pending) {
            wpaOk(QStringLiteral("ENABLE_NETWORK all"));
            wpaOk(QStringLiteral("SAVE_CONFIG"));
            m_message = tr("Connected to %1").arg(ssidText(ssid));
            m_pending = -1;
            emit connected();
        } else if (now() >= m_pendingUntil) {
            if (m_pendingNew) wpaOk(QStringLiteral("REMOVE_NETWORK %1").arg(m_pending));
            wpaOk(QStringLiteral("ENABLE_NETWORK all"));
            m_message = tr("Could not connect to %1 (wrong password or too far away)").arg(m_pendingSsid);
            m_pending = -1;
        }
    }

    if (m_want >= 0) m_state = m_want ? tr("Switching on …") : tr("Switching off …");
    else if (!m_on) m_state = tr("WiFi is off");
    else if (!m_up) m_state = tr("Starting …");
    else if (m_pending >= 0) m_state = tr("Connecting to %1 …").arg(m_pendingSsid);
    else if (completed)
        m_state = ip.isEmpty() ? tr("Connected: %1, no address yet").arg(ssidText(ssid))
                               : tr("Connected: %1, %2").arg(ssidText(ssid), ip);
    else m_state = tr("Not connected (%1)").arg(state.isEmpty() ? QStringLiteral("?") : state);

    if (m_up && !m_wasUp) scan();
    m_wasUp = m_up;
    if (m_scanUntil && now() >= m_scanUntil) m_scanUntil = 0;
    if (m_up) readNetworks(completed && !id.isEmpty() ? id.toInt() : -1);
    else m_networks.clear();
    emit changed();
}

void Wifi::readNetworks(int currentId)
{
    struct Net { QString ssid; int dbm = 0, secure = -1, id = -1; bool current = false; int freq = 0, aps = 0; QByteArray flags; };
    QList<Net> nets;
    auto find = [&nets](const QString &ssid) -> Net & {
        for (Net &n : nets) if (n.ssid == ssid) return n;
        Net n;
        n.ssid = ssid;
        nets.append(n);
        return nets.last();
    };
    QByteArray r;
    if (wpa(QStringLiteral("LIST_NETWORKS"), &r)) {
        const QList<QByteArray> lines = r.split('\n');
        for (int i = 1; i < lines.size(); ++i) {           // network id / ssid / bssid / flags
            const QList<QByteArray> f = lines[i].split('\t');
            if (f.size() < 2 || f[1].isEmpty()) continue;
            Net &n = find(QString::fromUtf8(f[1]));
            n.id = f[0].toInt();
            n.current = n.id == currentId || (f.size() > 3 && f[3].contains("[CURRENT]"));
        }
    }
    if (wpa(QStringLiteral("SCAN_RESULTS"), &r)) {
        const QList<QByteArray> lines = r.split('\n');
        for (int i = 1; i < lines.size(); ++i) {           // bssid / frequency / signal level / flags / ssid
            const QList<QByteArray> f = lines[i].split('\t');
            if (f.size() < 5 || f[4].isEmpty() || f[4].startsWith("\\x00")) continue;   // hidden: left out
            Net &n = find(QString::fromUtf8(f[4]));
            const int dbm = f[2].toInt();
            n.aps++;
            if (n.dbm && dbm <= n.dbm) continue;
            n.dbm = dbm ? dbm : -99;
            n.freq = f[1].toInt();
            n.flags = f[3];
            const QByteArray &fl = f[3];
            const bool psk = fl.contains("PSK"), sae = fl.contains("SAE");
            n.secure = psk ? 1 : sae ? 2 : (fl.contains("EAP") || fl.contains("WEP") || fl.contains("WPA")) ? 3 : 0;
        }
    }
    std::sort(nets.begin(), nets.end(), [](const Net &x, const Net &y) {
        if (x.current != y.current) return x.current;
        if (!x.dbm != !y.dbm) return x.dbm != 0;                // in range first
        if (x.dbm != y.dbm) return x.dbm > y.dbm;
        return x.ssid < y.ssid;
    });
    m_networks.clear();
    for (const Net &n : nets)
        m_networks.append(QVariantMap{
            { QStringLiteral("ssid"), n.ssid }, { QStringLiteral("name"), ssidText(n.ssid) },
            { QStringLiteral("dbm"), n.dbm }, { QStringLiteral("quality"), n.dbm ? wpa_quality(n.dbm) : -1 },
            { QStringLiteral("secure"), n.secure }, { QStringLiteral("id"), n.id },
            { QStringLiteral("current"), n.current }, { QStringLiteral("freq"), n.freq },
            { QStringLiteral("aps"), n.aps }, { QStringLiteral("flags"), QString::fromLatin1(n.flags) } });
}

// ---------------------------------------------------------------- details of one network

QString Wifi::channelText(int f, const QString &width)
{
    int ch = 0;
    QString band;
    if (f == 2484) { ch = 14; band = QStringLiteral("2.4 GHz"); }
    else if (f >= 2412 && f <= 2472) { ch = (f - 2407) / 5; band = QStringLiteral("2.4 GHz"); }
    else if (f >= 5160 && f <= 5885) { ch = (f - 5000) / 5; band = QStringLiteral("5 GHz"); }
    else if (f >= 5955 && f <= 7115) { ch = (f - 5950) / 5; band = QStringLiteral("6 GHz"); }
    if (f <= 0) return QString();
    QStringList parts;
    if (ch) parts << band << tr("channel %1").arg(ch);
    parts << tr("%1 MHz").arg(f);
    if (!width.isEmpty()) parts << tr("%1 wide").arg(width);
    return parts.join(QStringLiteral(" · "));
}

// scan flags ("[WPA2-PSK+SAE-CCMP][ESS]") → what the user knows it as
static QString securityText(const QString &fl)
{
    const bool sae = fl.contains(QLatin1String("SAE")), psk = fl.contains(QLatin1String("PSK"));
    if (sae && psk) return QStringLiteral("WPA2 / WPA3");
    if (sae) return QStringLiteral("WPA3");
    if (psk) return fl.contains(QLatin1String("WPA2")) || fl.contains(QLatin1String("RSN")) ? QStringLiteral("WPA2")
                                                                                         : QStringLiteral("WPA");
    if (fl.contains(QLatin1String("EAP"))) return Wifi::tr("WPA Enterprise (not supported)");
    if (fl.contains(QLatin1String("WEP"))) return Wifi::tr("WEP (not supported)");
    if (fl.contains(QLatin1String("OWE"))) return QStringLiteral("OWE");
    return Wifi::tr("Open");
}

// The default route's gateway of iface from /proc/net/route (Gateway: hex, network byte order as stored)
static QString gateway(const QString &iface)
{
    QFile f(env("B6_SYS", "") + QStringLiteral("/proc/net/route"));
    if (!f.open(QIODevice::ReadOnly)) return QString();
    for (const QByteArray &l : f.readAll().split('\n')) {
        const QList<QByteArray> c = l.simplified().split(' ');
        if (c.size() < 4 || QString::fromLatin1(c[0]) != iface || c[1] != "00000000") continue;
        bool ok = false;
        const quint32 g = c[2].toUInt(&ok, 16);
        if (!ok || !g) continue;
        return QStringLiteral("%1.%2.%3.%4").arg(g & 0xff).arg((g >> 8) & 0xff).arg((g >> 16) & 0xff).arg(g >> 24);
    }
    return QString();
}

// The DNS servers in use: systemd-resolved's list of uplink servers; else resolv.conf itself
static QString dnsServers()
{
    for (const char *p : { "/run/systemd/resolve/resolv.conf", "/etc/resolv.conf" }) {
        QFile f(env("B6_SYS", "") + QLatin1String(p));
        if (!f.open(QIODevice::ReadOnly)) continue;
        QStringList out;
        for (const QByteArray &l : f.readAll().split('\n')) {
            const QList<QByteArray> c = l.simplified().split(' ');
            if (c.size() >= 2 && c[0] == "nameserver" && !out.contains(QString::fromLatin1(c[1])))
                out << QString::fromLatin1(c[1]);
        }
        if (!out.isEmpty()) return out.mid(0, 3).join(QStringLiteral(", "));
    }
    return QString();
}

QVariantList Wifi::details(const QString &ssid)
{
    QVariantList out;
    auto add = [&out](const QString &k, const QString &v) { if (!v.isEmpty()) out.append(QVariant(QStringList{ k, v })); };
    QVariantMap n;
    for (const QVariant &v : m_networks)
        if (v.toMap().value(QStringLiteral("ssid")).toString() == ssid) n = v.toMap();
    if (n.isEmpty()) return out;
    auto signal = [](int dbm) { return dbm < 0 ? tr("%1 dBm (%2 %)").arg(dbm).arg(wpa_quality(dbm)) : QString(); };
    if (!n.value(QStringLiteral("current")).toBool()) {
        add(tr("Signal"), signal(n.value(QStringLiteral("dbm")).toInt()));
        add(tr("Channel"), channelText(n.value(QStringLiteral("freq")).toInt()));
        if (n.value(QStringLiteral("secure")).toInt() >= 0) add(tr("Security"), securityText(n.value(QStringLiteral("flags")).toString()));
        if (n.value(QStringLiteral("aps")).toInt() > 1) add(tr("Access points"), QString::number(n.value(QStringLiteral("aps")).toInt()));
        return out;
    }
    QByteArray st, sp;
    wpa(QStringLiteral("STATUS"), &st);
    if (!wpa(QStringLiteral("SIGNAL_POLL"), &sp) || sp.startsWith("FAIL")) sp.clear();
    const int rssi = field(sp, "RSSI").toInt();
    add(tr("Signal"), signal(rssi < 0 ? rssi : n.value(QStringLiteral("dbm")).toInt()));
    const int speed = field(sp, "LINKSPEED").toInt();
    if (speed > 0) add(tr("Link speed"), tr("%1 Mbit/s").arg(speed));
    int freq = field(st, "freq").toInt();
    if (freq <= 0) freq = field(sp, "FREQUENCY").toInt();
    add(tr("Channel"), channelText(freq, field(sp, "WIDTH")));
    const QString gen = field(st, "wifi_generation");
    if (!gen.isEmpty()) add(tr("Standard"), QStringLiteral("Wi-Fi %1").arg(gen));
    QString km = field(st, "key_mgmt");
    const QString cipher = field(st, "pairwise_cipher");
    if (km == QLatin1String("NONE")) km = tr("Open");
    else if (km == QLatin1String("SAE")) km = QStringLiteral("WPA3 (SAE)");
    if (!km.isEmpty() && !cipher.isEmpty() && cipher != QLatin1String("NONE")) km += QStringLiteral(" · ") + cipher;
    add(tr("Security"), km);
    const QString ifn = env("B6_WIFI_IF", "wlan0");
    QStringList v4, v6;
    for (const QNetworkAddressEntry &e : QNetworkInterface::interfaceFromName(ifn).addressEntries()) {
        if (e.ip().protocol() == QAbstractSocket::IPv4Protocol)
            v4 << QStringLiteral("%1/%2").arg(e.ip().toString()).arg(e.prefixLength());
        else if (e.ip().protocol() == QAbstractSocket::IPv6Protocol) {
            QHostAddress a = e.ip();
            a.setScopeId(QString());
            if (e.ip().isLinkLocal()) v6.append(a.toString()); else v6.prepend(a.toString());
        }
    }
    if (v4.isEmpty() && !field(st, "ip_address").isEmpty()) v4 << field(st, "ip_address");
    add(tr("IP address"), v4.join(QStringLiteral(", ")));
    add(tr("Gateway"), gateway(ifn));
    add(tr("DNS"), dnsServers());
    add(tr("IPv6 address"), v6.value(0));
    add(tr("Access point"), field(st, "bssid").toUpper());
    add(tr("This device"), field(st, "address").toUpper());
    add(tr("Country"), m_country);
    return out;
}

void Wifi::setOn(bool on)
{
    if (m_want >= 0 || on == m_on) { update(); return; }
    m_want = on;
    m_message.clear();
    QProcess::startDetached(env("B6_SYSTEMCTL", "systemctl"),
                            { on ? QStringLiteral("start") : QStringLiteral("stop"), QStringLiteral("b6-wifi.service") });
    emit changed();
}

void Wifi::scan()
{
    if (wpaOk(QStringLiteral("SCAN")) || m_up) m_scanUntil = now() + 5;
    emit changed();
}

void Wifi::clearMessage()
{
    m_message.clear();
    emit changed();
}

bool Wifi::connectTo(int index, const QString &password)
{
    if (m_pending >= 0 || index < 0 || index >= m_networks.size()) return false;
    const QVariantMap n = m_networks[index].toMap();
    const int secure = n.value(QStringLiteral("secure")).toInt();
    int id = n.value(QStringLiteral("id")).toInt();
    m_message.clear();
    m_pendingNew = false;
    m_pendingSsid = n.value(QStringLiteral("name")).toString();
    auto fail = [this](const QString &msg) { m_message = msg; emit changed(); return false; };
    if (secure == 3) return fail(tr("This network's security (enterprise or WEP) is not supported here."));
    if (id < 0) {
        const bool needPw = secure == 1 || secure == 2;
        if (needPw) {
            if (password.size() < 8 || password.size() > 63) return fail(tr("The password has 8 to 63 characters."));
            for (const QChar c : password)
                if (c.unicode() < 32 || c.unicode() > 126)
                    return fail(tr("The password may only contain the letters A–Z, digits and ASCII signs."));
        }
        unsigned char raw[32];
        char hex[65];
        const int len = wpa_ssid_decode(n.value(QStringLiteral("ssid")).toString().toUtf8().constData(), raw);
        QByteArray r;
        if (len <= 0 || !wpa(QStringLiteral("ADD_NETWORK"), &r) || r.isEmpty() || !QChar(r[0]).isDigit())
            return fail(tr("wpa_supplicant did not add the network."));
        id = r.trimmed().toInt();
        m_pendingNew = true;
        wpa_hex(raw, len, hex);
        bool ok = wpaOk(QStringLiteral("SET_NETWORK %1 ssid %2").arg(id).arg(QLatin1String(hex)));
        if (needPw) {
            QString pc = QStringLiteral("SET_NETWORK %1 psk \"%2\"").arg(id).arg(password);   // only in this request
            ok = ok && wpaOk(pc);
            pc.fill(QLatin1Char(' '));
            // newest method both sides support: SAE (WPA3) over PSK-SHA256 over PSK; PMF optional, required for
            // SAE-only networks
            ok = ok && wpaOk(QStringLiteral("SET_NETWORK %1 key_mgmt SAE WPA-PSK WPA-PSK-SHA256").arg(id));
            ok = ok && wpaOk(QStringLiteral("SET_NETWORK %1 ieee80211w %2").arg(id).arg(secure == 2 ? 2 : 1));
        } else {
            ok = ok && wpaOk(QStringLiteral("SET_NETWORK %1 key_mgmt NONE").arg(id));
        }
        if (!ok) {
            wpaOk(QStringLiteral("REMOVE_NETWORK %1").arg(id));
            return fail(tr("wpa_supplicant refused the settings."));
        }
    }
    if (!wpaOk(QStringLiteral("SELECT_NETWORK %1").arg(id))) return fail(tr("wpa_supplicant did not switch."));
    m_pending = id;
    m_pendingUntil = now() + 25;
    update();
    return true;
}

void Wifi::forget(int index)
{
    if (index < 0 || index >= m_networks.size()) return;
    const QVariantMap n = m_networks[index].toMap();
    const int id = n.value(QStringLiteral("id")).toInt();
    if (id < 0) return;
    wpaOk(QStringLiteral("REMOVE_NETWORK %1").arg(id));
    wpaOk(QStringLiteral("SAVE_CONFIG"));
    m_message = tr("Forgot %1").arg(n.value(QStringLiteral("name")).toString());
    update();
}

// "country: DE (configured)" / "country: DE (automatic)"
void Wifi::readCountry()
{
    QByteArray r;
    m_helper->call({ QStringLiteral("country") }, &r);
    for (const QByteArray &l : r.split('\n'))
        if (l.startsWith("country: ")) {
            const QList<QByteArray> f = l.mid(9).split(' ');
            m_country = QString::fromLatin1(f.value(0));
            m_countryAuto = !l.contains("(configured)");
        }
    emit countryChanged();
}

void Wifi::setCountry(const QString &code)
{
    m_helper->call({ QStringLiteral("country"), code });
    readCountry();
}

// "network: off" / "network: on"
void Wifi::readUsbNet()
{
    QByteArray r;
    m_helper->call({ QStringLiteral("usbnet") }, &r);
    m_usbNet = r.contains("network: on");
    emit usbNetChanged();
}

void Wifi::setUsbNet(bool on)
{
    m_helper->call({ QStringLiteral("usbnet"), on ? QStringLiteral("on") : QStringLiteral("off") });
    readUsbNet();
}

// "powersave: off" / "powersave: on (active)" / "powersave: on (restart needed)"
void Wifi::readPowerSave()
{
    QByteArray r;
    m_helper->call({ QStringLiteral("powersave") }, &r);
    m_powerSave = r.contains("powersave: on");
    emit powerSaveChanged();
}

void Wifi::setPowerSave(bool on)
{
    QByteArray r;
    m_helper->call({ QStringLiteral("powersave"), on ? QStringLiteral("on") : QStringLiteral("off") }, &r);
    m_powerSave = r.contains("powersave: on");
    emit powerSaveChanged();
    // the driver takes the switch only when WiFi starts
    if (r.contains("(restart needed)") && m_on && m_want < 0) {
        QProcess::startDetached(env("B6_SYSTEMCTL", "systemctl"),
                                { QStringLiteral("restart"), QStringLiteral("b6-wifi.service") });
        m_message.clear();
        emit changed();
    }
}

QVariantList Wifi::countries() const
{
    QVariantList out;
    QFile f(env("B6_ZONEINFO", "/usr/share/zoneinfo") + QStringLiteral("/iso3166.tab"));
    if (!f.open(QIODevice::ReadOnly)) return out;
    for (const QByteArray &l : f.readAll().split('\n')) {
        if (l.isEmpty() || l.startsWith('#')) continue;
        const int t = l.indexOf('\t');
        if (t == 2) out.append(QVariant(QStringList{ QString::fromLatin1(l.left(2)), QString::fromUtf8(l.mid(3)) }));
    }
    std::sort(out.begin(), out.end(), [](const QVariant &a, const QVariant &b) {
        return a.toStringList().value(1) < b.toStringList().value(1);
    });
    return out;
}
