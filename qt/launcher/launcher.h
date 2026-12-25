// Launcher model: configuration, app list, "continue reading" and app start.
// From inkpad-office device/launcher (commit 98c2509, the owner's PocketBook launcher), adapted to the B6
// (docs/system-app.md "Launcher"): apps from the B6 app list (/usr/share/b6/apps/*.app) started with
// /bin/sh -c or brought to the front through einkd (LIST/FOCUS); the last book from KOReader's b6home plugin
// (/var/lib/b6/lastbook + .png); config in ~/.config/b6-launcher/launcher.json. Planner, Notes, the PocketBook task
// API and PocketBook theme icons were removed; app icons are Material Symbols (key symbol= in the app file)
// or own PNGs from ~/.config/b6-launcher/icons.
#pragma once

#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QMap>
#include <QMutex>
#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <functional>

class Launcher : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList dock READ dock NOTIFY changed)
    Q_PROPERTY(QVariantList allApps READ allApps NOTIFY changed)
    Q_PROPERTY(QVariantMap continueReading READ continueReading NOTIFY readingChanged)
    // "widgets" object of the config (e.g. weather_style: "list" | "columns")
    Q_PROPERTY(QVariantMap widgetOptions READ widgetOptions NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    // Home page grid: columns x rows cells; items carry col,row,cols,rows and either "widget"
    // (continue_reading, clock_analog, clock_digital, weather) or an app entry ("id","title").
    Q_PROPERTY(int homeColumns READ homeColumns NOTIFY changed)
    Q_PROPERTY(int homeRows READ homeRows NOTIFY changed)
    Q_PROPERTY(QVariantList homeItems READ homeItems NOTIFY changed)
    Q_PROPERTY(bool showDate READ showDate NOTIFY changed)
    Q_PROPERTY(QString bootApp READ bootApp NOTIFY changed)
    // [{name, apps: [entry]}]; the last one is "Other" (apps in no category).
    Q_PROPERTY(QVariantList categories READ categories NOTIFY changed)
    Q_PROPERTY(QStringList categoryNames READ categoryNames NOTIFY changed)
    Q_PROPERTY(QString iconDir READ iconDir CONSTANT)
    // All apps including hidden ones; each entry has "hidden".
    Q_PROPERTY(QVariantList allAppsWithHidden READ allAppsWithHidden NOTIFY changed)

public:
    // dataDir: config, icons/ and the weather cache. System paths from env (tests): B6_APPS, B6_LASTBOOK,
    // B6_OPEN_REQUEST, B6_LAUNCH_LOG, B6_RUNTIME_DIR, EINKD_SOCK.
    explicit Launcher(QString dataDir, QObject *parent = nullptr);

    QVariantList dock() const { return m_dock; }
    QVariantList allApps() const { return m_allApps; }
    QVariantMap continueReading() const { return m_reading; }
    QVariantMap widgetOptions() const { return m_widgetOptions; }
    QString status() const { return m_status; }
    int homeColumns() const { return m_homeColumns; }
    int homeRows() const { return m_homeRows; }
    QVariantList homeItems() const { return m_homeItems; }
    bool showDate() const { return m_showDate; }
    QVariantList allAppsWithHidden() const { return m_allAppsWithHidden; }
    QString bootApp() const { return m_bootApp; }
    QVariantList categories() const { return m_categories; }
    QStringList categoryNames() const;
    QString iconDir() const { return m_dataDir + QStringLiteral("/icons"); }
    QString configPath() const { return m_dataDir + QStringLiteral("/launcher.json"); }
    // Own icon image for the image provider ("normal" or "pressed"); null if none.
    QImage icon(const QString &id, bool pressed);

    Q_INVOKABLE void reload();               // config and app list
    Q_INVOKABLE void refreshReading();       // last book
    Q_INVOKABLE void launch(const QString &id);
    Q_INVOKABLE void launchByName(const QString &name);   // einkd LAUNCH (soft key app:NAME), case ignored
    Q_INVOKABLE void openLastBook();
    // On-device editing. items: [{widget | id, col, row, cols, rows}]; ids: dock apps in order.
    Q_INVOKABLE bool saveHome(int columns, int rows, const QVariantList &items);
    Q_INVOKABLE bool setDock(const QStringList &ids);
    // Weather widget place (name "" keeps the place) and units ("celsius" | "fahrenheit").
    Q_INVOKABLE bool setWeather(const QString &name, double latitude, double longitude, const QString &units);
    Q_INVOKABLE bool setHidden(const QString &id, bool hidden);   // writes the config file
    Q_INVOKABLE bool setBootApp(const QString &id);               // "" = none
    Q_INVOKABLE bool setWidgetOption(const QString &key, const QVariant &value);
    Q_INVOKABLE QStringList iconFiles() const;                   // PNGs in iconDir (no pressed variants)
    Q_INVOKABLE QString iconUrl(const QString &file) const;      // file:// URL for a picker thumbnail
    Q_INVOKABLE bool setIcon(const QString &id, const QString &file);   // "" = back to default
    Q_INVOKABLE bool setCategory(const QString &id, const QString &category);  // "" = none
    Q_INVOKABLE bool isRunning(const QString &id) const;   // its einkd client exists
    Q_INVOKABLE void notify(const QString &s) { setStatus(s); }
    Q_INVOKABLE void appShown() { if (m_starting) { m_starting = false; setStatus(QString()); } }
    QString title(const QString &id) const { return m_apps.value(id).value("title").toString(); }
    Q_INVOKABLE void requestRestart() { emit restartRequested(); }
    // the boot app once per boot (marker in $B6_RUNTIME_DIR, systemd RuntimeDirectory)
    void startBootApp();

signals:
    void changed();
    void readingChanged();
    void statusChanged();
    void restartRequested();

private:
    QVariantMap appEntry(const QString &id) const;
    void discoverApps();
    unsigned runningId(const QString &client) const;   // einkd surface id, 0 = not running
    void setStatus(const QString &s, int ms = 8000);
    bool editConfig(const std::function<void(QJsonObject &)> &change);
    QVariantMap decorate(QVariantMap e) const;   // adds icon fields

    QString m_dataDir;
    QMap<QString, QVariantMap> m_apps;       // id -> {id,title,exec,client,symbol,special}
    QVariantList m_dock, m_allApps;
    QVariantMap m_widgetOptions;
    QHash<QString, QPair<QString, QString>> m_iconFiles;   // id -> normal, pressed (config)
    QMutex m_iconMutex;
    QVariantList m_categories;
    int m_iconRev = 0;
    int m_homeColumns = 4, m_homeRows = 6;
    QVariantList m_homeItems, m_allAppsWithHidden;
    bool m_showDate = false;
    QString m_bootApp;
    QVariantMap m_reading;
    QString m_status;
    bool m_starting = false;
    QTimer m_statusTimer;
};
