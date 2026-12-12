// Settings app backend (QML: S). docs/system-app.md "Settings". Runs as user b6; root only through
//   b6-settings-helper   /etc/b6-power.conf and /etc/b6-time.conf keys, wpa_supplicant, WiFi country, apt
//   polkit               timedated (time zone, clock, network time), localed (language), systemctl restart of the
//                        UI services after a language change and of systemd-timesyncd ("Sync now")
//   einkd (socket 0666)  soft keys (CTL_KEYS), default display mode (CTL_PROFILE), auto sleep (CTL_IDLE)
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
    Q_PROPERTY(QString updateText READ updateText NOTIFY updateChanged)
    Q_PROPERTY(int updateCount READ updateCount NOTIFY updateChanged)      // -1 = not checked
    Q_PROPERTY(bool updateBusy READ updateBusy NOTIFY updateChanged)

public:
    explicit Settings(Helper *helper, QObject *parent = nullptr);

    // ---- display, keys (einkd) ----
    Q_INVOKABLE QString profile();                       // default, magazine, comic, video
    Q_INVOKABLE void setProfile(const QString &name);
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
    QString updateText() const { return m_updateText; }
    int updateCount() const { return m_updateCount; }
    bool updateBusy() const { return m_updateBusy; }
    Q_INVOKABLE void checkUpdates();
    Q_INVOKABLE void installUpdates();

signals:
    void powerChanged();
    void timeChanged();
    void updateChanged();
    void message(const QString &text);                   // a short note for the page (errors)

private:
    int ctl(int op, int arg, const QByteArray &text = QByteArray(), QByteArray *reply = nullptr);
    QString confGet(const QString &path, const QString &key, const QString &def) const;
    bool confSet(const QString &key, const QString &value);
    void run(const QString &prog, const QStringList &args, std::function<void(int, const QString &)> done = {});

    Helper *m_helper;
    QVariantMap m_power, m_time;
    QString m_updateText;
    int m_updateCount = -1;
    bool m_updateBusy = false;
};
