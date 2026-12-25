#include "bluetooth.h"

#include <QDBusArgument>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QDBusVariant>
#include <QDateTime>
#include <QFile>
#include <QProcess>
#include <algorithm>

static const QString BLUEZ = QStringLiteral("org.bluez");
static const QString AGENT = QStringLiteral("/b6/agent");
static constexpr const char *ADAPTER1 = "org.bluez.Adapter1", *DEVICE1 = "org.bluez.Device1",
                            *MANAGER1 = "org.bluez.AgentManager1", *PROPS = "org.freedesktop.DBus.Properties",
                            *OBJECTS = "org.freedesktop.DBus.ObjectManager";
static constexpr int SEARCH_MS = 30000, PAIR_MS = 90000, CONNECT_MS = 30000;

using Interfaces = QMap<QString, QVariantMap>;
using Objects = QMap<QDBusObjectPath, Interfaces>;

static QDBusConnection openBus()
{
    const QString a = qEnvironmentVariable("B6_BT_BUS");
    return a.isEmpty() ? QDBusConnection::systemBus() : QDBusConnection::connectToBus(a, QStringLiteral("b6bt"));
}

Bluetooth::Bluetooth(QObject *parent) : QObject(parent), m_bus(openBus()), m_agent(new BluetoothAgent(this))
{
    qDBusRegisterMetaType<Interfaces>();
    qDBusRegisterMetaType<Objects>();
    m_bus.registerObject(AGENT, m_agent, QDBusConnection::ExportAllSlots);
    const QString any;
    m_bus.connect(BLUEZ, any, QLatin1String(PROPS), QStringLiteral("PropertiesChanged"), this, SLOT(onSignal()));
    m_bus.connect(BLUEZ, any, QLatin1String(OBJECTS), QStringLiteral("InterfacesAdded"), this, SLOT(onSignal()));
    m_bus.connect(BLUEZ, any, QLatin1String(OBJECTS), QStringLiteral("InterfacesRemoved"), this, SLOT(onSignal()));
    auto *w = new QDBusServiceWatcher(BLUEZ, m_bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(w, &QDBusServiceWatcher::serviceOwnerChanged, this, [this] {   // a new BlueZ does not know the agent
        m_agentDone = false;
        m_adapter.clear();
        onSignal();
    });
    m_poll.setInterval(1000);
    connect(&m_poll, &QTimer::timeout, this, &Bluetooth::update);
    m_soon.setInterval(400);
    m_soon.setSingleShot(true);
    connect(&m_soon, &QTimer::timeout, this, &Bluetooth::read);
    m_idle.setInterval(500);
    m_idle.setSingleShot(true);
    connect(&m_idle, &QTimer::timeout, this, [this] { if (!m_users) setActive(false); });
    m_searchEnd.setInterval(SEARCH_MS);
    m_searchEnd.setSingleShot(true);
    connect(&m_searchEnd, &QTimer::timeout, this, [this] { stopSearch(); emit changed(); });
}

QDBusPendingCallWatcher *Bluetooth::call(const QString &path, const char *iface, const char *method,
                                         const QVariantList &args, int timeout)
{
    QDBusMessage m = QDBusMessage::createMethodCall(BLUEZ, path, QLatin1String(iface), QLatin1String(method));
    m.setAutoStartService(false);                    // BlueZ comes with hci0, never through a request
    m.setArguments(args);
    auto *w = new QDBusPendingCallWatcher(m_bus.asyncCall(m, timeout), this);
    connect(w, &QDBusPendingCallWatcher::finished, w, &QObject::deleteLater);
    return w;
}

void Bluetooth::setProperty(const QString &path, const char *iface, const char *name, const QVariant &value)
{
    call(path, PROPS, "Set", { QLatin1String(iface), QLatin1String(name), QVariant::fromValue(QDBusVariant(value)) });
}

void Bluetooth::enter()
{
    m_users++;
    m_idle.stop();
    m_message.clear();
    setActive(true);
    emit changed();
}

void Bluetooth::leave()
{
    if (--m_users <= 0) { m_users = 0; m_idle.start(); }
}

void Bluetooth::setActive(bool a)
{
    if (a == m_active) return;
    m_active = a;
    if (a) {
        m_searchFirst = true;
        update();
        read();
        m_poll.start();
        return;
    }
    m_poll.stop();
    if (m_pairing) cancel();
    stopSearch();
    if (m_agentDone)
        call(QStringLiteral("/org/bluez"), MANAGER1, "UnregisterAgent", { QVariant::fromValue(QDBusObjectPath(AGENT)) });
    m_agentDone = false;
}

void Bluetooth::onSignal()
{
    if (m_active && !m_soon.isActive()) m_soon.start();
}

// on/off (every second while a page is shown); the devices are read when BlueZ reports a change
void Bluetooth::update()
{
    const bool on = QFile::exists(qEnvironmentVariable("B6_SYS") + QStringLiteral("/sys/class/bluetooth/hci0"));
    const bool was = m_on;
    const int want = m_want;
    m_on = on;
    if (m_want >= 0 && int(on) == m_want) m_want = -1;
    if (m_want >= 0 && QDateTime::currentMSecsSinceEpoch() > m_wantUntil) {
        m_message = m_want ? tr("Bluetooth did not start.") : tr("Bluetooth could not be switched off.");
        m_want = -1;
    }
    if (!on && (was || !m_devices.isEmpty())) {
        m_adapter.clear();
        m_devices.clear();
        m_seen.clear();
        m_searchEnd.stop();
        if (!m_working.isEmpty()) finish(QString());
    }
    if (on && m_adapter.isEmpty()) onSignal();
    if (on != was || want != m_want) emit changed();
}

void Bluetooth::setOn(bool on)
{
    if (m_want >= 0) return;
    m_want = on;
    m_wantUntil = QDateTime::currentMSecsSinceEpoch() + 15000;
    m_message.clear();
    m_searchFirst = on;
    const QString ctl = qEnvironmentVariable("B6_SYSTEMCTL");
    // restart: also when the unit counts as started but the chip is off
    QProcess::startDetached(ctl.isEmpty() ? QStringLiteral("systemctl") : ctl,
                            { on ? QStringLiteral("restart") : QStringLiteral("stop"), QStringLiteral("b6-bluetooth.service") });
    emit changed();
}

void Bluetooth::read()
{
    if (!m_on) return;
    if (m_reading) { m_again = true; return; }
    m_reading = true;
    connect(call(QStringLiteral("/"), OBJECTS, "GetManagedObjects"), &QDBusPendingCallWatcher::finished, this,
            [this](QDBusPendingCallWatcher *w) {
        m_reading = false;
        if (m_on && !w->isError()) parse(w->reply());
        if (m_again) { m_again = false; onSignal(); }
    });
}

void Bluetooth::parse(const QDBusMessage &reply)
{
    const Objects objects = qdbus_cast<Objects>(reply.arguments().value(0));
    QString adapter;
    QVariantList paired, found;
    QStringList seen;
    for (auto it = objects.begin(); it != objects.end(); ++it) {
        const QString path = it.key().path();
        if (it->contains(QLatin1String(ADAPTER1)) && adapter.isEmpty() &&
            it->value(QLatin1String(ADAPTER1)).value(QStringLiteral("Powered")).toBool())
            adapter = path;
        if (!it->contains(QLatin1String(DEVICE1))) continue;
        const QVariantMap d = it->value(QLatin1String(DEVICE1));
        const bool isPaired = d.value(QStringLiteral("Paired")).toBool();
        const QString name = d.value(QStringLiteral("Name")).toString().simplified();
        if (name.isEmpty() && !isPaired) continue;
        const QVariantMap b = it->value(QStringLiteral("org.bluez.Battery1"));
        const QVariantMap e = {
            { QStringLiteral("path"), path },
            { QStringLiteral("name"), name.isEmpty() ? d.value(QStringLiteral("Address")).toString() : name },
            { QStringLiteral("address"), d.value(QStringLiteral("Address")) },
            { QStringLiteral("type"), d.value(QStringLiteral("Icon")).toString() },
            { QStringLiteral("paired"), isPaired },
            { QStringLiteral("connected"), d.value(QStringLiteral("Connected")).toBool() },
            { QStringLiteral("battery"), b.contains(QStringLiteral("Percentage"))
                                             ? b.value(QStringLiteral("Percentage")).toInt() : -1 },
        };
        if (isPaired) {
            paired << e;
        } else {
            found << e;
            seen << path;
        }
    }
    m_seen.removeIf([&seen](const QString &p) { return !seen.contains(p); });
    for (const QString &p : std::as_const(seen))
        if (!m_seen.contains(p)) m_seen << p;
    std::stable_sort(paired.begin(), paired.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value(QStringLiteral("name")).toString().localeAwareCompare(
                   b.toMap().value(QStringLiteral("name")).toString()) < 0;
    });
    std::stable_sort(found.begin(), found.end(), [this](const QVariant &a, const QVariant &b) {
        return m_seen.indexOf(a.toMap().value(QStringLiteral("path")).toString()) <
               m_seen.indexOf(b.toMap().value(QStringLiteral("path")).toString());
    });
    const QVariantList all = paired + found;
    const bool same = all == m_devices && adapter == m_adapter;
    m_adapter = adapter;
    m_devices = all;
    if (!adapter.isEmpty()) {
        registerAgent();
        if (m_searchFirst) {
            m_searchFirst = false;
            if (paired.isEmpty()) search();
        }
    }
    if (!same) emit changed();
}

