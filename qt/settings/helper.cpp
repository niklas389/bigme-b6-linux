#include "helper.h"

#include <QElapsedTimer>
#include <memory>

Helper::Helper(QObject *parent) : QObject(parent) {}

QString Helper::path()
{
    const QString p = qEnvironmentVariable("B6_SETTINGS_SOCK");
    return p.isEmpty() ? QStringLiteral("/run/b6-settings.sock") : p;
}

QByteArray Helper::line(const QStringList &fields)
{
    QByteArray l = fields.join(QLatin1Char('\t')).toUtf8();
    l.replace('\n', ' ');
    return l + '\n';
}

// One frame from buf: status and payload; false if incomplete.
static bool takeFrame(QByteArray &buf, QByteArray *st, QByteArray *payload)
{
    const int nl = buf.indexOf('\n');
    if (nl < 0) return false;
    const QByteArray head = buf.left(nl);
    const int tab = head.indexOf('\t');
    const int len = head.mid(tab + 1).toInt();
    if (tab < 0 || buf.size() < nl + 1 + len) return false;
    *st = head.left(tab);
    *payload = buf.mid(nl + 1, len);
    buf.remove(0, nl + 1 + len);
    return true;
}

bool Helper::call(const QStringList &fields, QByteArray *text)
{
    if (m_sock.state() != QLocalSocket::ConnectedState) {
        m_sock.abort();
        m_sock.connectToServer(path());
        if (!m_sock.waitForConnected(2000)) {
            if (text) *text = "the settings helper is not available";
            return false;
        }
    }
    QByteArray req = line(fields);
    m_sock.write(req);
    req.fill(0);                                   // a passphrase: not kept around
    m_sock.flush();
    QByteArray buf, st, payload, out;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 8000) {
        while (takeFrame(buf, &st, &payload)) {
            if (st == "OUT") { out += payload; continue; }
            if (text) *text = out + payload;
            return st == "OK";
        }
        if (!m_sock.waitForReadyRead(int(qMax<qint64>(1, 8000 - t.elapsed())))) break;
        buf += m_sock.readAll();
    }
    m_sock.abort();
    if (text) *text = "the settings helper did not answer";
    return false;
}

bool Helper::stream(const QStringList &fields, std::function<void(const QByteArray &)> out,
                    std::function<void(bool, const QByteArray &)> done)
{
    if (m_stream) return false;
    m_stream = new QLocalSocket(this);
    m_out = std::move(out);
    m_done = std::move(done);
    m_buf.clear();
    // apt check = two commands (update, simulate): two final frames; others one
    const int finals = fields.value(0) == QLatin1String("apt") && fields.value(1) == QLatin1String("check") ? 2 : 1;
    auto left = std::make_shared<int>(finals);
    auto finish = [this](bool ok, const QByteArray &p) {
        auto d = std::move(m_done);
        m_stream->deleteLater();
        m_stream = nullptr;
        if (d) d(ok, p);
    };
    connect(m_stream, &QLocalSocket::readyRead, this, [this, left, finish] {
        m_buf += m_stream->readAll();
        QByteArray st, payload;
        while (m_stream && takeFrame(m_buf, &st, &payload)) {
            if (st == "OUT") { if (m_out) m_out(payload); continue; }
            if (st == "ERR" || --*left == 0) { finish(st == "OK", payload); return; }
        }
    });
    connect(m_stream, &QLocalSocket::errorOccurred, this, [this, finish] {
        if (m_stream) finish(false, "the settings helper is not available");
    });
    const QByteArray req = line(fields);
    connect(m_stream, &QLocalSocket::connected, this, [this, req] { m_stream->write(req); });
    m_stream->connectToServer(path());
    return true;
}
