// Settings app backend (QML: S). docs/system-app.md "Settings". Runs as user b6; root only through
//   b6-settings-helper   /etc/b6-power.conf and /etc/b6-time.conf keys, wpa_supplicant, WiFi country, apt
//                        (System updates: check = package lists + what an upgrade would download and install,
//                        install = apt-get upgrade, never interactive; progress from apt's status lines)
//   polkit               timedated (time zone, clock, network time), localed (language), systemctl restart of the
//                        UI services after a language change and of systemd-timesyncd ("Sync now")
//   einkd (socket 0666)  soft keys (CTL_KEYS), default display mode (CTL_PROFILE), auto sleep (CTL_IDLE),
//                        sleep-screen mode (CTL_SLEEP_MODE)
// Env (tests): B6_SYS (prefix for /sys, /proc, /etc and /var files), EINKD_SOCK, B6_APPS, B6_SYSTEMCTL,
// B6_TIMEDATECTL, B6_LOCALECTL, B6_POWER_CONF, B6_TIME_CONF, B6_BATTLOG_FILE, B6_ROOT_FS, B6_TIMESYNC_CLOCK.
#pragma once
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <functional>

class Helper;

class Settings : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantMap power READ power NOTIFY powerChanged)
    Q_PROPERTY(QVariantMap time READ time NOTIFY timeChanged)
    // System updates. updateState: unknown (not checked), checking, uptodate, available, installing, done,
    // check-failed, install-failed, offline (no way to the network: nothing was started)
    // storage: {total, free, used, parts: [{key, name, bytes, text}], card: {total, used, text} (only with a card)};
    // parts are counted in a thread: "counting" until they are there
    Q_PROPERTY(QVariantMap storage READ storage NOTIFY storageChanged)
    Q_PROPERTY(QString factoryState READ factoryState NOTIFY factoryChanged)   // "", checking, ready, no, working
    Q_PROPERTY(QString factoryText READ factoryText NOTIFY factoryChanged)     // the image's release, or why not
    // the rescue system (/etc/b6-rescue): its home screen is this app (RescuePage). rescueState: "" (not known yet), ok (the main system
    // can start), broken, starting; rescueWhy: requested, failed (it did not start twice), broken
    Q_PROPERTY(bool rescue READ rescue CONSTANT)
    Q_PROPERTY(QString rescueState READ rescueState NOTIFY rescueChanged)
    Q_PROPERTY(QString rescueWhy READ rescueWhy NOTIFY rescueChanged)
    Q_PROPERTY(QString updateState READ updateState NOTIFY updateChanged)
    Q_PROPERTY(int updateCount READ updateCount NOTIFY updateChanged)      // -1 = not checked
    Q_PROPERTY(bool updateBusy READ updateBusy NOTIFY updateChanged)
    Q_PROPERTY(QVariantList updatePackages READ updatePackages NOTIFY updateChanged)   // [{name, from, to, size}]
    Q_PROPERTY(QString updateSize READ updateSize NOTIFY updateChanged)    // download size ("12.3 MB"), "" = none
    Q_PROPERTY(double updateProgress READ updateProgress NOTIFY updateChanged)   // 0..1
    Q_PROPERTY(QString updateStage READ updateStage NOTIFY updateChanged)  // what runs now
    Q_PROPERTY(QString updateError READ updateError NOTIFY updateChanged)  // apt's error line after a failure
    Q_PROPERTY(QString updateLog READ updateLog NOTIFY updateChanged)      // apt's output (last lines)
    Q_PROPERTY(QString updateChecked READ updateChecked NOTIFY updateChanged)   // time of the last check, "" = never
    Q_PROPERTY(bool restartAdvised READ restartAdvised NOTIFY updateChanged)    // /run/reboot-required