void Bluetooth::registerAgent()
{
    if (m_agentDone || !m_active) return;
    m_agentDone = true;
    const QVariant path = QVariant::fromValue(QDBusObjectPath(AGENT));
    const QString mgr = QStringLiteral("/org/bluez");
    connect(call(mgr, MANAGER1, "RegisterAgent", { path, QStringLiteral("DisplayYesNo") }),
            &QDBusPendingCallWatcher::finished, this, [](QDBusPendingCallWatcher *w) {
        if (w->isError()) qWarning("b6-settings: Bluetooth agent: %s", qPrintable(w->error().name()));
    });
    call(mgr, MANAGER1, "RequestDefaultAgent", { path });
}

void Bluetooth::search()
{
    if (!ready() || searching() || !m_working.isEmpty()) return;
    m_message.clear();
    m_searchEnd.start();
    connect(call(m_adapter, ADAPTER1, "StartDiscovery"), &QDBusPendingCallWatcher::finished, this,
            [this](QDBusPendingCallWatcher *w) {
        if (!w->isError() || w->error().name() == QLatin1String("org.bluez.Error.InProgress")) return;
        m_searchEnd.stop();
        m_message = tr("The search did not start.");
        emit changed();
    });
    emit changed();
}

void Bluetooth::stopSearch()
{
    if (!m_searchEnd.isActive() && !m_active) return;
    m_searchEnd.stop();
    if (!m_adapter.isEmpty()) call(m_adapter, ADAPTER1, "StopDiscovery");    // an error when none runs: ignored
}

