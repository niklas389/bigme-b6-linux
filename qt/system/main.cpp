// b6-system: the resident system app (docs/system-app.md): status bar (Q2), overlay with quick menu, advanced
// refresh and power menu (Q3); notices later. One process, one einkd connection per window (qt/qpa). Runs as user b6.
#include "actions.h"
#include "systemstate.h"

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QtQml>

int main(int argc, char **argv)
{
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("b6-system"));
    SystemState sys;
    Actions act;
    qmlRegisterSingletonInstance("B6System", 1, 0, "Sys", &sys);
    qmlRegisterSingletonInstance("B6System", 1, 0, "Act", &act);
    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("B6System", "StatusBar");
    engine.loadFromModule("B6System", "Overlay");
    return engine.rootObjects().isEmpty() ? 1 : app.exec();
}
