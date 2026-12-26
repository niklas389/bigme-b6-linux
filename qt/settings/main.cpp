// b6-settings: the Settings app (docs/system-app.md "Settings"), user b6. Root actions only through
// b6-settings-helper (helper.h) and polkit (timedated, localed, systemctl restart of the UI).
// Test harness: SETTINGS_PAGE = first page (e.g. Wifi); SETTINGS_SCRIPT = steps 400 ms apart, separated by ';':
// "x,y" tap, "obj:NAME" tap on the centre of the visible item with that objectName, "back" Back key,
// "shot:PATH" screenshot, "texts:PATH" the visible texts (one per line), "type:TEXT" text into the focused field,
// "waitMS" an extra pause; SETTINGS_SIZE = WxH of the window (the offscreen platform keeps 1072x1384 otherwise); the app quits after the last step.
#include "bluetooth.h"
#include "helper.h"
#include "settings.h"
#include "wifi.h"

#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QStyleHints>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <QTranslator>
#include <QtQml>
#include <QtQml/qqmlextensionplugin.h>
#include <qpa/qwindowsysteminterface.h>

Q_IMPORT_QML_PLUGIN(B6UiPlugin)          // shared QML module (qt/common), static

static QQuickItem *findVisible(QQuickItem *it, const QString &name)
{
    if (!it->isVisible()) return nullptr;
    if (it->objectName() == name) return it;
    for (QQuickItem *c : it->childItems())
        if (QQuickItem *f = findVisible(c, name)) return f;
    return nullptr;
}

static void texts(QQuickItem *it, QStringList &out)
{
    if (!it->isVisible() || it->opacity() == 0) return;
    const QVariant t = it->property("text");
    if (t.isValid() && it->inherits("QQuickText") && !t.toString().isEmpty()) out << t.toString();
    for (QQuickItem *c : it->childItems()) texts(c, out);
}

static void script(QGuiApplication &app, QQuickWindow *win)
{
    const QStringList steps = qEnvironmentVariable("SETTINGS_SCRIPT").split(QLatin1Char(';'), Qt::SkipEmptyParts);
    static QPointingDevice *touch = new QPointingDevice(
        QStringLiteral("test touch"), 99, QInputDevice::DeviceType::TouchScreen, QPointingDevice::PointerType::Finger,
        QInputDevice::Capability::Position | QInputDevice::Capability::Area, 1, 0);
    QWindowSystemInterface::registerInputDevice(touch);
    int at = 1000;
    for (const QString &s : steps) {
        QTimer::singleShot(at, &app, [win, s] {
            if (s == QLatin1String("back")) {
                QKeyEvent p(QEvent::KeyPress, Qt::Key_Back, Qt::NoModifier), r(QEvent::KeyRelease, Qt::Key_Back, Qt::NoModifier);
                QCoreApplication::sendEvent(win, &p);
                QCoreApplication::sendEvent(win, &r);
            } else if (s.startsWith(QLatin1String("shot:"))) {
                win->grabWindow().save(s.mid(5));
            } else if (s.startsWith(QLatin1String("texts:"))) {
                QStringList out;
                texts(win->contentItem(), out);
                QFile f(s.mid(6));
                if (f.open(QIODevice::WriteOnly)) f.write(out.join(QLatin1Char('\n')).toUtf8() + '\n');
            } else if (s.startsWith(QLatin1String("wait"))) {
            } else if (s.startsWith(QLatin1String("type:"))) {
                QKeyEvent k(QEvent::KeyPress, 0, Qt::NoModifier, s.mid(5));
                if (QQuickItem *f = win->activeFocusItem()) QCoreApplication::sendEvent(f, &k);
            } else {
                QPointF pt;
                if (s.startsWith(QLatin1String("obj:"))) {
                    QQuickItem *it = findVisible(win->contentItem(), s.mid(4));
                    if (!it) { qWarning("script: no visible item %s", qPrintable(s.mid(4))); return; }
                    pt = it->mapToScene(QPointF(it->width() / 2, it->height() / 2));
                } else {
                    const QStringList xy = s.split(QLatin1Char(','));
                    pt = QPointF(xy.value(0).toDouble(), xy.value(1).toDouble());
                }
                auto send = [&](QEventPoint::State st) {
                    QWindowSystemInterface::TouchPoint tp;
                    tp.id = 1;
                    tp.state = st;
                    tp.area = QRectF(win->mapToGlobal(pt) - QPointF(4, 4), QSizeF(8, 8));
                    tp.normalPosition = QPointF(pt.x() / win->width(), pt.y() / win->height());
                    tp.pressure = st == QEventPoint::State::Released ? 0 : 1;
                    QWindowSystemInterface::handleTouchEvent<QWindowSystemInterface::SynchronousDelivery>(win, touch, { tp });
                };
                send(QEventPoint::State::Pressed);
                send(QEventPoint::State::Released);
            }
        });
        at += s.startsWith(QLatin1String("wait")) ? s.mid(4).toInt() : 400;
    }
    QTimer::singleShot(at + 200, &app, &QCoreApplication::quit);
}

int main(int argc, char **argv)
{
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("settings"));
    QTranslator tr;                                  // de_DE etc. from LANG; English is the source language
    if (tr.load(QLocale(), QStringLiteral("b6-settings"), QStringLiteral("_"), QStringLiteral(":/i18n")))
        app.installTranslator(&tr);
    if (QFontDatabase::addApplicationFont(qEnvironmentVariable("B6_ICON_FONT").isEmpty()
            ? QStringLiteral("/usr/share/fonts/material/MaterialSymbolsRounded.ttf") : qEnvironmentVariable("B6_ICON_FONT")) < 0)
        qWarning("b6-settings: icon font missing");
    QGuiApplication::styleHints()->setStartDragDistance(48);

    Helper helper;
    Settings settings(&helper);
    Wifi wifi(&helper);
    Bluetooth bluetooth;
    qmlRegisterSingletonInstance("B6Settings", 1, 0, "S", &settings);
    qmlRegisterSingletonInstance("B6Settings", 1, 0, "Wifi", &wifi);
    qmlRegisterSingletonInstance("B6Settings", 1, 0, "Bt", &bluetooth);
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("initialPage"), qEnvironmentVariable("SETTINGS_PAGE"));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("B6Settings", "Main");
    if (engine.rootObjects().isEmpty()) return 1;
    if (qEnvironmentVariableIsSet("SETTINGS_SIZE")) {
        const QStringList wh = qEnvironmentVariable("SETTINGS_SIZE").split(QLatin1Char('x'));
        qobject_cast<QQuickWindow *>(engine.rootObjects().first())->resize(wh.value(0).toInt(), wh.value(1).toInt());
    }
    if (qEnvironmentVariableIsSet("SETTINGS_SCRIPT"))
        script(app, qobject_cast<QQuickWindow *>(engine.rootObjects().first()));
    return app.exec();
}
