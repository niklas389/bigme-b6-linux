// Q0 smoke test (docs/system-app.md): load Main.qml with the software scene graph (no GPU on mainline);
// "--grab FILE" saves the first rendered frame and exits (host test with QT_QPA_PLATFORM=offscreen).
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTimer>
#include <cstdio>

int main(int argc, char **argv)
{
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QGuiApplication app(argc, argv);
    QString grab;
    const QStringList args = app.arguments();
    const qsizetype i = args.indexOf(QStringLiteral("--grab"));
    if (i > 0 && i + 1 < args.size())
        grab = args.at(i + 1);

    QQmlApplicationEngine engine;
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     [] { QCoreApplication::exit(1); }, Qt::QueuedConnection);
    engine.loadFromModule("B6Hello", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;
    auto *win = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    if (!win)
        return 1;
    if (!grab.isEmpty()) {
        QObject::connect(win, &QQuickWindow::frameSwapped, &app, [win, grab] {
            const QImage img = win->grabWindow();
            const bool ok = !img.isNull() && img.save(grab);
            std::printf("grab %s: %dx%d %s\n", qPrintable(grab), img.width(), img.height(), ok ? "ok" : "failed");
            QCoreApplication::exit(ok ? 0 : 1);
        }, Qt::QueuedConnection);
        QTimer::singleShot(10000, &app, [] { std::printf("grab: no frame\n"); QCoreApplication::exit(1); });
    }
    return app.exec();
}
