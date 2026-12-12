#include "launcher.h"
#include "einkd_proto.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUrl>

#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

// Default categories (B6 app ids = app file names without the sort prefix); used until the config has
// "categories".
const QList<QPair<QString, QStringList>> kDefaultCategories = {
    {"Reading", {"koreader"}},
    {"Tools",   {"terminal"}},
    {"System",  {"settings"}},
};
const QString kOther = QStringLiteral("Other");

const QStringList kDefaultDock = {"koreader", "terminal", "settings", "apps"};

QString readText(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.read(4 * 1024 * 1024));
}

QStringList toStringList(const QJsonValue &v, const QStringList &fallback)
{
    if (!v.isArray())
        return fallback;
    QStringList out;
    for (const auto &e : v.toArray())
        if (e.isString())
            out << e.toString();
    return out;
}

QString env(const char *k, const char *d)
{
    const QString v = qEnvironmentVariable(k);
    return v.isEmpty() ? QString::fromLatin1(d) : v;
}

// One einkd control request on its own connection (as b6-system's Actions::ctl); returns the status, -1 if
// einkd did not answer.
int einkdCtl(int op, int arg, QByteArray *reply = nullptr)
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
    strncpy(h.name, "b6-launcher", sizeof h.name - 1);
    einkd_ctl c = {};
    c.h = { EINKD_MAGIC2, EINKD_CTL, sizeof c };
    c.op = uint16_t(op);
    c.arg = uint16_t(arg);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0 &&
        send(fd, &h, sizeof h, MSG_NOSIGNAL) == sizeof h && send(fd, &c, sizeof c, MSG_NOSIGNAL) == sizeof c) {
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

} // namespace

Launcher::Launcher(QString dataDir, QObject *parent)
    : QObject(parent), m_dataDir(std::move(dataDir))
{
    QDir().mkpath(iconDir());
    m_statusTimer.setSingleShot(true);
    connect(&m_statusTimer, &QTimer::timeout, this, [this] {
        m_starting = false;
        m_status.clear();
        emit statusChanged();
    });
    reload();
    refreshReading();
}

// The B6 app list: one file per app in /usr/share/b6/apps (env B6_APPS), *.app sorted by name, lines
// key=value: name (title), exec (/bin/sh -c when not running), client (einkd client name of the running app),
// symbol (Material Symbols code point, hex; the LVGL UI's icon= is ignored). Id: file name without the
// ".app" and a leading "NN-" sort prefix.
void Launcher::discoverApps()
{
    m_apps.clear();
    const QDir dir(env("B6_APPS", "/usr/share/b6/apps"));
    for (const QFileInfo &fi : dir.entryInfoList({QStringLiteral("*.app")}, QDir::Files, QDir::Name)) {
        QString id = fi.completeBaseName();
        id.remove(QRegularExpression(QStringLiteral("^\\d+-")));
        QVariantMap e{{"id", id}};
        for (const QString &line : readText(fi.absoluteFilePath()).split(QLatin1Char('\n'))) {
            const int eq = line.indexOf(QLatin1Char('='));
            if (eq <= 0 || line.startsWith(QLatin1Char('#')))
                continue;
            const QString k = line.left(eq).trimmed(), v = line.mid(eq + 1).trimmed();
            if (k == QLatin1String("name")) e.insert("title", v);
            else if (k == QLatin1String("exec")) e.insert("exec", v);
            else if (k == QLatin1String("client")) e.insert("client", v);
            else if (k == QLatin1String("symbol")) e.insert("symbol", v);
        }
        if (!e.value("title").toString().isEmpty())
            m_apps.insert(id, e);
    }
    m_apps.insert("apps", {{"id", "apps"}, {"title", "All apps"}, {"special", true}, {"symbol", "e5c3"}});
}

