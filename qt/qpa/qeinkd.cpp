// Qt platform plugin "einkd": see qeinkd.h for the window properties, docs/system-app.md section 3 for the design.
#include "qeinkd.h"

#include "einkd_proto.h"

#include <QCoreApplication>
#include <QPointingDevice>
#include <QSocketNotifier>
#include <QVariant>
#include <QWindow>
#include <QtGui/private/qgenericunixeventdispatcher_p.h>
#include <QtGui/private/qgenericunixfontdatabase_p.h>
#include <QtGui/private/qgenericunixservices_p.h>
#include <qpa/qplatformnativeinterface.h>
#include <qpa/qplatformintegrationplugin.h>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static WId g_nextId = 1;
static QPointingDevice *g_touch = nullptr;
static QEinkdScreen *g_screen = nullptr;

// ---------------------------------------------------------------- screen

QRect QEinkdScreen::geometry() const
{
    return m_rot & 1 ? QRect(0, 0, EINKD_SCREEN_H, EINKD_SCREEN_W) : QRect(0, 0, EINKD_SCREEN_W, EINKD_SCREEN_H);
}

QSizeF QEinkdScreen::physicalSize() const   // 300 dpi
{
    const QSize s = geometry().size();
    return QSizeF(s.width() * 25.4 / 300.0, s.height() * 25.4 / 300.0);
}

Qt::ScreenOrientation QEinkdScreen::orientation() const
{
    switch (m_rot) {
    case EINKD_ROT_CW: return Qt::LandscapeOrientation;
    case EINKD_ROT_UPSIDE_DOWN: return Qt::InvertedPortraitOrientation;
    case EINKD_ROT_CCW: return Qt::InvertedLandscapeOrientation;
    default: return Qt::PortraitOrientation;
    }
}

void QEinkdScreen::setRotation(int rot)
{
    rot &= 3;
    if (rot == m_rot) return;
    m_rot = rot;
    QWindowSystemInterface::handleScreenGeometryChange(screen(), geometry(), geometry());
    QWindowSystemInterface::handleScreenOrientationChange(screen(), orientation());
}

// ---------------------------------------------------------------- window

static int roleOf(const QString &r)
{
    if (r == QLatin1String("launcher")) return EINKD_ROLE_LAUNCHER;
    if (r == QLatin1String("statusbar")) return EINKD_ROLE_STATUSBAR;
    if (r == QLatin1String("overlay")) return EINKD_ROLE_OVERLAY;
    return EINKD_ROLE_APP;
}

static int refreshOf(const QString &r)
{
    static const char *const names[] = { "auto", "full", "partial", "ui", "fast", "a2" };
    for (int i = 0; i < EINKD_RF_N; i++)
        if (r == QLatin1String(names[i])) return i;
    return -1;
}

QEinkdWindow::QEinkdWindow(QWindow *w) : QPlatformWindow(w), m_id(g_nextId++)
{
    m_sleepTimer.setSingleShot(true);
    QObject::connect(&m_sleepTimer, &QTimer::timeout, [this] { sendSleepReady(); });
    if (!hello()) {
        qWarning("qeinkd: no einkd surface for window \"%s\"", qPrintable(w->title()));
        m_rect = QRect(0, 0, EINKD_SCREEN_W, EINKD_SCREEN_H);
    }
    QPlatformWindow::setGeometry(m_rect);
    QWindowSystemInterface::handleGeometryChange(window(), m_rect);
}

QEinkdWindow::~QEinkdWindow()
{
    delete m_notifier;
    if (m_shm) munmap(m_shm, m_shmLen);
    if (m_fd >= 0) ::close(m_fd);
}