QString Bluetooth::nameOf(const QString &path) const
{
    for (const QVariant &v : m_devices)
        if (v.toMap().value(QStringLiteral("path")).toString() == path) return v.toMap().value(QStringLiteral("name")).toString();
    return QString();
}

void Bluetooth::clearCode()
{
    m_code.clear();
    m_codeKind.clear();
    m_confirm = QDBusMessage();
}

void Bluetooth::finish(const QString &message)
{
    if (m_pairing && !m_adapter.isEmpty()) setProperty(m_adapter, ADAPTER1, "Pairable", false);
    clearCode();
    m_pairing = false;
    m_working.clear();
    m_message = message;
    emit changed();
    onSignal();
}

void Bluetooth::pair(const QString &path)
{
    if (!ready() || !m_working.isEmpty()) return;
    stopSearch();
    m_message.clear();
    m_working = path;
    m_pairing = true;
    m_canceled = false;
    emit changed();
    setProperty(m_adapter, ADAPTER1, "Pairable", true);
    connect(call(path, DEVICE1, "Pair", {}, PAIR_MS), &QDBusPendingCallWatcher::finished, this,
            [this, path](QDBusPendingCallWatcher *w) {
        if (m_working != path || !m_pairing) return;               // Bluetooth went off meanwhile
        const QString e = w->isError() ? w->error().name() : QString();
        if (!e.isEmpty() && !e.endsWith(QLatin1String(".AlreadyExists"))) {
            finish(m_canceled ? tr("Pairing cancelled.")
                   : e.contains(QLatin1String("Authentication")) ? tr("The device did not accept the pairing.")
                   : tr("Pairing failed. Is the device in pairing mode and close by?"));
            return;
        }
        setProperty(path, DEVICE1, "Trusted", true);
        setProperty(m_adapter, ADAPTER1, "Pairable", false);
        clearCode();
        m_pairing = false;
        doConnect(path, 2);
    });
}