void Launcher::reload()
{
    discoverApps();

    QJsonObject cfg;
    QFile f(configPath());
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError err;
        const auto doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (doc.isObject())
            cfg = doc.object();
        else
            qWarning() << "config" << configPath() << "invalid:" << err.errorString() << "- using defaults";
    }

    // Own app entries: {"id": {"title": "...", "exec": "...", "client": "...", "symbol": "e8b8"}}
    const QJsonObject custom = cfg.value("apps").toObject();
    for (auto it = custom.begin(); it != custom.end(); ++it) {
        const QJsonObject o = it.value().toObject();
        if (o.value("exec").toString().isEmpty())
            continue;
        m_apps.insert(it.key(), {{"id", it.key()}, {"title", o.value("title").toString(it.key())},
                                 {"exec", o.value("exec").toString()}, {"client", o.value("client").toString()},
                                 {"symbol", o.value("symbol").toString()}});
    }

    const QStringList dockIds = toStringList(cfg.value("dock"), kDefaultDock);
    m_widgetOptions = cfg.value("widgets").toObject().toVariantMap();
    const QStringList hidden = toStringList(cfg.value("hidden"), {});
    m_showDate = cfg.value("show_date").toBool(false);   // the clock widget shows the date
    m_bootApp = cfg.value("boot_app").toString();

    // Icons: {"id": {"normal": "/path.png", "pressed": "/path.png"}} or {"id": "/path.png"}.
    {
        QMutexLocker lock(&m_iconMutex);
        m_iconFiles.clear();
        const QJsonObject icons = cfg.value("icons").toObject();
        for (auto it = icons.begin(); it != icons.end(); ++it) {
            const QJsonValue v = it.value();
            if (v.isString())
                m_iconFiles.insert(it.key(), {v.toString(), {}});
            else
                m_iconFiles.insert(it.key(), {v.toObject().value("normal").toString(),
                                              v.toObject().value("pressed").toString()});
        }
        ++m_iconRev;
    }

    auto build = [this](const QStringList &ids) {
        QVariantList out;
        for (const QString &id : ids) {
            const QVariantMap e = appEntry(id);
            if (!e.isEmpty())
                out << decorate(e);
        }
        return out;
    };
    m_dock = build(dockIds);
    QStringList all, everything;
    for (const auto &a : std::as_const(m_apps))
        if (!a.value("special").toBool()) {
            everything << a.value("id").toString();
            if (!hidden.contains(a.value("id").toString()))
                all << a.value("id").toString();
        }
    m_allApps = build(all);
    m_allAppsWithHidden.clear();
    for (const QVariant &v : build(everything)) {
        QVariantMap e = v.toMap();
        e.insert("hidden", hidden.contains(e.value("id").toString()));
        m_allAppsWithHidden << e;
    }
    auto byTitle = [](const QVariant &a, const QVariant &b) {
        return a.toMap().value("title").toString().compare(b.toMap().value("title").toString(),
                                                           Qt::CaseInsensitive) < 0;
    };
    std::sort(m_allAppsWithHidden.begin(), m_allAppsWithHidden.end(), byTitle);
    std::sort(m_allApps.begin(), m_allApps.end(), byTitle);

    // Categories: [{"name": "...", "apps": ["id", ...]}]; visible apps only, sorted by title.
    QList<QPair<QString, QStringList>> cats;
    if (cfg.value("categories").isArray()) {
        for (const auto &v : cfg.value("categories").toArray()) {
            const QJsonObject o = v.toObject();
            const QString name = o.value("name").toString().trimmed();
            if (!name.isEmpty() && name != kOther)
                cats << qMakePair(name, toStringList(o.value("apps"), {}));
        }
    } else {
        cats = kDefaultCategories;
    }
    m_categories.clear();
    QSet<QString> placed;
    auto catEntries = [&](const QStringList &ids) {
        QVariantList out;
        for (const QVariant &v : std::as_const(m_allApps)) {
            const QString id = v.toMap().value("id").toString();
            if (ids.contains(id) && !placed.contains(id)) {
                out << v;
                placed.insert(id);
            }
        }
        return out;
    };
    for (const auto &c : std::as_const(cats))
        m_categories << QVariantMap{{"name", c.first}, {"apps", catEntries(c.second)}};
    QStringList rest;
    for (const QVariant &v : std::as_const(m_allApps))
        rest << v.toMap().value("id").toString();
    const QVariantList other = catEntries(rest);
    if (!other.isEmpty())
        m_categories << QVariantMap{{"name", kOther}, {"apps", other}};

    // Home page layout. "home": {"columns", "rows", "items": [{"widget"|"app", "col", "row", "cols", "rows"}]}.
    const QJsonObject home = cfg.value("home").toObject();
    m_homeItems.clear();
    auto place = [this](QVariantMap e, int col, int row, int cols, int rows) {
        col = qBound(0, col, m_homeColumns - 1);
        row = qBound(0, row, m_homeRows - 1);
        e.insert("col", col);
        e.insert("row", row);
        e.insert("cols", qBound(1, cols, m_homeColumns - col));
        e.insert("rows", qBound(1, rows, m_homeRows - row));
        m_homeItems << e;
    };
    if (home.contains("items")) {
        m_homeColumns = qBound(1, home.value("columns").toInt(4), 8);
        m_homeRows = qBound(1, home.value("rows").toInt(6), 12);
        for (const auto &v : home.value("items").toArray()) {
            const QJsonObject o = v.toObject();
            QVariantMap e;
            if (o.contains("widget")) {
                const QString w = o.value("widget").toString();
                static const QStringList known{"continue_reading", "clock_analog", "clock_digital", "weather"};
                if (!known.contains(w)) {
                    qWarning() << "unknown widget" << w;
                    continue;
                }
                e.insert("widget", w);
            } else {
                e = appEntry(o.value("app").toString());
                if (e.isEmpty())
                    continue;
                e = decorate(e);
            }
            place(e, o.value("col").toInt(), o.value("row").toInt(),
                  o.value("cols").toInt(1), o.value("rows").toInt(1));
        }
    } else {   // default: last book, clock and weather, the apps below
        m_homeColumns = 4;
        m_homeRows = 6;
        place({{"widget", "continue_reading"}}, 0, 0, 4, 2);
        place({{"widget", "clock_digital"}}, 0, 2, 2, 2);
        place({{"widget", "weather"}}, 2, 2, 2, 2);
        int i = 0;
        for (const QVariant &v : std::as_const(m_allApps)) {
            if (4 + i / m_homeColumns >= m_homeRows)
                break;
            place(v.toMap(), i % m_homeColumns, 4 + i / m_homeColumns, 1, 1);
            ++i;
        }
    }
    qInfo() << "apps:" << m_apps.size() << "dock:" << m_dock.size() << "home items:" << m_homeItems.size();
    emit changed();
}