public:
    explicit Settings(Helper *helper, QObject *parent = nullptr);

    // ---- display, keys (einkd) ----
    Q_INVOKABLE QString profile();                       // default, magazine, comic, video
    Q_INVOKABLE void setProfile(const QString &name);
    Q_INVOKABLE QString sleepMode();                     // sleep screen: gc16, hd, regal, app (CTL_SLEEP_MODE)
    Q_INVOKABLE void setSleepMode(const QString &name);
    // sleep-screen options (CTL_SLEEP_SCREEN): key screen (dim, keep), blur (0..4), wake (app, page)
    Q_INVOKABLE QString sleepScreenOption(const QString &key);
    Q_INVOKABLE void setSleepScreenOption(const QString &key, const QString &value);
    Q_INVOKABLE QString keyboardLayout();                // external keyboard: us, de (CTL_KEYBOARD)
    Q_INVOKABLE void setKeyboardLayout(const QString &layout);
    Q_INVOKABLE QStringList keys();                      // 5 actions
    Q_INVOKABLE void setKey(int key, const QString &action);   // key 1..5
    Q_INVOKABLE QStringList apps() const;                // app names (/usr/share/b6/apps), for app:NAME

    // ---- sleep and power ----
    QVariantMap power() const { return m_power; }        // battery, status, awake, asleep, charge, sleep, usb, ...
    Q_INVOKABLE void readPower();
    Q_INVOKABLE QVariantList series() const;             // 24 h battery %, 145 points (10 min), -1 = no data
    Q_INVOKABLE void setAutoSleep(int minutes);
    Q_INVOKABLE void setPowerFlag(const QString &key, bool on);   // USB_STAY_AWAKE, USB_WAKE, COVER_WAKE

    // ---- date and time ----
    QVariantMap time() const { return m_time; }          // zone, ntp, synced, lastSync, format, now
    Q_INVOKABLE void readTime();
    Q_INVOKABLE QStringList zoneRegions() const;
    Q_INVOKABLE QStringList zoneCities(const QString &region) const;
    Q_INVOKABLE void setZone(const QString &zone);
    Q_INVOKABLE void setNtp(bool on);
    Q_INVOKABLE void syncNow();
    Q_INVOKABLE void setClock(int year, int month, int day, int hour, int minute);
    Q_INVOKABLE void setClockFormat(int hours);          // 12 or 24

    // ---- language ----
    Q_INVOKABLE QString language() const;                // "de" or "en"
    Q_INVOKABLE void setLanguage(const QString &code);   // writes the locale, restarts the UI

    // ---- info, updates ----
    Q_INVOKABLE QVariantList info() const;               // [[label, value], ...]
    QString updateState() const { return m_updState; }
    int updateCount() const { return m_updateCount; }
    bool updateBusy() const { return m_updState == QLatin1String("checking") || m_updState == QLatin1String("installing"); }
    QVariantList updatePackages() const { return m_updPackages; }
    QString updateSize() const;
    double updateProgress() const { return m_updProgress; }
    QString updateStage() const { return m_updStage; }
    QString updateError() const { return m_updError; }
    QString updateLog() const;
    QString updateChecked() const;
    bool online() const;             // a route that leads somewhere: any but the USB network's without a computer
    QString systemVersion() const;   // version of the package b6-base (follows the updates), else the image's release
    bool restartAdvised() const;
    Q_INVOKABLE void updateOpen();                       // the page opens: an upgrade still running? (helper's status file)
    Q_INVOKABLE void checkUpdates();
    Q_INVOKABLE void installUpdates();
    // apt-get --print-uris upgrade ("'URI' NAME_VERSION_ARCH.deb SIZE HASH" per package) and the dpkg status
    // file (installed versions) → [{name, from, to, bytes, size}]; from "" = a new package
    static QVariantList parseUpgrade(const QString &uris, const QString &dpkgStatus, qint64 *bytes);

    QVariantMap storage() const { return m_storage; }
    Q_INVOKABLE void readStorage();
    QString factoryState() const { return m_facState; }
    QString factoryText() const { return m_facText; }
    bool rescue() const { return m_rescue; }
    QString rescueState() const { return m_resState; }
    QString rescueWhy() const { return m_resWhy; }
    Q_INVOKABLE void rescueCheck();
    Q_INVOKABLE void rescueStart();                      // restart into the main system
    Q_INVOKABLE void switchOff();
    Q_INVOKABLE void factoryCheck();
    Q_INVOKABLE void factoryReset();                     // erases everything: the page asks twice before

signals:
    void rescueChanged();
    void storageChanged();
    void factoryChanged();
    void powerChanged();
    void timeChanged();
    void updateChanged();
    void message(const QString &text);                   // a short note for the page (errors)

private:
    int ctl(int op, int arg, const QByteArray &text = QByteArray(), QByteArray *reply = nullptr);
    QString confGet(const QString &path, const QString &key, const QString &def) const;
    bool confSet(const QString &key, const QString &value);
    void run(const QString &prog, const QStringList &args, std::function<void(int, const QString &)> done = {});
    void updSet(const QString &state);
    void updLater();                                     // updateChanged, at most every 400 ms (e-ink)
    void updStatus(const QByteArray &line);              // one status line of the helper
    void updOutput(const QByteArray &text);

    void factory(const QString &verb);

    Helper *m_helper;
    QVariantMap m_storage;
    bool m_counting = false;
    QString m_facState, m_facText, m_resState, m_resWhy;
    bool m_rescue = false;
    QVariantMap m_power, m_time;
    int m_updateCount = -1;
    QString m_updState = QStringLiteral("unknown"), m_updStage, m_updError, m_updPhase;
    QVariantList m_updPackages;
    QStringList m_updLog;                                // complete lines
    QString m_updLine, m_updUris;                        // the unfinished line; output of the list phase
    qint64 m_updBytes = 0;
    double m_updProgress = 0;
    int m_updDl = -1, m_updPm = -1;
    QTimer m_updEmit, m_updPoll;
};