bool QEinkdWindow::hello()
{
    const QByteArray path = qEnvironmentVariableIsEmpty("EINKD_SOCK") ? QByteArray(EINKD_SOCK_PATH)
                                                                       : qgetenv("EINKD_SOCK");
    m_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    sockaddr_un a = {};
    a.sun_family = AF_UNIX;
    if (m_fd < 0 || path.size() >= int(sizeof a.sun_path)) return false;
    memcpy(a.sun_path, path.constData(), path.size());
    if (::connect(m_fd, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0) {
        qWarning("qeinkd: connect %s: %s", path.constData(), strerror(errno));
        ::close(m_fd);
        m_fd = -1;
        return false;
    }
    QWindow *w = window();
    m_sleepAware = w->property("b6SleepAware").toBool();
    einkd_hello h = {};
    h.h = { EINKD_MAGIC2, EINKD_HELLO, sizeof h };
    h.version = EINKD_PROTO_VERSION;
    h.role = roleOf(w->property("b6Role").toString());
    h.flags = EINKD_FL_KEYS | (w->property("b6Fullscreen").toBool() ? EINKD_FL_FULLSCREEN : 0) |
              (m_sleepAware ? EINKD_FL_SLEEP : 0) | (w->property("b6OwnProfile").toBool() ? EINKD_FL_PROFILE : 0);
    QString name = w->property("b6Name").toString();
    if (name.isEmpty()) name = QCoreApplication::applicationName();
    strncpy(h.name, name.toUtf8().constData(), sizeof h.name - 1);
    if (send(m_fd, &h, sizeof h, MSG_NOSIGNAL) != sizeof h) return false;
    // CONFIGURE comes first for a surface; anything before it is handled as usual
    pollfd p = { m_fd, POLLIN, 0 };
    while (!m_shm && poll(&p, 1, 3000) == 1) {
        einkd_msg m;
        const ssize_t n = recv(m_fd, &m, sizeof m, 0);
        if (n <= 0) break;
        handle(&m, int(n));
    }
    if (!m_shm) {
        qWarning("qeinkd: einkd sent no surface (role refused?)");
        ::close(m_fd);
        m_fd = -1;
        return false;
    }
    m_notifier = new QSocketNotifier(m_fd, QSocketNotifier::Read);
    QObject::connect(m_notifier, &QSocketNotifier::activated, [this] { readMessages(); });
    return true;
}

void QEinkdWindow::readMessages()
{
    einkd_msg m;
    for (;;) {
        const ssize_t n = recv(m_fd, &m, sizeof m, MSG_DONTWAIT);
        if (n > 0) { handle(&m, int(n)); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        qWarning("qeinkd: einkd closed the connection");   // einkd restarted: the app restarts with it (unit)
        m_notifier->setEnabled(false);
        QCoreApplication::exit(3);
        return;
    }
}

void QEinkdWindow::prop(const char *name, const QVariant &v)
{
    window()->setProperty(name, v);
}

static QString text(const char *s, size_t max) { return QString::fromUtf8(s, int(strnlen(s, max))); }

void QEinkdWindow::handle(const void *msg, int len)
{
    const auto *hd = static_cast<const einkd_hdr *>(msg);
    if (len < int(sizeof *hd) || hd->magic != EINKD_MAGIC2) return;
    const auto *m = static_cast<const einkd_msg *>(msg);
    switch (hd->type) {
    case EINKD_CONFIGURE: {
        if (len < int(sizeof m->configure)) return;
        const einkd_configure &c = m->configure;
        const QRect r(c.x, c.y, c.w, c.h_);
        const QString shm = text(c.shm, sizeof c.shm);
        const int fd = open(shm.toUtf8().constData(), O_RDWR | O_CLOEXEC);
        if (fd < 0) { qWarning("qeinkd: open %s: %s", qPrintable(shm), strerror(errno)); return; }
        const size_t l = size_t(c.stride) * c.h_;
        void *p = mmap(nullptr, l, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        ::close(fd);
        if (p == MAP_FAILED) return;
        if (m_shm) munmap(m_shm, m_shmLen);
        m_shm = static_cast<uchar *>(p);
        m_shmLen = l;
        m_stride = c.stride;
        const bool moved = r != m_rect && !m_rect.isNull();
        m_rect = r;
        if (moved) {
            QPlatformWindow::setGeometry(m_rect);
            QWindowSystemInterface::handleGeometryChange(window(), m_rect);
            QWindowSystemInterface::handleExposeEvent(window(), QRect(QPoint(), m_rect.size()));
        }
        break;
    }
    case EINKD_ORIENT:
        if (len < int(sizeof m->orient)) return;
        if (g_screen) g_screen->setRotation(m->orient.rotation);
        prop("b6Rotation", int(m->orient.rotation & 3));
        break;
    case EINKD_VISIBLE: prop("b6Visible", true); break;
    case EINKD_HIDDEN: prop("b6Visible", false); break;
    case EINKD_INPUT:
        if (len >= int(offsetof(einkd_input, ev))) input(m->input);
        break;
    case EINKD_KEY:
        if (len >= int(sizeof m->key)) key(m->key);
        break;
    case EINKD_PREPARE_SLEEP:
        if (len < int(sizeof m->sleep) || !m_sleepAware) return;
        m_sleepSerial = m->sleep.serial;
        m_sleepPending = true;
        prop("b6Sleeping", true);
        window()->requestUpdate();
        // the sleep screen's flush answers; an unchanged screen flushes nothing: answer anyway in time
        m_sleepTimer.start(int(qBound(100u, m->sleep.deadline_ms / 2, 1500u)));
        break;
    case EINKD_RESUMED: prop("b6Sleeping", false); break;
    case EINKD_FOCUS:
        if (len < int(sizeof m->focus)) return;
        prop("b6FocusName", text(m->focus.name, sizeof m->focus.name));
        prop("b6FocusRole", int(m->focus.role));
        prop("b6FocusFlags", int(m->focus.flags));
        prop("b6FocusProfile", int(m->focus.profile));
        break;
    case EINKD_PROFILE:
        if (len >= int(sizeof m->profile)) prop("b6Profile", int(m->profile.profile));
        break;
    case EINKD_PAGE:
        if (len < int(sizeof m->page)) return;
        prop("b6Page", int(m->page.page));
        prop("b6PageSerial", ++m_pageSerial);
        break;
    case EINKD_LAUNCH:
        if (len < int(sizeof m->launch)) return;
        prop("b6Launch", text(m->launch.app, sizeof m->launch.app));
        prop("b6LaunchSerial", ++m_launchSerial);
        break;
    default:
        break;
    }
}

static int qtKey(int code)
{
    switch (code) {
    case KEY_BACK: return Qt::Key_Back;
    case KEY_MENU: return Qt::Key_Menu;
    case KEY_HOME: return Qt::Key_HomePage;
    case KEY_PAGEDOWN: return Qt::Key_PageDown;
    case KEY_PAGEUP: return Qt::Key_PageUp;
    case KEY_VOLUMEDOWN: return Qt::Key_VolumeDown;
    case KEY_VOLUMEUP: return Qt::Key_VolumeUp;
    case KEY_POWER: return Qt::Key_PowerOff;
    default: return Qt::Key_unknown;
    }
}

// External keyboard. Esc is the apps' Back key; text comes from einkd (layout), with Ctrl/Alt/Super held it only
// names the key of a shortcut.
void QEinkdWindow::key(const einkd_key &k)
{
    static const QHash<int, int> keys = {
        { KEY_ESC, Qt::Key_Back }, { KEY_BACKSPACE, Qt::Key_Backspace }, { KEY_TAB, Qt::Key_Tab },
        { KEY_ENTER, Qt::Key_Return }, { KEY_KPENTER, Qt::Key_Enter }, { KEY_DELETE, Qt::Key_Delete },
        { KEY_INSERT, Qt::Key_Insert }, { KEY_HOME, Qt::Key_Home }, { KEY_END, Qt::Key_End },
        { KEY_UP, Qt::Key_Up }, { KEY_DOWN, Qt::Key_Down }, { KEY_LEFT, Qt::Key_Left }, { KEY_RIGHT, Qt::Key_Right },
        { KEY_PAGEUP, Qt::Key_PageUp }, { KEY_PAGEDOWN, Qt::Key_PageDown }, { KEY_COMPOSE, Qt::Key_Menu },
        { KEY_LEFTSHIFT, Qt::Key_Shift }, { KEY_RIGHTSHIFT, Qt::Key_Shift }, { KEY_LEFTCTRL, Qt::Key_Control },
        { KEY_RIGHTCTRL, Qt::Key_Control }, { KEY_LEFTALT, Qt::Key_Alt }, { KEY_RIGHTALT, Qt::Key_AltGr },
        { KEY_LEFTMETA, Qt::Key_Meta }, { KEY_RIGHTMETA, Qt::Key_Meta }, { KEY_CAPSLOCK, Qt::Key_CapsLock },
    };
    const QString text = QString::fromUtf8(k.text, qstrnlen(k.text, sizeof k.text));
    Qt::KeyboardModifiers m;
    m.setFlag(Qt::ShiftModifier, k.mods & EINKD_MOD_SHIFT);
    m.setFlag(Qt::ControlModifier, k.mods & EINKD_MOD_CTRL);
    m.setFlag(Qt::AltModifier, k.mods & EINKD_MOD_ALT);
    m.setFlag(Qt::MetaModifier, k.mods & EINKD_MOD_META);
    int code = keys.value(k.code, Qt::Key_unknown);
    if (!text.isEmpty()) code = text.at(0).toUpper().unicode();
    else if (k.code >= KEY_F1 && k.code <= KEY_F10) code = Qt::Key_F1 + k.code - KEY_F1;
    if (code == Qt::Key_Tab && (m & Qt::ShiftModifier)) code = Qt::Key_Backtab;
    const bool shortcut = m & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    QWindowSystemInterface::handleExtendedKeyEvent(window(), k.value ? QEvent::KeyPress : QEvent::KeyRelease, code, m,
                                                   k.code, 0, 0, shortcut ? QString() : text, k.value == 2);
}

void QEinkdWindow::input(const einkd_input &in)
{
    const int count = qMin<int>(in.count, EINKD_INPUT_MAX);
    for (int i = 0; i < count; i++) {
        const einkd_event &e = in.ev[i];
        Slot &s = m_slots[m_slot];
        if (e.type == EV_ABS) {
            switch (e.code) {
            case ABS_MT_SLOT: m_slot = qBound(0, e.value, 9); break;
            case ABS_MT_TRACKING_ID:
                s.down = e.value >= 0;
                if (s.down) s.id = e.value;
                s.changed = true;
                break;
            case ABS_MT_POSITION_X: s.x = e.value; s.changed = true; break;
            case ABS_MT_POSITION_Y: s.y = e.value; s.changed = true; break;
            default: break;
            }
        } else if (e.type == EV_KEY) {
            if (e.code >= BTN_MISC && e.code < KEY_OK) continue;           // BTN_TOUCH, tool bits: not keys
            const QEvent::Type t = e.value ? QEvent::KeyPress : QEvent::KeyRelease;
            QWindowSystemInterface::handleExtendedKeyEvent(window(), t, qtKey(e.code), Qt::NoModifier, e.code, 0, 0,
                                                           QString(), e.value == 2);
        } else if (e.type == EV_SYN && e.code == SYN_REPORT) {
            QList<QWindowSystemInterface::TouchPoint> pts;
            bool any = false;
            for (int k = 0; k < 10; k++) {
                Slot &t = m_slots[k];
                if (!t.down && !t.wasDown) { t.changed = false; continue; }
                QWindowSystemInterface::TouchPoint tp;
                tp.id = k;
                if (t.down && !t.wasDown) tp.state = QEventPoint::State::Pressed;
                else if (!t.down) tp.state = QEventPoint::State::Released;
                else tp.state = t.changed ? QEventPoint::State::Updated : QEventPoint::State::Stationary;
                any |= tp.state != QEventPoint::State::Stationary;
                const QPointF sp(m_rect.x() + t.x, m_rect.y() + t.y);       // screen coordinates
                tp.area = QRectF(0, 0, 1, 1);
                tp.area.moveCenter(sp);
                const QSizeF ss = g_screen ? QSizeF(g_screen->geometry().size()) : QSizeF(EINKD_SCREEN_W, EINKD_SCREEN_H);
                tp.normalPosition = QPointF(sp.x() / ss.width(), sp.y() / ss.height());
                tp.pressure = t.down ? 1 : 0;
                pts.append(tp);
                t.wasDown = t.down;
                t.changed = false;
            }
            if (any)
                QWindowSystemInterface::handleTouchEvent(window(), QEinkdIntegration::touchDevice(), pts);
        }
    }
}

int QEinkdWindow::refreshClass()
{
    QWindow *w = window();
    const QString next = w->property("b6RefreshNext").toString();
    if (!next.isEmpty()) {
        w->setProperty("b6RefreshNext", QString());
        const int r = refreshOf(next);
        if (r >= 0) return r;
    }
    const int r = refreshOf(w->property("b6Refresh").toString());
    return r >= 0 ? r : EINKD_RF_AUTO;
}

void QEinkdWindow::flushY8(const QImage &src, const QRegion &region)
{
    if (!connected()) return;
    const QRect bounds(QPoint(), m_rect.size());
    QList<QRect> rects;
    for (const QRect &r0 : region) {
        const QRect r = r0 & bounds & src.rect();
        if (r.isEmpty()) continue;
        for (int y = r.top(); y <= r.bottom(); y++) {
            const QRgb *s = reinterpret_cast<const QRgb *>(src.constScanLine(y)) + r.left();
            uchar *d = m_shm + size_t(y) * m_stride + r.left();
            for (int x = 0; x < r.width(); x++) {
                const QRgb p = s[x];
                d[x] = uchar((qRed(p) * 77 + qGreen(p) * 150 + qBlue(p) * 29 + 128) >> 8);
            }
        }
        rects.append(r);
    }
    if (rects.isEmpty()) return;
    if (rects.size() > 4) {                                   // einkd merges into one rectangle anyway
        QRect b;
        for (const QRect &r : rects) b |= r;
        rects = { b };
    }
    const int rf = refreshClass();
    for (const QRect &r : rects) {
        einkd_damage d = {};
        d.h = { EINKD_MAGIC2, EINKD_DAMAGE, sizeof d };
        d.x = r.x(); d.y = r.y(); d.w = r.width(); d.h_ = r.height();
        d.refresh = rf;
        send(m_fd, &d, sizeof d, MSG_NOSIGNAL);
    }
    if (m_sleepPending) sendSleepReady();
}

void QEinkdWindow::sendSleepReady()
{
    if (!m_sleepPending || m_fd < 0) return;
    m_sleepPending = false;
    m_sleepTimer.stop();
    einkd_sleep s = {};
    s.h = { EINKD_MAGIC2, EINKD_SLEEP_READY, sizeof s };
    s.serial = m_sleepSerial;
    send(m_fd, &s, sizeof s, MSG_NOSIGNAL);
}

void QEinkdWindow::setGeometry(const QRect &)
{
    // einkd owns the layout: the surface rectangle is the only geometry
    QPlatformWindow::setGeometry(m_rect);
    QWindowSystemInterface::handleGeometryChange(window(), m_rect);
}

void QEinkdWindow::setVisible(bool visible)
{
    QPlatformWindow::setVisible(visible);
    QWindowSystemInterface::handleExposeEvent(window(), visible ? QRect(QPoint(), m_rect.size()) : QRect());
    if (visible) requestActivateWindow();
}

void QEinkdWindow::requestActivateWindow()
{
    const int role = roleOf(window()->property("b6Role").toString());
    if (role != EINKD_ROLE_STATUSBAR)                   // the bar never takes keys
        QWindowSystemInterface::handleFocusWindowChanged(window(), Qt::ActiveWindowFocusReason);
}

// ---------------------------------------------------------------- backing store

void QEinkdBackingStore::resize(const QSize &size, const QRegion &)
{
    if (m_image.size() == size) return;
    m_image = QImage(size, QImage::Format_RGB32);
    m_image.fill(Qt::white);
}

void QEinkdBackingStore::flush(QWindow *window, const QRegion &region, const QPoint &offset)
{
    auto *w = static_cast<QEinkdWindow *>(window->handle());
    if (w) w->flushY8(m_image, region.translated(offset));
}

// ---------------------------------------------------------------- integration

QEinkdIntegration::QEinkdIntegration() = default;

QEinkdIntegration::~QEinkdIntegration()
{
    g_screen = nullptr;
    if (m_screen) QWindowSystemInterface::handleScreenRemoved(m_screen);
    delete m_fonts;
    delete m_services;
    delete m_native;
}

// At boot the home screen and the status bar start together with einkd (their units do not wait for it: systemd
// is busy for 2 s then). Returns as soon as einkd accepts connections; after 5 s the windows report the failure.
static void waitForEinkd()
{
    const QByteArray path = qEnvironmentVariableIsEmpty("EINKD_SOCK") ? QByteArray(EINKD_SOCK_PATH)
                                                                       : qgetenv("EINKD_SOCK");
    sockaddr_un a = {};
    a.sun_family = AF_UNIX;
    if (path.size() >= int(sizeof a.sun_path)) return;
    memcpy(a.sun_path, path.constData(), path.size());
    for (int i = 0; i < 250; ++i) {
        const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        const bool ok = fd >= 0 && ::connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) == 0;
        if (fd >= 0) ::close(fd);
        if (ok) return;
        usleep(20000);
    }
}

void QEinkdIntegration::initialize()
{
    waitForEinkd();
    m_screen = new QEinkdScreen;
    g_screen = m_screen;
    QWindowSystemInterface::handleScreenAdded(m_screen, true);
    touchDevice();
}

const QPointingDevice *QEinkdIntegration::touchDevice()
{
    if (!g_touch) {
        g_touch = new QPointingDevice(QStringLiteral("einkd touch"), 1, QInputDevice::DeviceType::TouchScreen,
                                      QPointingDevice::PointerType::Finger,
                                      QInputDevice::Capability::Position | QInputDevice::Capability::Area |
                                          QInputDevice::Capability::NormalizedPosition,
                                      10, 0);
        QWindowSystemInterface::registerInputDevice(g_touch);
    }
    return g_touch;
}

bool QEinkdIntegration::hasCapability(Capability cap) const
{
    switch (cap) {
    case ThreadedPixmaps:
    case MultipleWindows:
    case NonFullScreenWindows:
        return true;
    default:
        return false;
    }
}

QPlatformWindow *QEinkdIntegration::createPlatformWindow(QWindow *window) const { return new QEinkdWindow(window); }

QPlatformBackingStore *QEinkdIntegration::createPlatformBackingStore(QWindow *window) const
{
    return new QEinkdBackingStore(window);
}

QAbstractEventDispatcher *QEinkdIntegration::createEventDispatcher() const { return createUnixEventDispatcher(); }

QPlatformFontDatabase *QEinkdIntegration::fontDatabase() const
{
    if (!m_fonts) m_fonts = new QGenericUnixFontDatabase;
    return m_fonts;
}

QPlatformServices *QEinkdIntegration::services() const
{
    if (!m_services) m_services = new QGenericUnixServices;
    return m_services;
}

QPlatformNativeInterface *QEinkdIntegration::nativeInterface() const
{
    if (!m_native) m_native = new QPlatformNativeInterface;
    return m_native;
}

// ---------------------------------------------------------------- plugin

class QEinkdIntegrationPlugin : public QPlatformIntegrationPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QPlatformIntegrationFactoryInterface_iid FILE "einkd.json")
public:
    QPlatformIntegration *create(const QString &key, const QStringList &) override
    {
        return key.compare(QLatin1String("einkd"), Qt::CaseInsensitive) ? nullptr : new QEinkdIntegration;
    }
};

#include "qeinkd.moc"