QVariantMap Launcher::appEntry(const QString &id) const
{
    const QVariantMap e = m_apps.value(id);
    if (e.isEmpty())
        qWarning() << "unknown app id" << id;
    return e;
}

// KOReader's b6home plugin: /var/lib/b6/lastbook (path=, title=, author=, percent= 0..100) and the cover
// next to it as lastbook.png (env B6_LASTBOOK).
void Launcher::refreshReading()
{
    const QString file = env("B6_LASTBOOK", "/var/lib/b6/lastbook");
    QVariantMap r;
    for (const QString &line : readText(file).split(QLatin1Char('\n'))) {
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const QString k = line.left(eq), v = line.mid(eq + 1);
        if (k == QLatin1String("path") || k == QLatin1String("title") || k == QLatin1String("author"))
            r.insert(k, v);
        else if (k == QLatin1String("percent"))
            r.insert("percent", qBound(0, v.toInt(), 100) / 100.0);
    }
    if (!r.value("path").toString().isEmpty()) {
        if (r.value("title").toString().isEmpty())
            r.insert("title", QFileInfo(r.value("path").toString()).completeBaseName());
        const QFileInfo cover(file + QStringLiteral(".png"));
        if (cover.exists())   // the stamp makes QML load a changed cover
            r.insert("cover", QUrl::fromLocalFile(cover.absoluteFilePath()).toString() + QLatin1Char('?')
                                  + QString::number(cover.lastModified().toMSecsSinceEpoch()));
    } else {
        r.clear();
    }
    if (r != m_reading) {
        m_reading = r;
        qInfo() << "continue reading:" << m_reading.value("path").toString();
        emit readingChanged();
    }
}

// einkd LIST: "<id> app <name> <w>x<h>+<x>+<y> ..." per client (the name may contain spaces)
unsigned Launcher::runningId(const QString &client) const
{
    QByteArray list;
    if (client.isEmpty() || einkdCtl(EINKD_CTL_LIST, 0, &list) != 0)
        return 0;
    const QRegularExpression re(QStringLiteral("^(\\d+) app %1 \\d+x\\d+").arg(QRegularExpression::escape(client)));
    for (const QByteArray &l : list.split('\n')) {
        const auto m = re.match(QString::fromUtf8(l));
        if (m.hasMatch())
            return m.captured(1).toUInt();
    }
    return 0;
}

