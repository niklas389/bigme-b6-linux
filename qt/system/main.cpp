// b6-system: the resident system app (docs/system-app.md): status bar (Q2), overlay with quick menu, advanced
// refresh and power menu (Q3), battery notices (Q5). One process, one einkd connection per window (qt/qpa). Runs as user b6.
#include "actions.h"
#include "autorotate.h"
#include "systemstate.h"

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTranslator>
#include <QtQml>
#include <QtQml/qqmlextensionplugin.h>

Q_IMPORT_QML_PLUGIN(B6UiPlugin)          // shared QML module (qt/common), static

int main(int argc, char **argv)
{
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("b6-system"));
    QTranslator tr;                                  // de_DE etc. from LANG; English is the source language
    if (tr.load(QLocale(), QStringLiteral("b6-system"), QStringLiteral("_"), QStringLiteral(":/i18n")))
        app.installTranslator(&tr);
    SystemState sys;
    Actions act;
    qmlRegisterSingletonInstance("B6System", 1, 0, "Sys", &sys);
    qmlRegisterSingletonInstance("B6System", 1, 0, "Act", &act);
    AutoRotate rot;                                  // Q7: the accelerometer drives einkd's rotation while on
    QObject::connect(&rot, &AutoRotate::rotateRequested, &act, &Actions::rotate);
    qmlRegisterSingletonInstance("B6System", 1, 0, "AutoRot", &rot);
    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("B6System", "StatusBar");
    engine.loadFromModule("B6System", "Overlay");
    return engine.rootObjects().isEmpty() ? 1 : app.exec();
}
