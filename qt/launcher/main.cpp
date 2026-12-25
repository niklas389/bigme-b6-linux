// b6-launcher: home screen of the B6 (einkd role launcher; the Home key brings it to the front). Qt port of
// the owner's inkpad-office launcher (device/launcher, commit 98c2509), docs/system-app.md "Launcher".
// Runs as user b6 (unit b6-launcher); data in $HOME/.config/b6-launcher (env B6_LAUNCHER_DIR).
// Tests: QT_QPA_PLATFORM=offscreen with LAUNCHER_SCREENSHOT=FILE (+ LAUNCHER_PAGE, LAUNCHER_TAP=x,y;...) saves
// the window and quits, as in inkpad-office.

#include "launcher.h"
#include "weather.h"

#include <QDir>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QPointingDevice>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickImageProvider>
#include <QQuickWindow>
#include <QStyleHints>
#include <QTimer>
#include <QTranslator>
#include <qpa/qwindowsysteminterface.h>
#include <QtQml/qqmlextensionplugin.h>

Q_IMPORT_QML_PLUGIN(B6UiPlugin)          // shared QML module (qt/common): Keyboard

// image://icons/<app id>/normal|pressed?<rev>: own PNG icons from the config
class IconProvider : public QQuickImageProvider
{
public:
    explicit IconProvider(Launcher *l) : QQuickImageProvider(QQuickImageProvider::Image), m_l(l) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &requested) override
    {
        const QString path = id.section('?', 0, 0);
        QImage img = m_l->icon(path.section('/', 0, -2), path.endsWith(QLatin1String("/pressed")));
        if (!img.isNull() && requested.isValid())
            img = img.scaled(requested, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        if (size)
            *size = img.size();
        return img;
    }

private:
    Launcher *m_l;
};

int main(int argc, char *argv[])
{
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("b6-launcher"));
    // A finger tap on the touch screen moves a few pixels; lists scroll only after a clear drag (inkpad M5).
    QGuiApplication::styleHints()->setStartDragDistance(48);
    QTranslator tr;
    if (tr.load(QLocale(), QStringLiteral("b6-launcher"), QStringLiteral("_"), QStringLiteral(":/i18n")))
        app.installTranslator(&tr);

    const QString iconFont = qEnvironmentVariable("B6_ICON_FONT").isEmpty()
                                 ? QStringLiteral("/usr/share/fonts/material/MaterialSymbolsRounded.ttf")
                                 : qEnvironmentVariable("B6_ICON_FONT");
    const int fid = QFontDatabase::addApplicationFont(iconFont);
    const QStringList fam = fid >= 0 ? QFontDatabase::applicationFontFamilies(fid) : QStringList();
    if (fam.isEmpty()) qWarning("b6-launcher: icon font missing");

    QString dataDir = qEnvironmentVariable("B6_LAUNCHER_DIR");
    if (dataDir.isEmpty()) dataDir = QDir::homePath() + QStringLiteral("/.config/b6-launcher");
    QDir().mkpath(dataDir);
    Launcher launcher(dataDir);
    Weather weather(launcher.configPath(), dataDir + QStringLiteral("/weather-cache.json"));
    QObject::connect(&launcher, &Launcher::changed, &weather, &Weather::reloadConfig);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("launcher"), &launcher);
    engine.rootContext()->setContextProperty(QStringLiteral("weather"), &weather);
    engine.rootContext()->setContextProperty(QStringLiteral("iconFamily"),
                                             fam.isEmpty() ? QStringLiteral("Material Symbols Rounded") : fam.first());
    engine.rootContext()->setContextProperty(QStringLiteral("initialPage"), qEnvironmentVariable("LAUNCHER_PAGE"));
    engine.addImageProvider(QStringLiteral("icons"), new IconProvider(&launcher));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("B6Launcher", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;
    auto *win = qobject_cast<QQuickWindow *>(engine.rootObjects().first());

    // In front again (Home, an app closed): the last book and the config again; network updates only then.
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, &launcher, [&](Qt::ApplicationState s) {
        const bool active = s == Qt::ApplicationActive;
        weather.setAutoRefresh(active);
        if (!active)
            return;
        launcher.refreshReading();
        if (weather.configured() && (!weather.updated().isValid() ||
                                     weather.updated() < QDateTime::currentDateTime().addSecs(-30 * 60)))
            weather.refresh();
    });
    QObject::connect(&launcher, &Launcher::restartRequested, &app, [] { QCoreApplication::exit(0); });
    QTimer::singleShot(5000, &weather, [&weather] { if (weather.configured()) weather.refresh(); });  // WiFi may come up late
    launcher.startBootApp();

    if (qEnvironmentVariableIsSet("LAUNCHER_SCREENSHOT")) {
        // LAUNCHER_TAP=x,y[;x,y...]: finger taps 400 ms apart before the screenshot (inkpad-office harness)
        const QStringList taps = qEnvironmentVariable("LAUNCHER_TAP").split(QLatin1Char(';'), Qt::SkipEmptyParts);
        static QPointingDevice *touch = new QPointingDevice(
            QStringLiteral("test touch"), 99, QInputDevice::DeviceType::TouchScreen, QPointingDevice::PointerType::Finger,
            QInputDevice::Capability::Position | QInputDevice::Capability::Area, 1, 0);
        QWindowSystemInterface::registerInputDevice(touch);
        for (int i = 0; i < taps.size(); ++i) {
            const QStringList xy = taps[i].split(QLatin1Char(','));
            if (xy.size() != 2)
                continue;
            const QPointF pt(xy[0].toDouble(), xy[1].toDouble());
            QTimer::singleShot(800 + 400 * i, &app, [win, pt] {
                auto send = [&](QEventPoint::State st, QPointF p) {
                    QWindowSystemInterface::TouchPoint tp;
                    tp.id = 1;
                    tp.state = st;
                    tp.area = QRectF(win->mapToGlobal(p) - QPointF(4, 4), QSizeF(8, 8));
                    tp.normalPosition = QPointF(p.x() / win->width(), p.y() / win->height());
                    tp.pressure = st == QEventPoint::State::Released ? 0 : 1;
                    QWindowSystemInterface::handleTouchEvent<QWindowSystemInterface::SynchronousDelivery>(win, touch, {tp});
                };
                send(QEventPoint::State::Pressed, pt);
                send(QEventPoint::State::Released, pt);
            });
        }
        const int delay = qEnvironmentVariableIntValue("LAUNCHER_SHOT_DELAY_MS");   // e.g. wait for the weather
        QTimer::singleShot(1500 + 400 * taps.size() + delay, &app, [win] {
            win->grabWindow().save(qEnvironmentVariable("LAUNCHER_SCREENSHOT"));
            QCoreApplication::quit();
        });
    }
    return app.exec();
}