bool Launcher::isRunning(const QString &id) const
{
    return runningId(m_apps.value(id).value("client").toString()) != 0;
}

// Start the app, or bring it to the front if it runs (tile tap, einkd LAUNCH from a soft key).
void Launcher::launch(const QString &id)
{
    const QVariantMap e = appEntry(id);
    if (e.isEmpty() || e.value("special").toBool())
        return;
    const QString title = e.value("title").toString();
    if (const unsigned sid = runningId(e.value("client").toString())) {
        if (einkdCtl(EINKD_CTL_FOCUS, int(sid)) != 0)
            setStatus(QStringLiteral("%1: could not bring it to the front").arg(title));
        return;
    }
    const QString exec = e.value("exec").toString();
    QProcess p;
    p.setProgram(QStringLiteral("/bin/sh"));
    p.setArguments({QStringLiteral("-c"), exec});
    p.setStandardInputFile(QProcess::nullDevice());
    const QString log = env("B6_LAUNCH_LOG", "");
    if (!log.isEmpty()) {
        p.setStandardOutputFile(log, QIODevice::Append);
        p.setStandardErrorFile(log, QIODevice::Append);
    }
    qInfo() << "start" << id << exec;
    if (exec.isEmpty() || !p.startDetached()) {
        setStatus(QStringLiteral("%1: cannot start").arg(title));
        return;
    }
    m_starting = true;   // cleared when the app comes up (the launcher is hidden) or after 20 s
    setStatus(QStringLiteral("Starting %1 …").arg(title), 20000);
}

void Launcher::launchByName(const QString &name)
{
    for (const auto &a : std::as_const(m_apps))
        if (a.value("title").toString().compare(name, Qt::CaseInsensitive) == 0 ||
            a.value("id").toString().compare(name, Qt::CaseInsensitive) == 0) {
            launch(a.value("id").toString());
            return;
        }
    qWarning() << "launch: no app" << name;
}

// The book's path into /run/b6/koreader-open (b6home opens it when KOReader starts or comes to the front),
// then KOReader as from its tile.
void Launcher::openLastBook()
{
    const QString book = m_reading.value("path").toString();
    if (!book.isEmpty()) {
        QSaveFile f(env("B6_OPEN_REQUEST", "/run/b6/koreader-open"));
        if (!f.open(QIODevice::WriteOnly) || f.write(book.toUtf8() + '\n') < 0 || !f.commit())
            qWarning() << "open request not written:" << f.errorString();
    }
    launch(QStringLiteral("koreader"));
}

void Launcher::startBootApp()
{
    if (m_bootApp.isEmpty())
        return;
    const QString dir = qEnvironmentVariable("B6_RUNTIME_DIR");
    if (dir.isEmpty())
        return;
    QFile marker(dir + QStringLiteral("/boot-app-started"));
    if (marker.exists())   // a launcher restart, not a boot
        return;
    if (!marker.open(QIODevice::WriteOnly))
        return;
    qInfo() << "boot app" << m_bootApp;
    QTimer::singleShot(2000, this, [this] {
        if (!isRunning(m_bootApp))
            launch(m_bootApp);
    });
}

void Launcher::setStatus(const QString &s, int ms)
{
    if (!s.isEmpty())
        qInfo().noquote() << "status:" << s;
    m_status = s;
    emit statusChanged();
    m_statusTimer.start(s.isEmpty() ? 0 : ms);
}

bool Launcher::saveHome(int columns, int rows, const QVariantList &items)
{
    QJsonArray arr;
    for (const QVariant &v : items) {
        const QVariantMap m = v.toMap();
        QJsonObject o;
        if (m.contains("widget"))
            o.insert("widget", m.value("widget").toString());
        else
            o.insert("app", m.value("id").toString());
        o.insert("col", m.value("col").toInt());
        o.insert("row", m.value("row").toInt());
        o.insert("cols", m.value("cols").toInt());
        o.insert("rows", m.value("rows").toInt());
        arr.append(o);
    }
    qInfo() << "home layout ->" << columns << "x" << rows << arr.size() << "items";
    const bool ok = editConfig([&](QJsonObject &cfg) {
        cfg.insert("home", QJsonObject{{"columns", qBound(1, columns, 8)}, {"rows", qBound(1, rows, 12)}, {"items", arr}});
    });
    if (ok)
        qInfo() << "home screen saved";
    else
        setStatus(QStringLiteral("Could not save the home screen"));
    return ok;
}

