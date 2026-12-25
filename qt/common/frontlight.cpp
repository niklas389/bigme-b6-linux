// Frontlight (shared by b6-system's quick menu and Settings): b6light (group b6 may run it), state from
// /run/b6light, /var/lib/b6light/{on,presets}; intensity/warmth mapping as ui/light.h and KOReader's powerd.
#include "frontlight.h"

#include <QFile>
#include <QProcess>

static QString env(const char *k, const char *d)
{
    const QString v = qEnvironmentVariable(k);
    return v.isEmpty() ? QString::fromLatin1(d) : v;
}

// mapping: ui/light.h, koreader/frontend/device/b6/powerd.lua
static const int CURVE[37] = { 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 102, 108, 114, 120, 126, 132, 138, 144, 150,
                               156, 162, 168, 174, 180, 184, 188, 190, 192, 194, 196, 198, 200, 202, 204, 206, 208,
                               210 };
static int lightLevelOf(int pct)
{
    if (pct <= 0) return 0;
    if (pct >= 100) return 210;
    const int x = pct * 36, i = x / 100, f = x % 100;
    return CURVE[i] + ((CURVE[i + 1] - CURVE[i]) * f + 50) / 100;
}
static int lightPctOf(int level)
{
    if (level <= 0) return 0;
    int best = 100, bd = 1 << 30;
    for (int p = 1; p <= 100; p++) {
        const int d = qAbs(lightLevelOf(p) - level);
        if (d <= bd) { bd = d; best = p; }
    }
    return best;
}
static void pairOf(int level, int warmth, int *cold, int *warm)
{
    const int b = lightLevelOf(level);
    *cold = warmth <= 50 ? b : (b * (100 - warmth) * 2 + 50) / 100;
    *warm = warmth >= 50 ? b : (b * warmth * 2 + 50) / 100;
}
static bool readPair(const QString &path, int *c, int *w)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QList<QByteArray> v = f.readAll().simplified().split(' ');
    bool a = false, b = false;
    if (v.size() < 2) return false;
    *c = v[0].toInt(&a);
    *w = v[1].toInt(&b);
    return a && b && *c >= 0 && *w >= 0;
}

Frontlight::Frontlight(QObject *parent) : QObject(parent) { read(); }

void Frontlight::read()
{
    if (m_busy) return;                     // b6light still fades: its end reads the state
    const QString st = qEnvironmentVariable("B6LIGHT_STATE");
    const QString state = st.isEmpty() ? QStringLiteral("/run/b6light") : st;
    const QString on = st.isEmpty() ? QStringLiteral("/var/lib/b6light/on") : st + QStringLiteral(".on");
    const QString presets = st.isEmpty() ? QStringLiteral("/var/lib/b6light/presets") : st + QStringLiteral(".presets");
    int c = 0, w = 0, level = 21, warmth = 50;
    bool lit = false;
    auto to = [&](int cold, int warm) {
        // several percent values share one LED level: keep the one shown when it is what is set
        int mc = 0, mw = 0;
        pairOf(m_level, m_warmth, &mc, &mw);
        if (cold == mc && warm == mw) { level = m_level; warmth = m_warmth; return; }
        const int b = qMax(cold, warm);
        level = lightPctOf(b);
        if (b <= 0) return;
        warmth = cold >= warm ? (warm * 50 + b / 2) / b : 100 - (cold * 50 + b / 2) / b;
    };
    if (readPair(state, &c, &w) && c + w > 0) { lit = true; to(c, w); }
    else if (readPair(on, &c, &w) && c + w > 0) to(c, w);
    QString preset;
    QFile pf(presets);
    if (pf.open(QIODevice::ReadOnly))
        for (const QByteArray &l : pf.readAll().split('\n'))
            if (l.startsWith("active ")) preset = QString::fromUtf8(l.mid(7)).trimmed();
    if (lit != m_on || level != m_level || warmth != m_warmth || preset != m_preset) {
        m_on = lit;
        m_level = level;
        m_warmth = warmth;
        m_preset = preset;
        emit changed();
    }
}

// One b6light at a time (it fades for up to 0.2 s); of several waiting "set" only the last one counts.
void Frontlight::run(const QStringList &args)
{
    if (m_busy) {
        if (!m_queue.isEmpty() && args.first() == QLatin1String("set") && m_queue.last().first() == args.first())
            m_queue.removeLast();
        m_queue.append(args);
        return;
    }
    m_busy = true;
    auto *p = new QProcess(this);
    auto done = [this, p] {
        p->deleteLater();
        m_busy = false;
        if (m_queue.isEmpty()) read();
        else run(m_queue.takeFirst());
    };
    connect(p, &QProcess::finished, this, done);
    connect(p, &QProcess::errorOccurred, this, [done](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) done();       // no "finished" then
    });
    p->start(env("B6_LIGHT", "/usr/local/bin/b6light"), args);
}

// The new values count at once (a slider released there must not go back to the old value while b6light
// fades); the state read after b6light's end corrects them if it failed.
void Frontlight::lightSet(int level, int warmth)
{
    level = qBound(1, level, 100);
    warmth = qBound(0, warmth, 100);
    int cold = 0, warm = 0;
    pairOf(level, warmth, &cold, &warm);
    if (!m_on || level != m_level || warmth != m_warmth) {
        m_on = true;
        m_level = level;
        m_warmth = warmth;
        emit changed();
    }
    run({ QStringLiteral("set"), QString::number(cold), QString::number(warm) });
}

void Frontlight::toggle()
{
    if (m_on) run({ QStringLiteral("off") });
    else run({ QStringLiteral("toggle") });          // on at exactly the kept level (no percent round trip)
}

void Frontlight::setLevel(int level)
{
    if (level < 1) {
        if (m_on) { m_on = false; emit changed(); }
        run({ QStringLiteral("off") });
    } else lightSet(level, m_warmth);
}

void Frontlight::setWarmth(int warmth) { lightSet(qMax(1, m_level), warmth); }

void Frontlight::setPreset(const QString &name)
{
    static const QStringList ok = { QStringLiteral("day"), QStringLiteral("evening"), QStringLiteral("night"),
                                    QStringLiteral("custom") };
    if (ok.contains(name)) run({ QStringLiteral("preset"), name });
}