void Bluetooth::connectTo(const QString &path)
{
    if (!ready() || !m_working.isEmpty()) return;
    stopSearch();
    m_message.clear();
    doConnect(path, 2);
}

void Bluetooth::doConnect(const QString &path, int tries)
{
    m_working = path;
    emit changed();
    connect(call(path, DEVICE1, "Connect", {}, CONNECT_MS), &QDBusPendingCallWatcher::finished, this,
            [this, path, tries](QDBusPendingCallWatcher *w) {
        if (m_working != path) return;
        if (!w->isError() || w->error().name().endsWith(QLatin1String(".AlreadyConnected"))) finish(QString());
        else if (tries > 1) doConnect(path, tries - 1);
        else finish(tr("No connection. Is the device switched on and close by?"));
    });
}

void Bluetooth::disconnectFrom(const QString &path)
{
    if (ready() && m_working.isEmpty()) call(path, DEVICE1, "Disconnect");
}

void Bluetooth::remove(const QString &path)
{
    if (!ready() || !m_working.isEmpty()) return;
    connect(call(m_adapter, ADAPTER1, "RemoveDevice", { QVariant::fromValue(QDBusObjectPath(path)) }),
            &QDBusPendingCallWatcher::finished, this, [this, path](QDBusPendingCallWatcher *w) {
        if (w->isError()) m_message = tr("The device could not be removed.");
        else emit removed(path);
        emit changed();
        onSignal();
    });
}

void Bluetooth::confirm(bool yes)
{
    if (m_confirm.type() != QDBusMessage::MethodCallMessage) return;
    if (!yes) m_canceled = true;
    m_bus.send(yes ? m_confirm.createReply()
                   : m_confirm.createErrorReply(QStringLiteral("org.bluez.Error.Rejected"), QStringLiteral("codes differ")));
    clearCode();
    emit changed();
}

void Bluetooth::cancel()
{
    if (!m_pairing) return;
    m_canceled = true;
    if (!m_working.isEmpty()) call(m_working, DEVICE1, "CancelPairing");
}

// ---- agent ----
bool BluetoothAgent::ours(const QDBusObjectPath &device)
{
    if (m_bt->m_pairing && device.path() == m_bt->m_working) return true;
    sendErrorReply(QStringLiteral("org.bluez.Error.Rejected"), QStringLiteral("not being paired here"));
    return false;
}

void BluetoothAgent::show(const QString &kind, const QString &code)
{
    if (m_bt->m_codeKind == kind && m_bt->m_code == code) return;
    m_bt->m_codeKind = kind;
    m_bt->m_code = code;
    emit m_bt->changed();
}

static QString six(uint passkey) { return QStringLiteral("%1").arg(passkey, 6, 10, QLatin1Char('0')); }

void BluetoothAgent::Release() { m_bt->m_agentDone = false; }

// old devices without a display or keys (mice, headphones) use the fixed code 0000
QString BluetoothAgent::RequestPinCode(const QDBusObjectPath &device)
{
    return ours(device) ? QStringLiteral("0000") : QString();
}

void BluetoothAgent::DisplayPinCode(const QDBusObjectPath &device, const QString &pin)
{
    if (ours(device)) show(QStringLiteral("type"), pin);
}

uint BluetoothAgent::RequestPasskey(const QDBusObjectPath &)         // not asked for with DisplayYesNo
{
    sendErrorReply(QStringLiteral("org.bluez.Error.Rejected"), QStringLiteral("no input"));
    return 0;
}

void BluetoothAgent::DisplayPasskey(const QDBusObjectPath &device, uint passkey, ushort)
{
    if (ours(device)) show(QStringLiteral("type"), six(passkey));
}

void BluetoothAgent::RequestConfirmation(const QDBusObjectPath &device, uint passkey)
{
    if (!ours(device)) return;
    setDelayedReply(true);                                           // answered by Bluetooth::confirm
    m_bt->m_confirm = message();
    show(QStringLiteral("confirm"), six(passkey));
}

void BluetoothAgent::RequestAuthorization(const QDBusObjectPath &device) { ours(device); }

void BluetoothAgent::AuthorizeService(const QDBusObjectPath &device, const QString &) { ours(device); }

void BluetoothAgent::Cancel()
{
    m_bt->clearCode();
    emit m_bt->changed();
}