bool Launcher::setWeather(const QString &name, double latitude, double longitude, const QString &units)
{
    qInfo() << "weather place ->" << name << units;
    return editConfig([&](QJsonObject &cfg) {
        QJsonObject w = cfg.value("weather").toObject();
        if (!name.isEmpty()) {
            w.insert("name", name);
            w.insert("latitude", latitude);
            w.insert("longitude", longitude);
        }
        w.insert("units", units == QLatin1String("fahrenheit") ? "fahrenheit" : "celsius");
        cfg.insert("weather", w);
    });
}

bool Launcher::setDock(const QStringList &ids)
{
    qInfo() << "dock ->" << ids;
    const bool ok = editConfig([&](QJsonObject &cfg) { cfg.insert("dock", QJsonArray::fromStringList(ids)); });
    if (!ok)
        setStatus(QStringLiteral("Could not save the dock"));
    return ok;
}


// Reads the config file, applies change, writes it back atomically. Other keys are
// kept; JSON formatting is not.
bool Launcher::editConfig(const std::function<void(QJsonObject &)> &change)
{
    QJsonObject cfg;
    QFile in(configPath());
    if (in.open(QIODevice::ReadOnly)) {
        const QByteArray data = in.readAll();
        const auto doc = QJsonDocument::fromJson(data);
        if (!doc.isObject() && !data.trimmed().isEmpty()) {
            setStatus(QStringLiteral("Config file is invalid; not changed"));
            return false;
        }
        cfg = doc.object();
    }
    change(cfg);
    QDir().mkpath(m_dataDir);
    QSaveFile out(configPath());
    if (!out.open(QIODevice::WriteOnly)) {
        setStatus(QStringLiteral("Cannot write config: %1").arg(out.errorString()));
        return false;
    }
    out.write(QJsonDocument(cfg).toJson(QJsonDocument::Indented));
    if (!out.commit()) {
        setStatus(QStringLiteral("Cannot write config: %1").arg(out.errorString()));
        return false;
    }
    reload();
    return true;
}

bool Launcher::setHidden(const QString &id, bool hidden)
{
    qInfo() << (hidden ? "hide" : "show") << id;
    return editConfig([&](QJsonObject &cfg) {
        QStringList list = toStringList(cfg.value("hidden"), {});
        list.removeAll(id);
        if (hidden)
            list << id;
        cfg.insert("hidden", QJsonArray::fromStringList(list));
    });
}

bool Launcher::setBootApp(const QString &id)
{
    qInfo() << "boot app ->" << id;
    const bool ok = editConfig([&](QJsonObject &cfg) { cfg.insert("boot_app", id); });
    if (ok)
        setStatus(id.isEmpty() ? QStringLiteral("No app at boot")
                               : QStringLiteral("%1 starts at boot").arg(title(id)));
    return ok;
}

bool Launcher::setWidgetOption(const QString &key, const QVariant &value)
{
    qInfo() << "widget option" << key << "->" << value;
    return editConfig([&](QJsonObject &cfg) {
        QJsonObject w = cfg.value("widgets").toObject();
        w.insert(key, QJsonValue::fromVariant(value));
        cfg.insert("widgets", w);
    });
}


QStringList Launcher::categoryNames() const
{
    QStringList out;
    for (const QVariant &v : m_categories)
        if (v.toMap().value("name").toString() != kOther)
            out << v.toMap().value("name").toString();
    return out;
}

QVariantMap Launcher::decorate(QVariantMap e) const
{
    const QString id = e.value("id").toString();
    const bool custom = m_iconFiles.contains(id) && !m_iconFiles.value(id).first.isEmpty();
    e.insert("hasIcon", custom);           // own PNG (image provider); else the Material symbol, if any
    e.insert("customIcon", custom);
    e.insert("iconRev", m_iconRev);
    return e;
}

QImage Launcher::icon(const QString &id, bool pressed)
{
    QString normal, pressedFile;
    {
        QMutexLocker lock(&m_iconMutex);
        normal = m_iconFiles.value(id).first;
        pressedFile = m_iconFiles.value(id).second;
    }
    if (!normal.isEmpty()) {
        QImage img(pressed && !pressedFile.isEmpty() ? pressedFile : normal);
        if (!img.isNull())
            return img;
    }
    return {};
}

