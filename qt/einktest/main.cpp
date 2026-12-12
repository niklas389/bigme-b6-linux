// Q1 panel test app (docs/system-app.md): software scene graph, QML from the module, prints its events on stdout
// (host test: tools/tests/test_qt_qpa.py).
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>

int main(int argc, char **argv)
{
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("einktest"));
    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("B6EinkTest", "Main");
    return engine.rootObjects().isEmpty() ? 1 : app.exec();
}
