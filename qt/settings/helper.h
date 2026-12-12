// Client of b6-settings-helper (the root side of Settings, helper/b6-settings-helper.c): a unix socket, request =
// TAB-separated fields + newline, reply frames "STATUS\tLEN\n" + bytes (OUT ... then OK or ERR).
// call(): one request on the shared connection, blocking (short requests: wpa, conf, country; < 5 s).
// stream(): its own connection, asynchronous (apt), output as it comes.
// Env: B6_SETTINGS_SOCK (default /run/b6-settings.sock).
#pragma once
#include <QByteArray>
#include <QLocalSocket>
#include <QObject>
#include <QStringList>
#include <functional>

class Helper : public QObject
{
    Q_OBJECT
public:
    explicit Helper(QObject *parent = nullptr);
    // true = OK; text = the reply (OK/ERR payload, OUT frames first)
    bool call(const QStringList &fields, QByteArray *text = nullptr);
    // out: each OUT frame; done(ok, final payload). One stream at a time; false if one runs.
    bool stream(const QStringList &fields, std::function<void(const QByteArray &)> out,
                std::function<void(bool, const QByteArray &)> done);
    bool streaming() const { return m_stream != nullptr; }

private:
    static QString path();
    static QByteArray line(const QStringList &fields);
    QLocalSocket m_sock;
    QLocalSocket *m_stream = nullptr;
    QByteArray m_buf;
    std::function<void(const QByteArray &)> m_out;
    std::function<void(bool, const QByteArray &)> m_done;
};