static bool isPressedVariant(const QString &base)
{
    return base.endsWith(QLatin1String("_pressed")) || base.endsWith(QLatin1String("-pressed"))
        || base.endsWith(QLatin1String("_f"));
}

QStringList Launcher::iconFiles() const
{
    QStringList out;
    const QDir dir(iconDir());
    for (const QFileInfo &fi : dir.entryInfoList({"*.png", "*.PNG", "*.bmp", "*.BMP"}, QDir::Files, QDir::Name | QDir::IgnoreCase))
        if (!isPressedVariant(fi.completeBaseName()))
            out << fi.fileName();
    return out;
}

QString Launcher::iconUrl(const QString &file) const
{
    return QUrl::fromLocalFile(iconDir() + "/" + file).toString();
}

// file: a name in iconDir. Its pressed variant is <base>_pressed.png, <base>-pressed.png
// or <base>_f.png next to it.
bool Launcher::setIcon(const QString &id, const QString &file)
{
    qInfo() << "icon" << id << "->" << file;
    QJsonValue value;
    if (!file.isEmpty()) {
        const QString base = QFileInfo(file).completeBaseName();
        QJsonObject o{{"normal", iconDir() + "/" + file}};
        // Pressed variant: same extension first, then the other supported one.
        const QString ext = QFileInfo(file).suffix();
        QStringList exts{ext};
        for (const QString &e : {QStringLiteral("png"), QStringLiteral("bmp")})
            if (e.compare(ext, Qt::CaseInsensitive) != 0)
                exts << e;
        bool found = false;
        for (const char *suffix : {"_pressed", "-pressed", "_f"}) {
            for (const QString &e : std::as_const(exts)) {
                const QString p = iconDir() + "/" + base + QLatin1String(suffix) + "." + e;
                if (QFileInfo::exists(p)) {
                    o.insert("pressed", p);
                    found = true;
                    break;
                }
            }
            if (found)
                break;
        }
        value = o;
    }
    return editConfig([&](QJsonObject &cfg) {
        QJsonObject icons = cfg.value("icons").toObject();
        if (value.isUndefined())
            icons.remove(id);
        else
            icons.insert(id, value);
        cfg.insert("icons", icons);
    });
}

bool Launcher::setCategory(const QString &id, const QString &category)
{
    const QString name = category.trimmed();
    qInfo() << "category" << id << "->" << name;
    // Start from the categories in use (defaults included) so they are kept.
    QList<QPair<QString, QStringList>> cats;
    for (const QVariant &v : std::as_const(m_categories)) {
        const QVariantMap c = v.toMap();
        if (c.value("name").toString() == kOther)
            continue;
        QStringList ids;
        for (const QVariant &a : c.value("apps").toList())
            ids << a.toMap().value("id").toString();
        cats << qMakePair(c.value("name").toString(), ids);
    }
    for (auto &c : cats)
        c.second.removeAll(id);
    if (!name.isEmpty() && name != kOther) {
        auto it = std::find_if(cats.begin(), cats.end(), [&](const auto &c) { return c.first == name; });
        if (it == cats.end())
            cats << qMakePair(name, QStringList{id});
        else
            it->second << id;
    }
    return editConfig([&](QJsonObject &cfg) {
        // Keep hidden apps that the visible list above does not contain.
        // Apps not visible now (hidden or not installed) keep their category: take them
        // from the config's categories, or from the defaults if it has none.
        QList<QPair<QString, QStringList>> old;
        if (cfg.value("categories").isArray()) {
            for (const auto &v : cfg.value("categories").toArray())
                old << qMakePair(v.toObject().value("name").toString(),
                                 toStringList(v.toObject().value("apps"), {}));
        } else {
            old = kDefaultCategories;
        }
        QJsonArray arr;
        for (const auto &c : std::as_const(cats)) {
            QStringList ids = c.second;
            for (const auto &o : std::as_const(old))
                if (o.first == c.first)
                    for (const QString &h : o.second)
                        if (h != id && !ids.contains(h) && appEntry(h).isEmpty())
                            ids << h;
            arr.append(QJsonObject{{"name", c.first}, {"apps", QJsonArray::fromStringList(ids)}});
        }
        cfg.insert("categories", arr);
    });
}
