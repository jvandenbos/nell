// Times what a reader waits for: opening a book, turning a page, searching.
// Runs headless on a copy of the library in a temporary directory, so the
// real one is never touched. `bin/bench <book>`; numbers are milliseconds.
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QTemporaryDir>
#include <QThread>
#include <QTextStream>
#include <algorithm>
#include <cstdio>
#include "library.h"
#include "preferences.h"
#include "reader.h"

static QTextStream out(stdout);

static double ms(QElapsedTimer &timer) { return timer.nsecsElapsed() / 1e6; }

static void report(const char *what, QList<double> samples) {
    std::sort(samples.begin(), samples.end());
    const double median = samples[samples.size() / 2];
    const double worst = samples.last();
    out << QString("%1  median %2  worst %3  (n=%4)\n")
               .arg(QString(what).leftJustified(28), 8)
               .arg(median, 8, 'f', 1).arg(worst, 8, 'f', 1).arg(samples.size());
    out.flush();
}

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    const QStringList args = app.arguments();
    if (args.size() < 2) {
        fprintf(stderr, "usage: nell_bench <book.epub|book.pdf> [width height columns] [query...]\n");
        return 2;
    }
    const QString path = args[1];
    const int width = args.size() > 4 ? args[2].toInt() : 1600;
    const int height = args.size() > 4 ? args[3].toInt() : 1000;
    const int columns = args.size() > 4 ? args[4].toInt() : 2;
    QStringList queries = args.mid(args.size() > 4 ? 5 : 2);
    if (queries.isEmpty())
        queries = {"the", "chapter", "zzqx"};

    QTemporaryDir dir;
    Library library(dir.path() + "/data", dir.path() + "/cache");
    Preferences preferences(nullptr, dir.path() + "/nell.conf");
    Reader reader(&library, &preferences);
    QImage canvas(width, height, QImage::Format_ARGB32_Premultiplied);
    auto paint = [&] {
        QPainter painter(&canvas);
        reader.paint(&painter, canvas.size());
    };

    QElapsedTimer timer;
    timer.start();
    const QString id = library.add(path);
    const double added = ms(timer);
    if (id.isEmpty()) {
        fprintf(stderr, "couldn't add %s\n", qPrintable(path));
        return 1;
    }
    timer.restart();
    if (!reader.openBook(id)) {
        fprintf(stderr, "couldn't open: %s\n", qPrintable(reader.error()));
        return 1;
    }
    reader.setGeometry(width, height, columns, columns > 1 ? 48 : 0);
    paint();
    const double opened = ms(timer);
    out << QString("%1  %2 pages at %3x%4, %5 column(s)%6\n")
               .arg(reader.format().toUpper()).arg(reader.pageCount()).arg(width).arg(height)
               .arg(reader.columns()).arg(reader.smallPrint() ? ", fit text" : "");
    out << QString("%1  %2\n").arg(QString("add to library").leftJustified(28)).arg(added, 8, 'f', 1);
    out << QString("%1  %2\n").arg(QString("open + first paint").leftJustified(28)).arg(opened, 8, 'f', 1);

    // A page turn as the reader sees it: move, then paint the new view.
    QList<double> forward, back;
    const int turns = qMin(40, reader.pageCount() / qMax(1, reader.columns()) - 1);
    for (int i = 0; i < turns; ++i) {
        // A reader spends seconds on a page: let the event loop and the
        // background work run for a moment before turning.
        app.processEvents();
        QThread::msleep(300);
        timer.restart();
        reader.next();
        paint();
        forward << ms(timer);
    }
    for (int i = 0; i < turns; ++i) {
        app.processEvents();
        timer.restart();
        reader.previous();
        paint();
        back << ms(timer);
    }
    if (turns > 0) {
        out << QString("%1  %2 of %3 pages\n").arg(QString("rendered ahead").leftJustified(28))
                   .arg(reader.pdfPagesRenderedAhead()).arg(turns * reader.columns());
        report("page turn forward", forward);
        report("page turn back (seen)", back);
    }

    for (const QString &query : queries) {
        for (int round = 1; round <= 2; ++round) {
            timer.restart();
            reader.search(query);
            const double took = ms(timer);
            out << QString("%1  %2  (%3 results)\n")
                       .arg(QString("search \"%1\" #%2").arg(query).arg(round).leftJustified(28))
                       .arg(took, 8, 'f', 1).arg(reader.searchResults().size());
        }
    }
    out.flush();
    reader.close();
    return 0;
}
