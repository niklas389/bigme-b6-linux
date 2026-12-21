// b6-clockfont OUT.pgm [FAMILY [WEIGHT [HEIGHT]]]: the glyphs "0123456789:" of a font as einkd's clock atlas.
// einkd draws the clock on the sleep screen (einkd.c "Clock on the sleep screen") and has no font renderer; this
// runs once at boot (b6-clockfont.service, QT_QPA_PLATFORM=offscreen) with the UI font: FAMILY "sans-serif" is
// fontconfig's choice, as B6Ui's Style.font (Amazon Ember if installed, else Noto Sans). Defaults from the
// environment: B6_CLOCK_FAMILY, B6_CLOCK_WEIGHT (100..900, default 600), B6_CLOCK_HEIGHT (digit height in px, 150).
// Atlas: PGM (P5, maxval 255), 11 cells side by side, value = ink coverage. All cells have the width of the
// widest digit (tabular), each glyph centred in its cell; rows = the digits' height (top of "0" to the baseline,
// with the round digits' overshoot).
#include <QFile>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <cmath>
#include <cstdio>

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    const QStringList a = app.arguments();
    if (a.size() < 2) {
        fprintf(stderr, "usage: b6-clockfont OUT.pgm [FAMILY [WEIGHT [HEIGHT]]]\n");
        return 2;
    }
    const QString family = a.size() > 2 ? a[2] : qEnvironmentVariable("B6_CLOCK_FAMILY", QStringLiteral("sans-serif"));
    const int weight = qBound(100, a.size() > 3 ? a[3].toInt() : qEnvironmentVariableIntValue("B6_CLOCK_WEIGHT") ?
                                                  qEnvironmentVariableIntValue("B6_CLOCK_WEIGHT") : 600, 900);
    const int height = qBound(40, a.size() > 4 ? a[4].toInt() : qEnvironmentVariableIntValue("B6_CLOCK_HEIGHT") ?
                                                 qEnvironmentVariableIntValue("B6_CLOCK_HEIGHT") : 150, 400);
    const QString glyphs = QStringLiteral("0123456789:");
    QFont f(family);
    f.setWeight(QFont::Weight(weight));
    f.setPixelSize(200);
    f.setPixelSize(int(std::lround(200.0 * height / QFontMetricsF(f).tightBoundingRect(QStringLiteral("0")).height())));
    const QFontMetricsF m(f);
    const QRectF all = m.tightBoundingRect(QStringLiteral("0123456789"));
    qreal adv = 0;
    for (int i = 0; i < 10; i++) adv = qMax(adv, m.horizontalAdvance(glyphs[i]));
    const int cw = int(std::ceil(adv)), ch = int(std::ceil(all.height())) + 2, n = int(glyphs.size());
    QImage img(cw * n, ch, QImage::Format_Grayscale8);
    img.fill(Qt::black);
    QPainter p(&img);
    p.setRenderHint(QPainter::TextAntialiasing);
    p.setFont(f);
    p.setPen(Qt::white);
    for (int i = 0; i < n; i++)
        p.drawText(QPointF(i * cw + (cw - m.horizontalAdvance(glyphs[i])) / 2, 1 - all.top()), QString(glyphs[i]));
    p.end();
    QFile out(a[1] + QStringLiteral(".tmp"));
    if (!out.open(QIODevice::WriteOnly)) {
        fprintf(stderr, "b6-clockfont: %s: %s\n", qPrintable(out.fileName()), qPrintable(out.errorString()));
        return 1;
    }
    out.write(QByteArray("P5\n") + QByteArray::number(img.width()) + ' ' + QByteArray::number(ch) + "\n255\n");
    for (int y = 0; y < ch; y++) out.write(reinterpret_cast<const char *>(img.constScanLine(y)), img.width());
    out.close();
    QFile::remove(a[1]);
    if (!QFile::rename(out.fileName(), a[1])) return 1;
    printf("%s: %s weight %d, cell %dx%d\n", qPrintable(a[1]), qPrintable(QFontInfo(f).family()), weight, cw, ch);
    return 0;
}
