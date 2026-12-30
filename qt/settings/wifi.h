// Settings → WiFi (QML: Wifi). The LVGL page's logic (ui/settings.c) on the helper's wpa requests:
//   on/off      systemctl start/stop b6-wifi.service (polkit); on = /run/openrc/started/b6-wifi (the unit's marker)
//   networks    LIST_NETWORKS (saved) and SCAN_RESULTS (in range) merged by SSID: current first, then in range by
//               signal; hidden networks left out; security 0 open, 1 PSK (or PSK+SAE), 2 SAE only, 3 unsupported
//   connect     saved: SELECT_NETWORK; new: ADD_NETWORK, ssid (hex), psk (quoted passphrase) + key_mgmt "SAE WPA-PSK
//               WPA-PSK-SHA256" + ieee80211w 1 (2 for SAE only), or key_mgmt NONE; a new network is saved only once
//               connected (else removed after 25 s); afterwards ENABLE_NETWORK all
//   forget      REMOVE_NETWORK + SAVE_CONFIG
//   country     b6-wifi country [XX|auto] through the helper
//   power save  b6-wifi powersave [on|off] through the helper; a WiFi restart (systemctl) when the running session
//               was started without it
//   details     one network's facts for its page. Connected: STATUS + SIGNAL_POLL (signal, link speed, channel and
//               width, Wi-Fi generation, key management and cipher, access point and own MAC), the interface's
//               addresses, the default route's gateway (/proc/net/route), DNS servers (systemd-resolved's
//               resolv.conf). In range only: signal, channel, security, number of access points (scan results).
// Polled every 2 s while a WiFi page is shown (active). Env (tests): B6_SYS, B6_SYSTEMCTL, B6_WIFI_IF (wlan0).
#pragma once
#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

class Helper;

class Wifi : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY changed)
    Q_PROPERTY(bool on READ on NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool up READ up NOTIFY changed)
    Q_PROPERTY(bool fault READ fault NOTIFY changed)     // b6-consys: the WiFi chip does not power on
    Q_PROPERTY(bool scanning READ scanning NOTIFY changed)
    Q_PROPERTY(bool connecting READ connecting NOTIFY changed)
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(QVariantList networks READ networks NOTIFY changed)
    Q_PROPERTY(QString country READ country NOTIFY countryChanged)
    Q_PROPERTY(bool countryAuto READ countryAuto NOTIFY countryChanged)
    Q_PROPERTY(bool powerSave READ powerSave NOTIFY powerSaveChanged)
    Q_PROPERTY(bool usbNet READ usbNet NOTIFY usbNetChanged)

public:
    Wifi(Helper *helper, QObject *parent = nullptr);
    bool active() const { return m_active; }
    void setActive(bool a);
    bool on() const { return m_on; }
    bool busy() const { return m_want >= 0; }
    bool up() const { return m_up; }
    bool fault() const { return m_fault; }
    bool scanning() const { return m_scanUntil > 0; }
    bool connecting() const { return m_pending >= 0; }
    QString state() const { return m_state; }
    QString message() const { return m_message; }
    QVariantList networks() const { return m_networks; }
    QString country() const { return m_country; }
    bool countryAuto() const { return m_countryAuto; }
    bool powerSave() const { return m_powerSave; }
    bool usbNet() const { return m_usbNet; }

    Q_INVOKABLE void update();
    Q_INVOKABLE void setOn(bool on);
    Q_INVOKABLE void scan();
    // index into networks; password for a new secured network (8..63 characters). false + message if refused.
    Q_INVOKABLE bool connectTo(int index, const QString &password);
    Q_INVOKABLE void forget(int index);
    Q_INVOKABLE QVariantList details(const QString &ssid);  // [[label, value], ...]; ssid as in networks
    static QString channelText(int mhz, const QString &width = QString());   // "5 GHz · channel 60 · 5300 MHz"
    Q_INVOKABLE void clearMessage();
    Q_INVOKABLE void readCountry();
    Q_INVOKABLE void setCountry(const QString &code);       // "XX", "00" or "auto"
    Q_INVOKABLE void readPowerSave();
    Q_INVOKABLE void readUsbNet();
    Q_INVOKABLE void setUsbNet(bool on);                    // b6-usb network: the USB device comes back with other ports
    Q_INVOKABLE void setPowerSave(bool on);                 // restarts WiFi when that is needed for it
    Q_INVOKABLE QVariantList countries() const;             // [[code, name], ...] from zone.tab/iso3166.tab
    Q_INVOKABLE static QString ssidText(const QString &escaped);   // wpa_supplicant's escaped SSID → text

signals:
    void changed();
    void countryChanged();
    void powerSaveChanged();
    void usbNetChanged();
    void connected();                                      // a connection attempt succeeded (page goes back)

private:
    bool wpa(const QString &cmd, QByteArray *reply = nullptr);
    bool wpaOk(const QString &cmd);
    void readNetworks(int currentId);

    Helper *m_helper;
    QTimer m_poll;
    bool m_active = false, m_on = false, m_up = false, m_fault = false, m_wasUp = false, m_countryAuto = true, m_powerSave = false, m_usbNet = false;
    int m_want = -1, m_pending = -1;
    bool m_pendingNew = false;
    qint64 m_pendingUntil = 0, m_scanUntil = 0;
    QString m_state, m_message, m_country, m_pendingSsid;
    QVariantList m_networks;
};
