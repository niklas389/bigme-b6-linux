#include "autorotate.h"
#include "einkd_proto.h"

#include <QDir>
#include <QFile>
#include <QMetaObject>
#include <QRegularExpression>
#include <QStringList>
#include <cmath>

static QString env(const char *k, const char *def)
{
    const QString v = qEnvironmentVariable(k);
    return v.isEmpty() ? QString::fromLatin1(def) : v;
}

static QString readText(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromLatin1(f.readAll()).trimmed();
}

AutoRotate::AutoRotate(QObject *parent) : QObject(parent)
{
    // the IIO device named like an accelerometer of st_accel (tests: B6_SYS prefix)
    const QDir iio(qEnvironmentVariable("B6_SYS") + QStringLiteral("/sys/bus/iio/devices"));
    for (const QString &d : iio.entryList({QStringLiteral("iio:device*")}, QDir::Dirs | QDir::System)) {
        const QString dir = iio.filePath(d);
        if (QFile::exists(dir + QStringLiteral("/in_accel_x_raw")) && QFile::exists(dir + QStringLiteral("/in_accel_y_raw"))
            && QFile::exists(dir + QStringLiteral("/in_accel_z_raw"))) {
            m_dir = dir;
            break;
        }
    }
    // mount matrix "a, b, c; d, e, f; g, h, i" (DT mount-matrix; identity when absent). st_accel shares it by all
    // channels ("mount_matrix"); other drivers name it per type (in_accel_mount_matrix)
    QString mm = readText(m_dir + QStringLiteral("/mount_matrix"));
    if (mm.isEmpty())
        mm = readText(m_dir + QStringLiteral("/in_accel_mount_matrix"));
    const QStringList m = mm.split(QRegularExpression(QStringLiteral("[,;]")), Qt::SkipEmptyParts);
    if (m.size() == 9)
        for (int i = 0; i < 9; i++)
            m_matrix[i] = m[i].trimmed().toDouble();
    bool ok;
    const int iv = qEnvironmentVariableIntValue("B6_ROTATE_POLL_MS", &ok);
    if (ok && iv > 0)
        m_intervalMs = iv;
    m_stateFile = env("B6_STATE_DIR", "/var/lib/b6") + QStringLiteral("/auto-rotate");
    if (!m_dir.isEmpty()) {
        m_thread = std::thread([this] { run(); });
        setEnabled(QFile::exists(m_stateFile));
    }
}

AutoRotate::~AutoRotate()
{
    {
        std::lock_guard<std::mutex> l(m_mx);
        m_quit = true;
    }
    m_cv.notify_all();
    if (m_thread.joinable())
        m_thread.join();
}

void AutoRotate::setEnabled(bool on)
{
    on = on && available();
    if (on != m_enabled) {
        m_enabled = on;
        if (on) {
            QFile f(m_stateFile);
            f.open(QIODevice::WriteOnly);
        } else {
            QFile::remove(m_stateFile);
        }
        emit enabledChanged();
    }
    m_candidate = -1;
    m_count = 0;
    {
        std::lock_guard<std::mutex> l(m_mx);
        m_run = on;
    }
    m_cv.notify_all();
}

void AutoRotate::setCurrent(int rotation)
{
    m_current = rotation & 3;
    m_candidate = -1;
    m_count = 0;
}

int AutoRotate::classify(double x, double y, double z)
{
    const double inplane = std::hypot(x, y), total = std::sqrt(x * x + y * y + z * z);
    if (total <= 0 || inplane < 0.45 * total)       // within ~27 degrees of flat: no decision
        return -1;
    const double ax = std::fabs(x), ay = std::fabs(y);
    if (ay >= 1.5 * ax)                               // within ~34 degrees of an axis
        return y > 0 ? EINKD_ROT_UPRIGHT : -1;        // upside down excluded
    if (ax >= 1.5 * ay)
        return x < 0 ? EINKD_ROT_CW : EINKD_ROT_CCW;  // right edge down: soft keys left
    return -1;
}

bool AutoRotate::read(double v[3]) const
{
    double s[3];
    static const char *const axis[3] = {"x", "y", "z"};
    for (int i = 0; i < 3; i++) {
        bool ok;
        s[i] = readText(m_dir + QStringLiteral("/in_accel_%1_raw").arg(QLatin1String(axis[i]))).toDouble(&ok);
        if (!ok)
            return false;
    }
    for (int i = 0; i < 3; i++)
        v[i] = m_matrix[3 * i] * s[0] + m_matrix[3 * i + 1] * s[1] + m_matrix[3 * i + 2] * s[2];
    return true;
}

void AutoRotate::run()
{
    std::unique_lock<std::mutex> l(m_mx);
    for (;;) {
        m_cv.wait(l, [this] { return m_run || m_quit; });
        if (m_quit)
            return;
        l.unlock();
        double v[3];
        const int o = read(v) ? classify(v[0], v[1], v[2]) : -1;
        QMetaObject::invokeMethod(this, [this, o] { result(o); }, Qt::QueuedConnection);
        l.lock();
        m_cv.wait_for(l, std::chrono::milliseconds(m_intervalMs), [this] { return m_quit; });
    }
}

void AutoRotate::result(int o)
{
    if (!m_enabled)
        return;
    if (o < 0 || o == m_current) {
        m_candidate = -1;
        m_count = 0;
        return;
    }
    if (o != m_candidate) {
        m_candidate = o;
        m_count = 0;
    }
    if (++m_count >= m_needed) {
        m_current = o;
        m_candidate = -1;
        m_count = 0;
        emit rotateRequested(o);
    }
}
