// Qt platform plugin "einkd" (docs/system-app.md section 3; protocol einkd/einkd_proto.h).
//
// Every top-level window is one einkd connection and one surface. The window's QML/QObject properties steer it
// (all optional, read when the window is created):
//   b6Role         "app" (default), "launcher", "statusbar", "overlay"
//   b6Name         app name for einkd (policies, title in the bar); default: the application name
//   b6Fullscreen   true: the app covers the status bar
//   b6SleepAware   true: the app gets b6Sleeping = true before the device sleeps (draw a sleep screen)
//   b6OwnProfile   true: refresh-profile choices go to the app (b6Profile) instead of being applied by einkd
//   b6Refresh      default refresh class of this window's updates: auto (default), full, partial, ui, fast, a2
//   b6RefreshNext  refresh class for the next update only; the plugin resets it to "" after use
// The plugin writes back (declare them in QML to bind to them):
//   b6Visible (bool), b6Sleeping (bool), b6Profile (int), b6FocusName / b6FocusRole / b6FocusProfile /
//   b6FocusFlags (status bar, overlay), b6Page + b6PageSerial (overlay), b6Launch + b6LaunchSerial (launcher),
//   b6Rotation (int, EINKD_ROT_*: system rotation; the window size follows by CONFIGURE).
// Rendering: RGB32 backing store (Qt's fast raster paths), converted to Y8 into the einkd surface on flush; the
// flushed rectangles go to einkd as DAMAGE. Touch arrives as MT type B in surface coordinates, keys as evdev codes.
#pragma once
#include <QImage>
#include <QPointer>
#include <QRect>
#include <QTimer>
#include <qpa/qplatformbackingstore.h>
#include <qpa/qplatformintegration.h>
#include <qpa/qplatformscreen.h>
#include <qpa/qplatformwindow.h>
#include <qpa/qwindowsysteminterface.h>

class QSocketNotifier;
class QPointingDevice;
struct einkd_input;
struct einkd_key;

class QEinkdScreen : public QPlatformScreen
{
public:
    QRect geometry() const override;
    // what Qt renders into (pixmaps, caches): with alpha, else transparent parts (rounded corners of cached
    // shapes) come out black; the panel's Y8 is made on flush
    int depth() const override { return 32; }
    QImage::Format format() const override { return QImage::Format_ARGB32_Premultiplied; }
    QSizeF physicalSize() const override;
    QDpi logicalDpi() const override { return QDpi(300, 300); }
    QDpi logicalBaseDpi() const override { return QDpi(300, 300); }   // device pixel ratio 1: tokens are pixels
    QString name() const override { return QStringLiteral("einkd"); }
    Qt::ScreenOrientation nativeOrientation() const override { return Qt::PortraitOrientation; }
    Qt::ScreenOrientation orientation() const override;
    // einkd's system rotation (ORIENT, EINKD_ROT_*): landscape swaps the size; Qt gets geometry + orientation
    void setRotation(int rot);
    int rotation() const { return m_rot; }

private:
    int m_rot = 0;
};

class QEinkdWindow : public QPlatformWindow
{
public:
    explicit QEinkdWindow(QWindow *w);
    ~QEinkdWindow() override;
    void setGeometry(const QRect &rect) override;
    void setVisible(bool visible) override;
    void requestActivateWindow() override;
    WId winId() const override { return m_id; }
    bool connected() const { return m_fd >= 0 && m_shm; }
    QSize surfaceSize() const { return m_rect.size(); }
    void flushY8(const QImage &src, const QRegion &region);

private:
    bool hello();
    void readMessages();
    void handle(const void *msg, int len);
    void input(const einkd_input &in);
    void key(const einkd_key &k);
    void sendSleepReady();
    void prop(const char *name, const QVariant &v);
    int refreshClass();

    int m_fd = -1;
    WId m_id = 0;
    QRect m_rect;
    uchar *m_shm = nullptr;
    size_t m_shmLen = 0;
    int m_stride = 0;
    QSocketNotifier *m_notifier = nullptr;
    bool m_sleepAware = false;
    quint32 m_sleepSerial = 0;
    bool m_sleepPending = false;
    QTimer m_sleepTimer;
    int m_pageSerial = 0, m_launchSerial = 0;
    // touch state (MT protocol B)
    struct Slot { int id = -1, x = 0, y = 0; bool down = false, changed = false, wasDown = false; };
    Slot m_slots[10];
    int m_slot = 0;
};

class QEinkdBackingStore : public QPlatformBackingStore
{
public:
    explicit QEinkdBackingStore(QWindow *w) : QPlatformBackingStore(w) {}
    QPaintDevice *paintDevice() override { return &m_image; }
    void flush(QWindow *window, const QRegion &region, const QPoint &offset) override;
    void resize(const QSize &size, const QRegion &staticContents) override;
    QImage toImage() const override { return m_image; }

private:
    QImage m_image;
};

class QEinkdIntegration : public QPlatformIntegration
{
public:
    QEinkdIntegration();
    ~QEinkdIntegration() override;
    void initialize() override;
    bool hasCapability(Capability cap) const override;
    QPlatformWindow *createPlatformWindow(QWindow *window) const override;
    QPlatformBackingStore *createPlatformBackingStore(QWindow *window) const override;
    QAbstractEventDispatcher *createEventDispatcher() const override;
    QPlatformFontDatabase *fontDatabase() const override;
    QPlatformServices *services() const override;
    QPlatformNativeInterface *nativeInterface() const override;
    static const QPointingDevice *touchDevice();

private:
    QEinkdScreen *m_screen = nullptr;
    mutable QPlatformFontDatabase *m_fonts = nullptr;
    mutable QPlatformServices *m_services = nullptr;       // fontconfig setup asks it (null: crash)
    mutable QPlatformNativeInterface *m_native = nullptr;
};
