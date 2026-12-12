// b6-system: the resident system app (docs/system-app.md): status bar now (Q2), quick menu, power menu and
// notices later. One process, one einkd connection per window (qt/qpa). Runs as user b6.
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
    qmlRegisterSingletonInstance("B6System", 1, 0, "Sys", &sys);
    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("B6System", "StatusBar");
    return engine.rootObjects().isEmpty() ? 1 : app.exec();
}
