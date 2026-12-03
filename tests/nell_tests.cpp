#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QPainter>
#include <QPdfWriter>
#include <QProcess>
#include <QSignalSpy>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>
#include <poppler-qt6.h>
#include <zlib.h>

#include "catalog.h"
#include "dictionary.h"
#include "epub.h"
#include "hyphenator.h"
#include "library.h"
#include "preferences.h"
#include "reader.h"
#include "record.h"
#include "stardict.h"
#include "theme.h"
#include "translator.h"

class NellTests : public QObject {
    Q_OBJECT

private slots:
    void themeFallsBack()
    {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QString("black"));
    }

    void themeReadsColors()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("theme");
        write(dir.path() + "/theme/colors.toml", "accent = \"#112233\"\nbackground = \"#000011\"\nforeground = \"#eeeeee\"\n");
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#112233"));
        QCOMPARE(theme.accentForeground(), QString("white"));
        QCOMPARE(theme.background(), QString("#000011"));
        QCOMPARE(theme.foreground(), QString("#eeeeee"));
    }

    void themeFollowsHyprlandRounding()
    {
        QTemporaryDir dir;
        const QString response = dir.filePath("response.json"), command = dir.filePath("hyprctl");
        write(command, "#!/bin/sh\ncat '" + response.toUtf8() + "'\n");
        QVERIFY(QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        write(response, "{\"int\":0}");
        Theme theme(dir.path(), nullptr, command);
        QCOMPARE(theme.radius(), 0);
        write(response, "{\"int\":6}");
        QTRY_COMPARE(theme.radius(), 6);
    }

    void translatorFallsBackToEnglish()
    {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile()
    {
        QTemporaryDir dir;
        write(dir.path() + "/language", "pt-BR\n");
        write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})");
        write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})");
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorPicksPluralForms()
    {
        QTemporaryDir dir;
        write(dir.path() + "/language", "ru\n");
        write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})");
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
    }

    void shippedCatalogsAreValid()
    {
        // Every catalog parses, keeps its placeholders, and gives each
        // counted string the forms its language needs.
        const QDir catalogs(QFINDTESTDATA("../src/i18n"));
        QVERIFY(catalogs.exists());
        for (const auto &name : catalogs.entryList({"*.json"})) {
            QFile file(catalogs.filePath(name));
            QVERIFY(file.open(QIODevice::ReadOnly));
            QJsonParseError error;
            const auto object = QJsonDocument::fromJson(file.readAll(), &error).object();
            QVERIFY2(error.error == QJsonParseError::NoError, qPrintable(name + ": " + error.errorString()));
            for (auto it = object.begin(); it != object.end(); ++it) {
                if (it.value().isString())
                    for (const char *placeholder : {"%1", "%2", "%n"})
                        QVERIFY2(it.key().contains(placeholder) == it.value().toString().contains(placeholder),
                                 qPrintable(name + ": " + it.key()));
                if (it.value().isObject())
                    QVERIFY2(it.value().toObject().contains("other"), qPrintable(name + ": " + it.key()));
            }
        }
    }

    void epubReadsPackage()
    {
        QTemporaryDir dir;
        const QString book = makeEpub(dir.path());
        Epub epub;
        QString error;
        QVERIFY2(Epub::extract(book, dir.path() + "/unpacked", &error), qPrintable(error));
        QVERIFY2(epub.load(dir.path() + "/unpacked", &error), qPrintable(error));
        QCOMPARE(epub.title, QString("The Test Book"));
        QCOMPARE(epub.author, QString("Ada Writer"));
        QCOMPARE(epub.language, QString("en"));
        QCOMPARE(epub.spine.size(), 2);
        QCOMPARE(epub.toc.size(), 3);
        QCOMPARE(epub.toc[2].title, QString("A Section"));
        QCOMPARE(epub.toc[2].level, 1);
        QVERIFY(epub.toc[2].target.endsWith("two.xhtml#section"));
        QVERIFY(epub.coverPath.endsWith("cover.png"));
    }

    void epubRejectsOtherFiles()
    {
        QTemporaryDir dir;
        write(dir.path() + "/fake.epub", "not a zip");
        QString error;
        QVERIFY(!Epub::extract(dir.path() + "/fake.epub", dir.path() + "/out", &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFileInfo::exists(dir.path() + "/out"));
    }

    void libraryAddsBooksOnce()
    {
        QTemporaryDir dir;
        const QString book = makeEpub(dir.path());
        Library library(dir.path() + "/data", dir.path() + "/cache");
        const QString id = library.add(book);
        QVERIFY2(!id.isEmpty(), qPrintable(library.error()));
        QCOMPARE(library.add(QUrl::fromLocalFile(book).toString()), id);
        QCOMPARE(library.books().size(), 1);
        QCOMPARE(library.book(id)["title"].toString(), QString("The Test Book"));
        QVERIFY(QFileInfo::exists(library.book(id)["cover"].toString()));

        // A moved book is the same book.
        QVERIFY(QFile::rename(book, dir.path() + "/moved.epub"));
        QVERIFY(library.book(id)["missing"].toBool());
        QCOMPARE(library.add(dir.path() + "/moved.epub"), id);
        QCOMPARE(library.books().size(), 1);
        QVERIFY(!library.book(id)["missing"].toBool());

        // It survives a restart.
        Library again(dir.path() + "/data", dir.path() + "/cache");
        QCOMPARE(again.books().size(), 1);
    }

    void libraryReportsWhatItCantRead()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        write(dir.path() + "/notes.txt", "hello");
        QVERIFY(library.add(dir.path() + "/notes.txt").isEmpty());
        QVERIFY(library.error().contains(".txt"));
        QVERIFY(library.add(dir.path() + "/nothing.epub").isEmpty());
        QVERIFY(library.error().contains("doesn't exist"));
        QVERIFY(library.books().isEmpty());
    }

    void librarySortsAndFilters()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        QVERIFY(!library.add(makePdf(dir.path() + "/zebra_notes.pdf", 1)).isEmpty());
        QVERIFY(!library.add(makeEpub(dir.path())).isEmpty());
        const auto byTitle = library.sorted("title", {});
        QCOMPARE(byTitle[0].toMap()["title"].toString(), QString("The Test Book"));
        QCOMPARE(byTitle[1].toMap()["title"].toString(), QString("zebra notes"));
        QCOMPARE(library.sorted("recent", "ada").size(), 1);
    }

    void hyphenatorBreaksWords()
    {
        const Hyphenator *english = Hyphenator::forLanguage("en");
        QVERIFY(english);
        QCOMPARE(Hyphenator::forLanguage("en-US"), english);
        // Exceptions win outright; patterns decide the rest.
        QCOMPARE(english->breaks("table"), (QList<int>{2}));
        QCOMPARE(english->breaks("Associate"), (QList<int>{2, 4}));
        const QList<int> breaks = english->breaks("marmalade");
        QVERIFY(!breaks.isEmpty());
        for (int at : breaks)
            QVERIFY2(at >= 2 && at <= 6, qPrintable(QString::number(at)));
        QVERIFY(english->breaks("the").isEmpty());
        QVERIFY(english->breaks("tables2").isEmpty());
        QVERIFY(Hyphenator::forLanguage("en-GB"));
        QVERIFY(Hyphenator::forLanguage("de-AT"));
        QVERIFY(Hyphenator::forLanguage("fr"));
        QVERIFY(!Hyphenator::forLanguage("xx"));
        QVERIFY(!Hyphenator::forLanguage(""));

        // A libhyphen dictionary reads too, with its hyphenmins.
        Hyphenator dictionary;
        QVERIFY(dictionary.loadDictionary("UTF-8\nLEFTHYPHENMIN 1\nRIGHTHYPHENMIN 1\n% comment\n1ma1\nNEXTLEVEL\nxx1xx\n"));
        QCOMPARE(dictionary.breaks("amam"), (QList<int>{1, 3}));
    }

    void hyphenationNeverMovesAPlace()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        QVERIFY(preferences.hyphenate());
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        reader.setGeometry(400, 500, 1, 0);
        QVERIFY(reader.hyphenationAvailable());
        // The same offsets as without hyphenation, and the words whole.
        reader.select(0, 2, 9);
        QCOMPARE(reader.selectionText(), QString("Chapter One"));
        reader.search("beginning");
        QVERIFY(reader.searchResults().size() >= 2);
        const auto hit = reader.searchResults()[0].toMap();
        QCOMPARE(hit["match"].toString(), QString("beginning"));
        QCOMPARE(hit["end"].toInt() - hit["start"].toInt(), 9);
        reader.select(0, hit["start"].toInt(), hit["end"].toInt() - 1);
        QCOMPARE(reader.selectionText(), QString("beginning"));
        const QString id = reader.highlight("blue");
        QVERIFY(!id.isEmpty());
        const int start = reader.highlights()[0].toMap()["start"].toInt();
        reader.clearSearch();

        // Without hyphenation the highlight is on the same word, at the same offset.
        preferences.setHyphenate(false);
        QCOMPARE(reader.highlights()[0].toMap()["start"].toInt(), start);
        reader.selectHighlight(id);
        QCOMPARE(reader.selectionText(), QString("beginning"));
        reader.search("beginning");
        QCOMPARE(reader.searchResults()[0].toMap()["start"].toInt(), start);
        preferences.setHyphenate(true);
        reader.selectHighlight(id);
        QCOMPARE(reader.selectionText(), QString("beginning"));
        reader.search("beginning");
        QCOMPARE(reader.searchResults()[0].toMap()["start"].toInt(), start);
        QVERIFY(!reader.notesMarkdown().contains(QChar(QChar::SoftHyphen)));
    }

    void publishersPageBreaksLeaveNoBlankPages()
    {
        // Gutenberg wraps a cover in page-break-after and starts its header
        // with page-break-before: neither may cost a page, since a chapter
        // already begins on its own.
        const int plain = pagesOf({}, "<p>Title page</p>", "<p>The end</p>");
        QVERIFY(plain > 2);
        QCOMPARE(pagesOf({}, "<p style=\"page-break-before: always\">Title page</p>",
                         "<p style=\"page-break-after: always\">The end</p>"),
                 plain);

        // A break between chapters in one file still starts a page: the
        // heading is first on its page, the words before it on the one before.
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(
            makeEpub(dir.path(), "The Test Book", "<h2 style=\"page-break-before: always\">Chapter Three</h2>"))));
        reader.setGeometry(400, 500, 1, 0);
        reader.search("Chapter Three");
        QCOMPARE(reader.searchResults().size(), 1);
        const auto hit = reader.searchResults()[0].toMap();
        reader.goTo(hit["chapter"].toInt(), hit["start"].toInt());
        const int heading = reader.page();
        reader.goTo(hit["chapter"].toInt(), hit["start"].toInt() - 1);
        QCOMPARE(heading, reader.page() + 1);
    }

    void aPictureAloneOnItsLineFillsThePage()
    {
        // A cover fills its page and the text starts on the next. Whitespace
        // beside the picture (Gutenberg's cover wrapper has some) changes
        // nothing; it used to make the line taller than the page, which left
        // a blank page after the cover.
        QCOMPARE(pagesOf({}, "<div><img src=\"../cover.png\"/></div>"), pagesOf({}) + 1);
        for (const QByteArray &opening : {QByteArray("<div><img src=\"../cover.png\"/></div>"),
                                          QByteArray("<div>\n  <img src=\"../cover.png\"/>\n</div>\n")}) {
            QTemporaryDir dir;
            Library library(dir.path() + "/data", dir.path() + "/cache");
            Preferences preferences(nullptr, dir.path() + "/nell.conf");
            Reader reader(&library, &preferences);
            QVERIFY(reader.openBook(library.add(makeEpub(dir.path(), "The Test Book", {}, opening))));
            reader.setGeometry(400, 500, 1, 0);
            reader.goTo(1, 0);
            const int cover = reader.page();
            // The cover's page holds one line, most of the page tall.
            QCOMPARE(reader.lines().size(), 1);
            QVERIFY(reader.lines()[0].toMap()["height"].toDouble() > 450);
            // The next page opens with the heading, taller than the body lines under it.
            reader.goToPage(cover + 1);
            const QVariantList lines = reader.lines();
            QVERIFY(lines.size() > 5);
            QVERIFY(lines[0].toMap()["height"].toDouble() > lines[1].toMap()["height"].toDouble());
        }
    }

    void footnotesAreFoundAndRead()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeEpub(dir.path(), "The Test Book",
            "<p>Marked<a epub:type=\"noteref\" href=\"#fn1\">1</a> and plain<a href=\"#fn2\"><sup>2</sup></a> "
            "and a chapter link <a href=\"one.xhtml\">Chapter One</a>.</p>"
            "<aside epub:type=\"footnote\" id=\"fn1\"><p>1. The first note, marked by the book.</p></aside>"
            "<p id=\"fn2\">2.</p><p>The second note sits in the paragraph after its label, which is all there is. "
            "<a href=\"#ref2\">↩</a></p>"));
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(400, 500, 1, 0);
        const QString two = QDir::cleanPath(library.cacheDirectory(id) + "/OEBPS/text/two.xhtml");
        QVERIFY(reader.isNoteRef(two + "#fn1"));
        QVERIFY(reader.isNoteRef(two + "#fn2"));
        QVERIFY(!reader.isNoteRef(QDir::cleanPath(library.cacheDirectory(id) + "/OEBPS/text/one.xhtml")));
        QCOMPARE(reader.footnote(two + "#fn1")["text"].toString(), QString("1. The first note, marked by the book."));
        const QString second = reader.footnote(two + "#fn2")["text"].toString();
        QVERIFY2(second.startsWith("2.\nThe second note") && !second.contains(QChar(0x21A9)), qPrintable(second));
        QVERIFY(reader.footnote(two + "#nowhere").isEmpty());
        QVERIFY(reader.footnote(two).isEmpty());
    }

    void picturesAreFoundUnderThePointer()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeEpub(dir.path(), "The Test Book", "<p><img src=\"../cover.png\"/></p>"));
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(400, 500, 1, 0);
        QCOMPARE(reader.imageAt(0, QPointF(200, 250)), QString());
        reader.goToToc(1);
        QString found;
        for (int i = 0; i < 80 && found.isEmpty() && !reader.atEnd(); ++i) {
            found = reader.imageAt(0, QPointF(200, 250));
            if (found.isEmpty())
                reader.next();
        }
        QVERIFY2(found.endsWith("/OEBPS/cover.png"), qPrintable(found));
        QCOMPARE(reader.imageAt(0, QPointF(2, 2)), QString());
    }

    void aJumpPinsThePlaceItLeft()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        reader.setGeometry(400, 500, 1, 0);
        reader.next();
        reader.next();
        QVERIFY(!reader.pinned());
        QSignalSpy pins(&reader, &Reader::pinChanged);
        reader.goToToc(1);
        QVERIFY(reader.pinned());
        QCOMPARE(reader.pinPage(), 3);
        QCOMPARE(pins.size(), 1);
        // A second jump keeps the first pin; coming back clears it.
        reader.goToToc(2);
        QCOMPARE(reader.pinPage(), 3);
        reader.returnToPin();
        QCOMPARE(reader.page(), 2);
        QVERIFY(!reader.pinned());
        // Turning a page from where a jump landed means reading on from there.
        reader.goToToc(1);
        QVERIFY(reader.pinned());
        reader.next();
        QVERIFY(!reader.pinned());
        // A pin set by hand stays through page turns and jumps.
        reader.pin();
        const int pinned = reader.page();
        reader.next();
        reader.goToPage(0);
        QVERIFY(reader.pinned());
        QCOMPARE(reader.pinPage(), pinned + 1);
        reader.returnToPin();
        QCOMPARE(reader.page(), pinned);
        QVERIFY(!reader.pinned());
        // A jump that goes nowhere pins nothing.
        reader.goToPage(reader.page());
        QVERIFY(!reader.pinned());
    }

    void readingIsCountedDayByDay()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        preferences.setDailyGoal(5);
        // Two days of reading before today, written as Nell writes them.
        QJsonObject days;
        for (int i = 1; i <= 2; ++i)
            days[QDate::currentDate().addDays(-i).toString(Qt::ISODate)] = QJsonObject{{"seconds", 600}, {"characters", 9000}};
        QVERIFY(Library::writeJson(dir.path() + "/data/reading.json", {{"version", 1}, {"days", days}}));

        ReadingRecord record(&library, &preferences, dir.path() + "/data");
        QSignalSpy goal(&record, &ReadingRecord::goalReached);
        QSignalSpy badge(&record, &ReadingRecord::badgeEarned);
        auto stats = record.stats();
        // Yesterday's streak still stands today, until midnight.
        QCOMPARE(stats["streak"].toInt(), 2);
        QCOMPARE(stats["today"].toMap()["minutes"].toInt(), 0);
        QCOMPARE(stats["week"].toList().size(), 7);
        QCOMPARE(stats["week"].toList()[6].toMap()["minutes"].toInt(), 0);
        QCOMPARE(stats["week"].toList()[5].toMap()["minutes"].toInt(), 10);

        record.add("book", 200, 3000);
        record.add("book", 0, 100);      // nothing
        record.add("book", 1200, 100);   // a break, not reading
        record.add("other", 130, 2000);
        stats = record.stats();
        QCOMPARE(stats["today"].toMap()["minutes"].toInt(), 5);
        QVERIFY(stats["today"].toMap()["goalMet"].toBool());
        QCOMPARE(goal.count(), 1);
        QCOMPARE(stats["streak"].toInt(), 3);
        QCOMPARE(stats["longestStreak"].toInt(), 3);
        QCOMPARE(stats["total"].toMap()["days"].toInt(), 3);
        QCOMPARE(record.bookSeconds("book"), 200.0);
        // Three days running earns the three-day badge, and nothing else yet.
        QCOMPARE(badge.count(), 1);
        QStringList earned;
        for (const auto &b : stats["badges"].toList())
            if (b.toMap()["earned"].toBool())
                earned << b.toMap()["id"].toString();
        QCOMPARE(earned, QStringList{"streak-3"});

        // Another Nell's reading today is kept, not written over.
        ReadingRecord other(&library, &preferences, dir.path() + "/data");
        other.add("book", 60, 500);
        record.add("book", 60, 500);
        QCOMPARE(record.stats()["today"].toMap()["minutes"].toInt(), 7);
        QCOMPARE(ReadingRecord(&library, &preferences, dir.path() + "/data").bookSeconds("book"), 320.0);
    }

    void theReaderRecordsItsPages()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        ReadingRecord record(&library, &preferences, dir.path() + "/data");
        Reader reader(&library, &preferences);
        reader.setRecord(&record);
        const QString id = library.add(makeEpub(dir.path()));
        QVERIFY(reader.openBook(id));
        reader.setGeometry(400, 500, 1, 0);
        QTest::qWait(20);
        reader.next();
        reader.next();
        reader.close();
        QVERIFY(record.bookSeconds(id) > 0);
        QVERIFY(QFile::exists(dir.path() + "/data/reading.json"));

        // Finishing a book dates it, once.
        library.touch(id, 1.0);
        const QString finishedOn = library.book(id)["finishedOn"].toString();
        QVERIFY(!finishedOn.isEmpty());
        QTest::qWait(1100);
        library.touch(id, 1.0);
        QCOMPARE(library.book(id)["finishedOn"].toString(), finishedOn);
        QCOMPARE(record.stats()["total"].toMap()["books"].toInt(), 1);
        QCOMPARE(record.stats()["year"].toMap()["books"].toInt(), 1);

        auto run = runNell(dir.path(), {"stats"});
        QVERIFY2(run.code == 0, run.err.constData());
        QVERIFY2(run.out.startsWith("Today"), run.out.constData());
        auto json = runNell(dir.path(), {"stats", "--json"});
        QVERIFY(QJsonDocument::fromJson(json.out).object().contains("badges"));
    }

    void catalogsAreBrowsedAndBooksGot()
    {
        QTemporaryDir dir;
        const QString feeds = dir.path() + "/feeds";
        QDir().mkpath(feeds);
        auto fileUrl = [&](const QString &name) { return QUrl::fromLocalFile(feeds + "/" + name); };
        auto write = [&](const QString &name, const QByteArray &data) {
            QFile file(feeds + "/" + name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(data);
        };
        const QString book = makeEpub(dir.path(), "Found in a Catalog");
        QFile::copy(book, feeds + "/found.epub");
        QFile::copy(book, feeds + "/thumb.jpg");  // Any bytes will do for the cache.
        write("root.xml",
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<feed xmlns=\"http://www.w3.org/2005/Atom\" xmlns:opds=\"http://opds-spec.org/2010/catalog\">\n"
              "  <title>Calibre Library</title>\n"
              "  <link rel=\"search\" type=\"application/opensearchdescription+xml\" href=\"osd.xml\"/>\n"
              "  <entry><title>By Newest</title><content type=\"text\">Books sorted by date</content>\n"
              "    <link rel=\"subsection\" type=\"application/atom+xml;profile=opds-catalog;kind=acquisition\" href=\"books.xml\"/></entry>\n"
              "  <entry><title>Nothing here</title></entry>\n"
              "</feed>");
        write("books.xml",
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<feed xmlns=\"http://www.w3.org/2005/Atom\">\n"
              "  <title>By Newest</title>\n"
              "  <link rel=\"next\" type=\"application/atom+xml\" href=\"books2.xml\"/>\n"
              "  <entry><title>Found in a Catalog</title><author><name>A. Writer</name></author>\n"
              "    <summary type=\"html\">&lt;p&gt;A &lt;b&gt;fine&lt;/b&gt; book.&lt;/p&gt;</summary>\n"
              "    <link rel=\"http://opds-spec.org/image/thumbnail\" type=\"image/jpeg\" href=\"thumb.jpg\"/>\n"
              "    <link rel=\"http://opds-spec.org/acquisition\" type=\"application/pdf\" href=\"found.pdf\"/>\n"
              "    <link rel=\"http://opds-spec.org/acquisition\" type=\"application/epub+zip\" href=\"found.epub\"/></entry>\n"
              "  <entry><title>Paper Only</title><link rel=\"http://opds-spec.org/acquisition\" type=\"application/pdf\" href=\"paper.pdf\"/></entry>\n"
              "</feed>");
        write("books2.xml",
              "<feed xmlns=\"http://www.w3.org/2005/Atom\"><title>By Newest</title>\n"
              "  <entry><title>Third</title><link rel=\"http://opds-spec.org/acquisition\" type=\"application/epub+zip\" href=\"third.epub\"/></entry></feed>");
        write("osd.xml",
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<OpenSearchDescription xmlns=\"http://a9.com/-/spec/opensearch/1.1/\"><ShortName>Calibre</ShortName>\n"
              "  <Url type=\"application/atom+xml\" template=\"search.xml?q={searchTerms}\"/></OpenSearchDescription>");
        write("search.xml",
              "<feed xmlns=\"http://www.w3.org/2005/Atom\"><title>Search results</title></feed>");

        // The parser alone.
        QString title;
        QUrl next, searchUrl;
        QString searchTemplate;
        QFile booksFile(feeds + "/books.xml");
        QVERIFY(booksFile.open(QIODevice::ReadOnly));
        const QVariantList parsed = BookCatalog::parse(booksFile.readAll(), fileUrl("books.xml"), &title, &next, &searchUrl, &searchTemplate);
        QCOMPARE(title, QString("By Newest"));
        QCOMPARE(next, fileUrl("books2.xml"));
        QCOMPARE(parsed.size(), 2);
        const auto first = parsed[0].toMap();
        QCOMPARE(first["kind"].toString(), QString("book"));
        QCOMPARE(first["author"].toString(), QString("A. Writer"));
        QCOMPARE(first["summary"].toString(), QString("A fine book."));
        QCOMPARE(first["epub"].toString(), fileUrl("found.epub").toString());
        QCOMPARE(first["pdf"].toString(), fileUrl("found.pdf").toString());
        QCOMPARE(first["thumbnail"].toString(), fileUrl("thumb.jpg").toString());
        QCOMPARE(parsed[1].toMap()["epub"].toString(), QString());

        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        preferences.setDownloadDirectory(dir.path() + "/downloads");
        BookCatalog catalog(&library, &preferences, dir.path() + "/data", dir.path() + "/cache");
        QSignalSpy feed(&catalog, &BookCatalog::feedChanged);

        // A fresh install starts with the built-in catalogs, each a public
        // https feed; taking them off sticks, and they can be had back.
        const QVariantList shipped = BookCatalog::builtIn();
        QVERIFY(shipped.size() >= 3);
        for (const QVariant &entry : shipped) {
            const QVariantMap catalogEntry = entry.toMap();
            QVERIFY2(!catalogEntry["name"].toString().isEmpty(), "a built-in catalog without a name");
            QCOMPARE(QUrl(catalogEntry["url"].toString()).scheme(), QString("https"));
        }
        QCOMPARE(catalog.catalogs(), shipped);
        QVERIFY(!catalog.builtInMissing());
        QVERIFY(!QFile::exists(dir.path() + "/data/catalogs.json"));
        catalog.remove(0);
        QVERIFY(catalog.builtInMissing());
        QVERIFY(QFile::exists(dir.path() + "/data/catalogs.json"));
        QCOMPARE(BookCatalog(&library, &preferences, dir.path() + "/data", dir.path() + "/cache").catalogs().size(), shipped.size() - 1);
        catalog.addBuiltIn();
        QVERIFY(!catalog.builtInMissing());
        QCOMPARE(catalog.catalogs().size(), shipped.size());
        QCOMPARE(catalog.catalogs().last().toMap()["url"], shipped[0].toMap()["url"]);
        while (!catalog.catalogs().isEmpty())
            catalog.remove(0);
        QCOMPARE(BookCatalog(&library, &preferences, dir.path() + "/data", dir.path() + "/cache").catalogs().size(), 0);

        QVERIFY(!catalog.add("", "not a url", "", ""));
        QVERIFY(catalog.add("Shelf", fileUrl("root.xml").toString(), "me", "secret"));
        QCOMPARE(catalog.catalogs().size(), 1);
        QCOMPARE(QFileInfo(dir.path() + "/data/catalogs.json").permissions() & (QFile::ReadGroup | QFile::ReadOther), QFileDevice::Permissions());
        QTRY_VERIFY(feed.count() >= 1);
        QCOMPARE(catalog.title(), QString("Calibre Library"));
        QCOMPARE(catalog.entries().size(), 1);  // The entry with nothing to offer is left out.
        QCOMPARE(catalog.entries()[0].toMap()["kind"].toString(), QString("nav"));
        QTRY_VERIFY(catalog.searchable());
        QVERIFY(!catalog.canGoBack());

        catalog.browse(QUrl(catalog.entries()[0].toMap()["url"].toString()));
        QTRY_COMPARE(catalog.entries().size(), 2);
        QVERIFY(catalog.hasMore());
        QVERIFY(catalog.canGoBack());
        catalog.more();
        QTRY_COMPARE(catalog.entries().size(), 3);
        QVERIFY(!catalog.hasMore());

        // A thumbnail is fetched once into the cache.
        QSignalSpy covers(&catalog, &BookCatalog::coverReady);
        QCOMPARE(catalog.cover(fileUrl("thumb.jpg").toString()), QString());
        QTRY_COMPARE(covers.count(), 1);
        const QString cached = covers[0][1].toString();
        QVERIFY(QFile::exists(cached));
        QCOMPARE(catalog.cover(fileUrl("thumb.jpg").toString()), cached);

        // Getting a book downloads it and adds it to the library.
        QSignalSpy downloaded(&catalog, &BookCatalog::downloaded);
        catalog.get(0);
        QTRY_COMPARE(downloaded.count(), 1);
        QVERIFY(QFile::exists(dir.path() + "/downloads/Found in a Catalog - A. Writer.epub"));
        QCOMPARE(library.books().size(), 1);
        QCOMPARE(library.book(downloaded[0][0].toString())["title"].toString(), QString("Found in a Catalog"));

        catalog.search("fine");
        QTRY_COMPARE(catalog.title(), QString("Search results"));
        catalog.back();
        QTRY_COMPARE(catalog.title(), QString("By Newest"));
        catalog.back();
        QTRY_COMPARE(catalog.title(), QString("Calibre Library"));

        // A feed that isn't there says so and stays where it was.
        QSignalSpy errors(&catalog, &BookCatalog::errorChanged);
        catalog.browse(fileUrl("missing.xml"));
        QTRY_VERIFY(!catalog.error().isEmpty());
        QCOMPARE(catalog.title(), QString("Calibre Library"));

        catalog.remove(0);
        QCOMPARE(catalog.catalogs().size(), 0);
        QCOMPARE(catalog.entries().size(), 0);
    }

    void linesOfTextAreListedForTheRuler()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        reader.setGeometry(400, 500, 1, 0);
        const QVariantList lines = reader.lines();
        QVERIFY(lines.size() > 10);
        double last = -1;
        for (const auto &value : lines) {
            const auto line = value.toMap();
            QVERIFY(line["y"].toDouble() >= last);
            QVERIFY(line["y"].toDouble() >= 0 && line["y"].toDouble() < 500);
            QVERIFY(line["height"].toDouble() > 10 && line["height"].toDouble() < 80);
            QCOMPARE(line["width"].toDouble(), 400.0);
            last = line["y"].toDouble();
        }
        QVERIFY(reader.openBook(library.add(makePdf(dir.path() + "/paper.pdf", 2))));
        reader.setGeometry(600, 800, 1, 0);
        QCOMPARE(reader.lines().size(), 1);
    }

    void readerPaginatesAndKeepsItsPlace()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeEpub(dir.path()));
        int pages = 0, chapterTwo = 0;
        {
            Reader reader(&library, &preferences);
            QVERIFY2(reader.openBook(id), qPrintable(reader.error()));
            reader.setGeometry(400, 500, 1, 0);
            pages = reader.pageCount();
            QVERIFY(pages > 4);
            QCOMPARE(reader.page(), 0);
            reader.next();
            QCOMPARE(reader.page(), 1);
            reader.previous();
            QCOMPARE(reader.page(), 0);

            reader.goToToc(1);
            chapterTwo = reader.page();
            QVERIFY(chapterTwo > 0);
            QCOMPARE(reader.chapterTitle(), QString("Chapter Two"));
            reader.goToToc(2);
            QVERIFY(reader.page() > chapterTwo);
            QCOMPARE(reader.chapterTitle(), QString("A Section"));
            reader.goToToc(1);
        }
        // Closing saves the place, and opening returns to it.
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(400, 500, 1, 0);
        QCOMPARE(reader.page(), chapterTwo);
        QVERIFY(library.book(id)["progress"].toDouble() > 0);

        // Bigger text means more pages, and the same place in the text.
        preferences.setFontSize(30);
        QVERIFY(reader.pageCount() > pages);
        QCOMPARE(reader.chapterTitle(), QString("Chapter Two"));

        // Two columns show two pages and turn two at a time.
        reader.setGeometry(820, 500, 2, 20);
        // Resizes are paginated once they settle.
        QTRY_COMPARE(reader.page() % 2, 0);
        QCOMPARE(reader.columns(), 2);
        const int before = reader.page();
        reader.next();
        QCOMPARE(reader.page(), before + 2);
    }

    void readerHighlightsNotesAndUndoes()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeEpub(dir.path()));
        {
            Reader reader(&library, &preferences);
            QVERIFY(reader.openBook(id));
            reader.setGeometry(400, 500, 1, 0);
            // Half a word on either end selects whole words.
            reader.select(0, 2, 9);
            QCOMPARE(reader.selectionText(), QString("Chapter One"));
            const QString highlight = reader.highlight("green");
            QVERIFY(!highlight.isEmpty());
            reader.setNote(highlight, "  A note.  ");
            QCOMPARE(reader.highlights().size(), 1);
            QCOMPARE(reader.highlights()[0].toMap()["note"].toString(), QString("A note."));
            QCOMPARE(reader.highlights()[0].toMap()["section"].toString(), QString("Chapter One"));
            reader.undo();
            QCOMPARE(reader.highlights()[0].toMap()["note"].toString(), QString());
            reader.redo();
            reader.toggleBookmark();
            QVERIFY(reader.bookmarked());
            QVERIFY(reader.notesMarkdown().contains("> Chapter One"));
            QVERIFY(reader.notesMarkdown().contains("A note."));

            const QString markdown = dir.path() + "/notes.md";
            QVERIFY(reader.exportNotes(QUrl::fromLocalFile(markdown)));
            QFile file(markdown);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QVERIFY(file.readAll().startsWith("# The Test Book"));
        }
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(400, 500, 1, 0);
        QCOMPARE(reader.highlights().size(), 1);
        QCOMPARE(reader.bookmarks().size(), 1);
        reader.removeHighlight(reader.highlights()[0].toMap()["id"].toString());
        QVERIFY(reader.highlights().isEmpty());
        reader.undo();
        QCOMPARE(reader.highlights().size(), 1);
    }

    void readerSearchesTheBook()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        reader.setGeometry(400, 500, 1, 0);
        reader.search("marmalade");
        QCOMPARE(reader.searchResults().size(), 2);
        const auto first = reader.searchResults()[0].toMap();
        QCOMPARE(first["match"].toString().toLower(), QString("marmalade"));
        reader.goToResult(1);
        QVERIFY(reader.page() > 0);
        reader.search("x");
        QVERIFY(reader.searchResults().isEmpty());
    }

    void readerOpensPdfs()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makePdf(dir.path() + "/paper.pdf", 3));
        QVERIFY2(!id.isEmpty(), qPrintable(library.error()));
        Reader reader(&library, &preferences);
        QVERIFY2(reader.openBook(id), qPrintable(reader.error()));
        reader.setGeometry(600, 800, 1, 0);
        QCOMPARE(reader.pageCount(), 3);
        reader.next();
        QCOMPARE(reader.page(), 1);
        reader.search("page three");
        QCOMPARE(reader.searchResults().size(), 1);
        reader.goToResult(0);
        QCOMPARE(reader.page(), 2);
        reader.select(0, 0, 1);
        QCOMPARE(reader.selectionText(), QString("This is"));
        QVERIFY(!reader.highlight("yellow").isEmpty());
        QCOMPARE(reader.highlights()[0].toMap()["page"].toInt(), 3);

        QImage image(600, 800, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        QPainter painter(&image);
        reader.paint(&painter, image.size());
        painter.end();
        int inked = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                inked += image.pixelColor(x, y) != QColor(Qt::white);
        QVERIFY(inked > 100);
    }

    // On a fractionally scaled screen (gargoyle runs at 1.6) a PDF page must
    // reach the screen as Poppler drew it, pixel for pixel. Drawn off the
    // pixel grid or a pixel off in size, it gets resampled and the letters go
    // soft.
    void pdfPagesRenderedAheadMatchOnesRenderedOnTheTurn_data()
    {
        QTest::addColumn<QString>("theme");
        QTest::newRow("light") << "paper";
        QTest::newRow("dark") << "night";
    }

    // The next spread is rendered in the background while the reader is on
    // this one. It has to be used, and has to be exactly what rendering on
    // the turn would have drawn, at gargoyle's 1.6 scale and in a dark theme.
    void pdfPagesRenderedAheadMatchOnesRenderedOnTheTurn()
    {
        QFETCH(QString, theme);
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        preferences.setReadingTheme(theme);
        QCOMPARE(preferences.darkPage(), theme == "night");
        const QString id = library.add(makeTextPdf(dir.path() + "/large.pdf", 20, 6));
        QVERIFY2(!id.isEmpty(), qPrintable(library.error()));
        const qreal ratio = 1.6;
        auto paintView = [&](Reader &reader) {
            QImage image(QSize(1203, 651) * ratio, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::white);
            QPainter painter(&image);
            painter.scale(ratio, ratio);
            reader.paint(&painter, QSizeF(1203, 651));
            return image;
        };

        Reader ahead(&library, &preferences);
        QVERIFY(ahead.openBook(id));
        ahead.setGeometry(1203, 651, 2, 40);
        QCOMPARE(ahead.columns(), 2);
        paintView(ahead);
        QCoreApplication::processEvents();
        ahead.next();
        QCOMPARE(ahead.page(), 2);
        const QImage turned = paintView(ahead);
        QCOMPARE(ahead.pdfPagesRenderedAhead(), 2);

        Reader direct(&library, &preferences);
        QVERIFY(direct.openBook(id));
        direct.setGeometry(1203, 651, 2, 40);
        direct.goToPage(2);
        QCOMPARE(direct.page(), 2);
        const QImage onTheTurn = paintView(direct);
        QCOMPARE(direct.pdfPagesRenderedAhead(), 0);
        QVERIFY(turned == onTheTurn);
    }

    void pdfPagesAreNotResampledAtFractionalScale_data()
    {
        QTest::addColumn<bool>("quick");
        QTest::newRow("Qt Quick's transform") << true;
        QTest::newRow("the surface's pixel ratio") << false;
    }

    void pdfPagesAreNotResampledAtFractionalScale()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString path = makeTextPdf(dir.path() + "/large.pdf", 20, 1);
        const QString id = library.add(path);
        QVERIFY2(!id.isEmpty(), qPrintable(library.error()));
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(1203, 651, 1, 0);
        QVERIFY(!reader.fitText());

        const qreal ratio = 1.6;
        QFETCH(bool, quick);
        QImage image(QSize(1203, 651) * ratio, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        QPainter painter(&image);
        // Qt Quick paints on a full-size surface and passes the scale as a
        // transform; a QImage or widget carries it as its pixel ratio.
        if (quick)
            painter.scale(ratio, ratio);
        else
            image.setDevicePixelRatio(ratio);
        if (!quick) {
            painter.end();
            painter.begin(&image);
        }
        reader.paint(&painter, QSizeF(1203, 651));
        painter.end();

        // Poppler's own render, at the size the page fills on screen.
        auto document = Poppler::Document::load(path);
        document->setRenderHint(Poppler::Document::Antialiasing);
        document->setRenderHint(Poppler::Document::TextAntialiasing);
        document->setRenderHint(Poppler::Document::TextHinting);
        auto page = document->page(0);
        const QSizeF points = page->pageSizeF();
        const double scale = qMin(1203 / points.width(), 651 / points.height());
        const int width = qRound(points.width() * scale * ratio);
        const double dpi = 72.0 * width / points.width();
        const QImage poppler = page->renderToImage(dpi, dpi).convertToFormat(QImage::Format_ARGB32_Premultiplied);
        const QImage screen = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);

        // Find where the page landed, then compare every pixel.
        const int left = qRound((1203 - points.width() * scale) / 2 * ratio);
        const int top = qRound((651 - points.height() * scale) / 2 * ratio);
        double best = 1e9;
        for (int dy = -2; dy <= 2; ++dy)
            for (int dx = -2; dx <= 2; ++dx) {
                qint64 total = 0, count = 0;
                for (int y = 4; y < poppler.height() - 4; ++y)
                    for (int x = 4; x < poppler.width() - 4; ++x) {
                        const int sx = left + dx + x, sy = top + dy + y;
                        if (sx < 0 || sy < 0 || sx >= screen.width() || sy >= screen.height())
                            continue;
                        total += qAbs(qGray(screen.pixel(sx, sy)) - qGray(poppler.pixel(x, y)));
                        ++count;
                    }
                if (count)
                    best = qMin(best, double(total) / count);
            }
        QVERIFY2(best < 0.05, qPrintable(QString("mean difference %1 grey levels per pixel").arg(best)));
    }

    void smallPrintPdfsFitTextToSize()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString small = library.add(makeTextPdf(dir.path() + "/small.pdf", 7, 2));
        const QString large = library.add(makeTextPdf(dir.path() + "/large.pdf", 20, 2));
        QVERIFY2(!small.isEmpty() && !large.isEmpty(), qPrintable(library.error()));
        Reader reader(&library, &preferences);

        // The same landscape window: one book is small print in it, the other isn't.
        QVERIFY(reader.openBook(large));
        reader.setGeometry(1200, 650, 1, 0);
        // Poppler's word boxes are the font's full height: the size, or a little more.
        QVERIFY2(reader.bodySize() >= 20 && reader.bodySize() <= 25, qPrintable(QString::number(reader.bodySize())));
        QVERIFY(!reader.smallPrint());
        QVERIFY(!reader.fitText());
        QCOMPARE(reader.sliceCount(), 1);

        QVERIFY(reader.openBook(small));
        reader.setGeometry(1200, 650, 1, 0);
        QVERIFY2(reader.bodySize() >= 7 && reader.bodySize() <= 9, qPrintable(QString::number(reader.bodySize())));
        QVERIFY(reader.smallPrint());
        QVERIFY(reader.fitText());
        const int slices = reader.sliceCount();
        QVERIFY2(slices >= 3, qPrintable(QString::number(slices)));

        // Turning moves down the page first, then on to the next page, and
        // back from the top of a page lands at the foot of the one before.
        reader.next();
        QCOMPARE(reader.page(), 0);
        QCOMPARE(reader.slice(), 1);
        for (int i = 1; i < slices; ++i)
            reader.next();
        QCOMPARE(reader.page(), 1);
        QCOMPARE(reader.slice(), 0);
        reader.previous();
        QCOMPARE(reader.page(), 0);
        QCOMPARE(reader.slice(), slices - 1);
        QVERIFY(!reader.atEnd());
        reader.goToEnd();
        QCOMPARE(reader.page(), 1);
        QCOMPARE(reader.slice(), slices - 1);
        QVERIFY(reader.atEnd());

        // Each slice shows text, and the zoom makes it the reader's size:
        // a line of 7 pt text at 20 px is about three times as tall.
        reader.goToPage(0);
        reader.next();
        QImage image(1200, 650, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        QPainter painter(&image);
        reader.paint(&painter, image.size());
        painter.end();
        int inked = 0;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                inked += image.pixelColor(x, y) != QColor(Qt::white);
        QVERIFY(inked > 1000);

        // The place is the slice, kept when the book is opened again.
        reader.next();
        QCOMPARE(reader.slice(), 2);
        reader.close();
        QVERIFY(reader.openBook(small));
        reader.setGeometry(1200, 650, 1, 0);
        QCOMPARE(reader.page(), 0);
        QCOMPARE(reader.slice(), 2);

        // Bigger text means more slices.
        preferences.setFontSize(30);
        QVERIFY(reader.sliceCount() > slices);
        preferences.setFontSize(20);

        // Turning it off is remembered for the book; so is turning it on,
        // even though detection would have, and Auto follows detection again.
        QCOMPARE(reader.fitTextMode(), QString("auto"));
        reader.setFitText(false);
        QVERIFY(!reader.fitText());
        QCOMPARE(reader.fitTextMode(), QString("off"));
        QCOMPARE(reader.sliceCount(), 1);
        reader.close();
        QVERIFY(!library.annotations(small).object["fitText"].toBool(true));
        QVERIFY(reader.openBook(small));
        reader.setGeometry(1200, 650, 1, 0);
        QVERIFY(!reader.fitText());
        reader.setFitText(true);
        QVERIFY(reader.fitText());
        QCOMPARE(reader.fitTextMode(), QString("on"));
        reader.close();
        QVERIFY(library.annotations(small).object["fitText"].toBool(false));
        QVERIFY(reader.openBook(small));
        reader.setGeometry(1200, 650, 1, 0);
        QCOMPARE(reader.fitTextMode(), QString("on"));
        reader.setFitTextMode("auto");
        QVERIFY(reader.fitText());
        reader.close();
        QVERIFY(!library.annotations(small).object.contains("fitText"));
    }

    void smallPrintIsMeasuredAtTheColumnShown()
    {
        // 10 pt text in a tall window: fine on one page, small print when
        // the window shows two pages side by side.
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeTextPdf(dir.path() + "/ten.pdf", 10, 2));
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(1200, 1600, 1, 0);
        QVERIFY(!reader.smallPrint());
        QVERIFY(!reader.fitText());
        reader.setGeometry(1200, 1600, 2, 20);
        QVERIFY(reader.smallPrint());
        // Resizes are paginated once they settle.
        QTRY_VERIFY(reader.fitText());
        QCOMPARE(reader.columns(), 1);
    }

    void fitTextLeavesOutRunningHeadsAndFeet()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeTextPdf(dir.path() + "/guide.pdf", 7, 4, true));
        QVERIFY2(!id.isEmpty(), qPrintable(library.error()));
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(1200, 650, 1, 0);
        QVERIFY(reader.fitText());

        // The word nearest the left of the view's top or bottom edge, where the
        // running head ("Study guide") and foot ("Page 1") start.
        auto wordAt = [&](double y) {
            const int word = reader.positionAt(0, QPointF(0, y));
            reader.select(0, word, word);
            const QString text = reader.selectionText();
            reader.clearSelection();
            return text;
        };
        QCOMPARE(wordAt(0), QString("Line"));
        while (reader.page() == 0 && !reader.atEnd() && reader.slice() + 1 < reader.sliceCount())
            reader.next();
        QCOMPARE(reader.page(), 0);
        QCOMPARE(wordAt(649), QString("Line"));

        // A heading as high as the running head, but only on its own page, stays.
        auto document = Poppler::Document::load(dir.path() + "/guide.pdf");
        double heading = -1;
        for (const auto &box : document->page(2)->textList())
            if (box->text() == QLatin1String("Chapter"))
                heading = box->boundingBox().top();
        QVERIFY(heading > 0);
        reader.goToPage(2);
        QVERIFY2(reader.visibleSpan().first <= heading, qPrintable(QString::number(reader.visibleSpan().first)));
        reader.goToPage(1);
        QVERIFY(reader.visibleSpan().first > heading);

        // Running heads can be shown again without turning fit text off.
        preferences.setHideRunningHeads(false);
        QVERIFY(reader.fitText());
        reader.goToPage(0);
        QCOMPARE(wordAt(0), QString("Study"));
    }

    void fitTextNeverLosesALine()
    {
        // Two columns whose lines are staggered by half a line: no cut across
        // the page misses every line, so slices must overlap instead.
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString path = makeStaggeredPdf(dir.path() + "/columns.pdf");
        const QString id = library.add(path);
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(1200, 650, 1, 0);
        QVERIFY(reader.fitText());
        QList<QPair<double, double>> spans{reader.visibleSpan()};
        while (reader.page() == 0 && reader.slice() + 1 < reader.sliceCount()) {
            reader.next();
            spans << reader.visibleSpan();
        }
        QVERIFY(spans.size() > 2);
        auto document = Poppler::Document::load(path);
        int words = 0;
        for (const auto &box : document->page(0)->textList()) {
            const QRectF rect = box->boundingBox();
            bool whole = false;
            for (const auto &span : spans)
                whole = whole || (rect.top() - rect.height() / 4 >= span.first - 0.01 && rect.bottom() <= span.second + 0.01);
            QVERIFY2(whole, qPrintable(QString("%1 at %2–%3").arg(box->text()).arg(rect.top()).arg(rect.bottom())));
            ++words;
        }
        QVERIFY(words > 100);
        // The place still finds its slice again.
        reader.goToPage(0);
        reader.next();
        reader.next();
        const int slice = reader.slice();
        reader.close();
        QVERIFY(reader.openBook(id));
        reader.setGeometry(1200, 650, 1, 0);
        QCOMPARE(reader.slice(), slice);
    }

    void pdfPlacesAreKeptToTheSlice()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        write(dir.path() + "/nell.conf", "[reading]\nspeed=3\n");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeTextPdf(dir.path() + "/small.pdf", 7, 2));
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(1200, 650, 1, 0);
        QVERIFY(reader.fitText());
        const int slices = reader.sliceCount();
        QVERIFY(slices >= 3);

        // A later match on the same page opens the slice that shows it.
        reader.search("few more");
        int last = -1;
        for (int i = 0; i < reader.searchResults().size(); ++i)
            if (reader.searchResults()[i].toMap()["chapter"].toInt() == 0)
                last = i;
        QVERIFY(last > 10);
        reader.goToResult(0);
        QCOMPARE(reader.slice(), 0);
        reader.goToResult(last);
        QCOMPARE(reader.page(), 0);
        QCOMPARE(reader.slice(), slices - 1);
        reader.clearSearch();

        // A bookmark marks its slice, not the whole page, and returns to it.
        reader.goToPage(0);
        reader.toggleBookmark();
        QVERIFY(reader.bookmarked());
        reader.next();
        QVERIFY(!reader.bookmarked());
        reader.toggleBookmark();
        QCOMPARE(reader.bookmarks().size(), 2);
        reader.goToPage(1);
        reader.goTo(reader.bookmarks()[1].toMap()["chapter"].toInt(), reader.bookmarks()[1].toMap()["offset"].toInt());
        QCOMPARE(reader.page(), 0);
        QCOMPARE(reader.slice(), 1);
        QVERIFY(reader.bookmarked());

        // What's left of the page in view counts towards the time left.
        reader.goToPage(0);
        const int fromTop = reader.minutesLeftInBook();
        const int fromTopOfChapter = reader.minutesLeftInChapter();
        while (reader.slice() + 1 < reader.sliceCount())
            reader.next();
        QVERIFY2(reader.minutesLeftInBook() < fromTop,
                 qPrintable(QString("%1 then %2").arg(fromTop).arg(reader.minutesLeftInBook())));
        QVERIFY(reader.minutesLeftInChapter() < fromTopOfChapter);
    }

    void aDragStopsAtTheChapterEdge()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        // A spread whose left page ends chapter one and whose right page
        // starts chapter two. The left page must run past the point the
        // drag starts from: where chapter one ends on a line or two (which
        // depends on the fonts installed), every point on that page is the
        // chapter's last position and there is nothing to drag across.
        bool found = false;
        for (int height = 400; height <= 900 && !found; height += 7) {
            reader.setGeometry(820, height, 2, 20);
            QTRY_COMPARE(reader.columns(), 2);
            QTest::qWait(60);
            if (reader.toc()[1].toMap()["page"].toInt() % 2 != 0)
                continue;
            reader.goToToc(1);
            for (const auto &line : reader.lines())
                found = found || (line.toMap()["x"].toDouble() < 1 && line.toMap()["y"].toDouble() > 160);
        }
        QVERIFY(found);
        reader.goToToc(1);
        QCOMPARE(reader.page(), reader.toc()[1].toMap()["page"].toInt() - 2);
        const QPointF left(100, 100), right(400 + 100, 60);
        const int anchor = reader.positionAt(0, left);
        QVERIFY(anchor > 0);
        const int position = reader.dragPosition(0, right);
        QVERIFY(position > anchor);
        reader.select(0, anchor, position);
        QVERIFY2(reader.selectionText().endsWith("reading."), qPrintable(reader.selectionText().right(40)));
        // Back from the right page to the left stops at chapter two's start.
        const int start = reader.positionAt(1, right);
        QCOMPARE(reader.dragPosition(1, left), 0);
        QVERIFY(start > 0);
    }

    void aColorKeywordQtCannotReadIsNotBlack()
    {
        // Project Gutenberg's stylesheet, as its books carry it in 2026.
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QCOMPARE(preferences.readingTheme(), QString("original"));
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path(), "The Test Book", {}, {}, {},
                                                     "body {\n    background: initial;\n    color: initial\n    }\n"))));
        reader.setGeometry(420, 640, 1, 20);
        QTRY_VERIFY(reader.pageCount() > 3);
        reader.goToPage(1);
        QImage image(420, 640, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        QPainter painter(&image);
        reader.paint(&painter, image.size());
        painter.end();
        // Text on a white page: most of it is still white.
        int dark = 0;
        for (int y = 0; y < image.height(); y += 4)
            for (int x = 0; x < image.width(); x += 4)
                dark += qGray(image.pixel(x, y)) < 96;
        const int sampled = (image.width() / 4) * (image.height() / 4);
        QVERIFY2(dark < sampled / 3, qPrintable(QString("%1 of %2 samples dark").arg(dark).arg(sampled)));
    }

    void paragraphStyleIndentsOrSpaces()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        reader.setGeometry(420, 640, 1, 20);
        QTRY_VERIFY(reader.pageCount() > 3);
        // The second page is running text: paragraphs of a few lines each.
        reader.goToPage(1);
        // From each line's top to the next, smallest first. A new layout
        // keeps the reader's place, which may then be on another page, so
        // it's the second page that is measured each time.
        const auto gaps = [&] {
            reader.goToPage(1);
            QList<double> found;
            const QVariantList lines = reader.lines();
            for (int i = 1; i < lines.size(); ++i)
                found << lines[i].toMap()["y"].toDouble() - lines[i - 1].toMap()["y"].toDouble();
            std::sort(found.begin(), found.end());
            return found;
        };
        // As the book has it: the fixture's paragraphs keep Qt's own gap.
        QCOMPARE(preferences.paragraphs(), QString("book"));
        const QList<double> book = gaps();
        QVERIFY(book.size() > 8);
        QVERIFY2(book.last() - book.first() > 6, qPrintable(QString("%1 to %2").arg(book.first()).arg(book.last())));
        const int bookPages = reader.pageCount();

        // Indented: every line follows the last at the same distance.
        preferences.setParagraphs("indent");
        const QList<double> indented = gaps();
        QVERIFY2(indented.last() - indented.first() < 1,
                 qPrintable(QString("%1 to %2").arg(indented.first()).arg(indented.last())));
        const int indentedPages = reader.pageCount();
        QVERIFY(indentedPages < bookPages);

        // Spaced: a gap of most of a line between paragraphs.
        preferences.setParagraphs("space");
        const QList<double> spaced = gaps();
        QVERIFY2(spaced.last() - spaced.first() > preferences.fontSize() * 0.5,
                 qPrintable(QString("%1 to %2").arg(spaced.first()).arg(spaced.last())));
        QVERIFY(reader.pageCount() > indentedPages);

        // The choice is kept, and anything else is refused.
        preferences.setParagraphs("sideways");
        QCOMPARE(preferences.paragraphs(), QString("space"));
        QCOMPARE(Preferences(nullptr, dir.path() + "/nell.conf").paragraphs(), QString("space"));

        // Back to the book's own, exactly as it was.
        preferences.setParagraphs("book");
        QCOMPARE(gaps(), book);
        QCOMPARE(reader.pageCount(), bookPages);
    }

    void autoTurnWaitsAsLongAsThePageTakes()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        reader.setGeometry(420, 640, 1, 20);
        QTRY_VERIFY(reader.pageCount() > 3);
        reader.goToPage(1);

        // The time for a page is its characters at the reader's pace, and
        // the lines in view account for those characters.
        int characters = 0;
        for (const auto &line : reader.lines())
            characters += line.toMap()["characters"].toInt();
        QVERIFY(characters > 300);
        const double seconds = reader.viewSeconds();
        QVERIFY2(qAbs(seconds * preferences.readingSpeed() - characters) < characters * 0.1,
                 qPrintable(QString("%1 s for %2 characters").arg(seconds).arg(characters)));
        // A faster reader gets a shorter wait.
        for (int i = 0; i < 20; ++i)
            preferences.learnReadingSpeed(60);
        QVERIFY(reader.viewSeconds() < seconds * 0.6);

        // The pace factor moves in tenths between a half and double.
        QCOMPARE(preferences.autoTurnPace(), 1.0);
        preferences.setAutoTurnPace(1.1);
        preferences.setAutoTurnPace(preferences.autoTurnPace() + 0.1);
        QCOMPARE(preferences.autoTurnPace(), 1.2);
        preferences.setAutoTurnPace(9);
        QCOMPARE(preferences.autoTurnPace(), 2.0);
        preferences.setAutoTurnPace(0);
        QCOMPARE(preferences.autoTurnPace(), 0.5);
        QCOMPARE(Preferences(nullptr, dir.path() + "/nell.conf").autoTurnPace(), 0.5);
    }

    void aPageTheTimerTurnedTeachesNothing()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        reader.setGeometry(420, 640, 1, 20);
        QTRY_VERIFY(reader.pageCount() > 4);
        reader.goToPage(1);
        const double speed = preferences.readingSpeed();
        // Long enough on the page to count as reading it (over four seconds).
        reader.next();
        QTest::qWait(4100);
        reader.next(true);
        QCOMPARE(reader.page(), 3);
        QCOMPARE(preferences.readingSpeed(), speed);
        // The same wait before the reader's own turn does teach.
        QTest::qWait(4100);
        reader.next();
        QVERIFY(preferences.readingSpeed() != speed);
    }

    void notesExportKeepsEverything()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeEpub(dir.path()));
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(400, 500, 1, 0);
        reader.select(0, 2, 9);
        reader.setNote(reader.highlight("green"), "A note.");
        reader.addWord("Chapter", "A main division of a book.");
        reader.next();
        reader.toggleBookmark();
        const QString markdown = reader.notesMarkdown();
        for (const char *expected : {"> Chapter One", "Location 1 · Green", "A note.", "## Bookmarks", "- Location ",
                                     "## Words", "**Chapter**: A main division of a book."})
            QVERIFY2(markdown.contains(QString::fromUtf8(expected)), qPrintable(expected + QString("\n\n") + markdown));
        // Page numbers change with the window, so an EPUB's notes don't use them.
        QVERIFY(!markdown.contains("Page "));

        // JSON is versioned, and reads back into an empty library what was saved.
        const QJsonObject notes = reader.notesJson();
        QCOMPARE(notes["version"].toInt(), 1);
        reader.close();
        const QJsonObject saved = library.annotations(id).object;
        QVERIFY(QFile::remove(dir.path() + "/data/books/" + id + ".json"));
        QCOMPARE(library.importNotes(notes), id);
        const QJsonObject imported = library.annotations(id).object;
        for (const char *key : {"bookmarks", "highlights", "vocabulary", "position"})
            QCOMPARE(imported[key], saved[key]);
        // Importing again changes nothing; a newer export is refused.
        QCOMPARE(library.importNotes(notes), id);
        QCOMPARE(library.annotations(id).object["highlights"].toArray().size(), 1);
        QJsonObject newer = notes;
        newer["version"] = 2;
        QVERIFY(library.importNotes(newer).isEmpty());

        // With the book gone, the notes still export from what's stored.
        QVERIFY(QFile::remove(dir.path() + "/book.epub"));
        const QString exported = dir.path() + "/notes.md";
        QVERIFY(reader.exportNotesFor(id, QUrl::fromLocalFile(exported)));
        QFile file(exported);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray offline = file.readAll();
        QVERIFY(offline.contains("> Chapter One") && offline.contains("A note.") && offline.contains("## Words"));
    }

    void notesCommandsExportAndImport()
    {
        QTemporaryDir dir;
        const QString book = makePdf(dir.path() + "/paper.pdf", 3);
        auto add = runNell(dir.path(), {"add", book});
        QVERIFY2(add.code == 0, add.err.constData());
        const QString id = QString::fromUtf8(add.out).section(' ', 0, 0).trimmed();
        {
            Library library(dir.path() + "/data/nell", dir.path() + "/cache/nell");
            Preferences preferences(nullptr, dir.path() + "/config/nell/nell.conf");
            Reader reader(&library, &preferences);
            QVERIFY(reader.openBook(id));
            reader.setGeometry(600, 800, 1, 0);
            reader.next();
            reader.select(0, 0, 1);
            reader.highlight("pink");
        }
        auto exported = runNell(dir.path(), {"notes", id, "--json"});
        QCOMPARE(exported.code, 0);
        const QJsonObject notes = QJsonDocument::fromJson(exported.out).object();
        QCOMPARE(notes["version"].toInt(), 1);
        QCOMPARE(notes["highlights"].toArray()[0].toObject()["page"].toInt(), 2);
        write(dir.path() + "/notes.json", exported.out);

        // The book file gone: notes still print, from what's stored.
        QVERIFY(QFile::remove(book));
        auto markdown = runNell(dir.path(), {"notes", id, "--markdown"});
        QCOMPARE(markdown.code, 0);
        QVERIFY2(markdown.out.contains("> This is") && markdown.out.contains("Page 2 · Pink"), markdown.out.constData());

        // And they read back after the notes file is lost.
        QVERIFY(QFile::remove(dir.path() + "/data/nell/books/" + id + ".json"));
        auto imported = runNell(dir.path(), {"import", dir.path() + "/notes.json"});
        QVERIFY2(imported.code == 0, imported.err.constData());
        Library library(dir.path() + "/data/nell", dir.path() + "/cache/nell");
        QCOMPARE(library.annotations(id).object["highlights"].toArray()[0].toObject()["color"].toString(), QString("pink"));
    }

    void lookedUpWordsUndo()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        reader.setGeometry(400, 500, 1, 0);
        reader.select(0, 2, 9);
        reader.addWord("Chapter", "A division.");
        QCOMPARE(reader.vocabulary().size(), 1);
        QVERIFY(reader.canUndo());
        reader.undo();
        QVERIFY(reader.vocabulary().isEmpty());
        reader.redo();
        QCOMPARE(reader.vocabulary().size(), 1);
    }

    void originalThemeKeepsThePublishersColors()
    {
        // The test book's stylesheet sets paragraphs in red.
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(library.add(makeEpub(dir.path()))));
        reader.setGeometry(400, 500, 1, 0);
        auto redPixels = [&] {
            QImage image(400, 500, QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor(preferences.pageColor()));
            QPainter painter(&image);
            reader.paint(&painter, image.size());
            painter.end();
            int red = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const QColor color = image.pixelColor(x, y);
                    red += color.red() > 150 && color.green() < 90 && color.blue() < 90;
                }
            return red;
        };
        QCOMPARE(preferences.readingTheme(), QString("original"));
        QVERIFY(redPixels() > 100);
        preferences.setReadingTheme("paper");
        QCOMPARE(redPixels(), 0);
        preferences.setReadingTheme("original");
        QVERIFY(redPixels() > 100);
    }

    void damagedOrNewerNotesAreNeverOverwritten()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeEpub(dir.path()));
        const QString path = dir.path() + "/data/books/" + id + ".json";
        for (const QByteArray &contents : {QByteArray("{\"version\": 1, \"highlights\": [ oops"),
                                           QByteArray("{\"version\": 2, \"position\": {\"chapter\": 1}, \"pins\": []}")}) {
            write(path, contents);
            {
                Reader reader(&library, &preferences);
                QVERIFY(reader.openBook(id));
                reader.setGeometry(400, 500, 1, 0);
                QVERIFY(reader.notesLocked());
                reader.next();
                reader.toggleBookmark();
                reader.close();
            }
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), contents);
        }
        QCOMPARE(library.storageProblems().size(), 2);
    }

    void unknownFieldsSurviveASave()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeEpub(dir.path()));
        QVERIFY(Library::writeJson(dir.path() + "/data/books/" + id + ".json",
                                   QJsonObject{{"version", 1},
                                               {"pins", QJsonArray{1, 2}},
                                               {"highlights", QJsonArray{QJsonObject{{"id", "h1"}, {"chapter", 0}, {"start", 0},
                                                                                     {"end", 7}, {"color", "blue"}, {"stars", 3}}}}}));
        {
            Reader reader(&library, &preferences);
            QVERIFY(reader.openBook(id));
            reader.setGeometry(400, 500, 1, 0);
            QVERIFY(!reader.notesLocked());
            reader.toggleBookmark();
        }
        const QJsonObject saved = library.annotations(id).object;
        QCOMPARE(saved["pins"].toArray(), (QJsonArray{1, 2}));
        QCOMPARE(saved["highlights"].toArray()[0].toObject()["stars"].toInt(), 3);
        QCOMPARE(saved["bookmarks"].toArray().size(), 1);

        // The library keeps fields it doesn't know too.
        QJsonObject object = Library::readStore(dir.path() + "/data/library.json").object;
        object["shelves"] = QJsonArray{"Read later"};
        QVERIFY(Library::writeJson(dir.path() + "/data/library.json", object));
        Library again(dir.path() + "/data", dir.path() + "/cache");
        QVERIFY(!again.add(makePdf(dir.path() + "/paper.pdf", 1)).isEmpty());
        QCOMPARE(Library::readStore(dir.path() + "/data/library.json").object["shelves"].toArray(), (QJsonArray{"Read later"}));
    }

    void damagedOrNewerLibraryIsOnlyRead()
    {
        QTemporaryDir dir;
        const QString path = dir.path() + "/data/library.json";
        const QString pdf = makePdf(dir.path() + "/paper.pdf", 1);
        for (const QByteArray &contents :
             {QByteArray("{\"version\": 1, \"books\": [{\"id\": \"abc\""),
              QByteArray("{\"version\": 2, \"books\": [{\"id\": \"abc\", \"title\": \"Kept\"}]}")}) {
            write(path, contents);
            Library library(dir.path() + "/data", dir.path() + "/cache");
            QCOMPARE(library.storageProblems().size(), 1);
            QVERIFY(library.add(pdf).isEmpty());
            QVERIFY(!library.error().isEmpty());
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), contents);
        }
        // A newer library is still shown.
        Library library(dir.path() + "/data", dir.path() + "/cache");
        QCOMPARE(library.books().value(0).toMap()["title"].toString(), QString("Kept"));
    }

    void damagedOrNewerSettingsAreOnlyRead()
    {
        QTemporaryDir dir;
        const QString path = dir.path() + "/nell.conf";
        for (const QByteArray &contents : {QByteArray("[reading\nfontSize=24\n"),
                                           QByteArray("[General]\nversion=2\n\n[reading]\nfontSize=24\n")}) {
            write(path, contents);
            {
                Preferences preferences(nullptr, path);
                QVERIFY(!preferences.storageProblem().isEmpty());
                preferences.setFontSize(30);
                preferences.learnReadingSpeed(50);
            }
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), contents);
        }
        write(path, "[reading]\nfontSize=24\n");
        Preferences preferences(nullptr, path);
        QVERIFY(preferences.storageProblem().isEmpty());
        QCOMPARE(preferences.fontSize(), 24);
    }

    void notesThatFailToSaveAreKept()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString id = library.add(makeEpub(dir.path()));
        const QString books = dir.path() + "/data/books";
        QVERIFY(QDir().mkpath(books));
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(400, 500, 1, 0);
        QVERIFY(QFile::setPermissions(books, QFile::ReadOwner | QFile::ExeOwner));
        reader.toggleBookmark();
        reader.close();
        QVERIFY(!QFile::exists(books + "/" + id + ".json"));
        QVERIFY(!library.error().isEmpty());

        // Opened again, the bookmark is there, and saved once it can be.
        QVERIFY(QFile::setPermissions(books, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(reader.openBook(id));
        reader.setGeometry(400, 500, 1, 0);
        QCOMPARE(reader.bookmarks().size(), 1);
        reader.close();
        QCOMPARE(library.annotations(id).object["bookmarks"].toArray().size(), 1);
    }

    void twoLibrariesKeepEachOthersBooks()
    {
        // A window and `nell add`, each with the library as it was when it started.
        QTemporaryDir dir;
        Library window(dir.path() + "/data", dir.path() + "/cache");
        Library command(dir.path() + "/data", dir.path() + "/cache");
        const QString epub = window.add(makeEpub(dir.path()));
        const QString pdf = command.add(makePdf(dir.path() + "/paper.pdf", 1));
        QVERIFY(!epub.isEmpty() && !pdf.isEmpty());
        window.touch(epub, 0.5);
        Library after(dir.path() + "/data", dir.path() + "/cache");
        QCOMPARE(after.books().size(), 2);
        QCOMPARE(after.book(epub)["progress"].toDouble(), 0.5);
        QCOMPARE(window.books().size(), 2);
        command.remove(epub);
        QCOMPARE(Library(dir.path() + "/data", dir.path() + "/cache").books().size(), 1);
    }

    void twoReadersMergeTheirNotes()
    {
        QTemporaryDir dir;
        Library one(dir.path() + "/data", dir.path() + "/cache");
        const QString id = one.add(makeEpub(dir.path()));
        Library two(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader first(&one, &preferences), second(&two, &preferences);
        QVERIFY(first.openBook(id) && second.openBook(id));
        first.setGeometry(400, 500, 1, 0);
        second.setGeometry(400, 500, 1, 0);
        first.select(0, 2, 9);
        const QString kept = first.highlight("green");
        second.toggleBookmark();
        first.close();
        second.close();
        QJsonObject saved = one.annotations(id).object;
        QCOMPARE(saved["highlights"].toArray().size(), 1);
        QCOMPARE(saved["bookmarks"].toArray().size(), 1);

        // One removes a highlight while the other adds one: both stand.
        QVERIFY(first.openBook(id) && second.openBook(id));
        first.setGeometry(400, 500, 1, 0);
        second.setGeometry(400, 500, 1, 0);
        first.removeHighlight(kept);
        second.select(0, 20, 30);
        const QString added = second.highlight("blue");
        first.close();
        second.close();
        saved = one.annotations(id).object;
        QCOMPARE(saved["highlights"].toArray().size(), 1);
        QCOMPARE(saved["highlights"].toArray()[0].toObject()["id"].toString(), added);
        QCOMPARE(saved["bookmarks"].toArray().size(), 1);
    }

    void aBookChangedInPlaceKeepsItsOldNotes()
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const QString path = makePdf(dir.path() + "/paper.pdf", 3);
        const QString id = library.add(path);
        QCOMPARE(library.book(id)["sha256"].toString().size(), 64);
        Reader reader(&library, &preferences);
        QVERIFY(reader.openBook(id));
        reader.setGeometry(600, 800, 1, 0);
        reader.select(0, 0, 1);
        QVERIFY(!reader.highlight("yellow").isEmpty());
        reader.close();
        const QByteArray notes = [&] {
            QFile file(dir.path() + "/data/books/" + id + ".json");
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        }();

        // Touched but the same: the same book, and its notes.
        QFile touched(path);
        QVERIFY(touched.open(QIODevice::ReadWrite));
        QVERIFY(touched.setFileTime(QDateTime::currentDateTime().addDays(1), QFileDevice::FileModificationTime));
        touched.close();
        QVERIFY(reader.openBook(id));
        QCOMPARE(reader.bookId(), id);
        QCOMPARE(reader.highlights().size(), 1);
        reader.close();

        // Different contents under the same name: a new revision, with no
        // notes, and the old notes left exactly where they were.
        QVERIFY(QFile::remove(path));
        makePdf(path, 2);
        QSignalSpy changed(&reader, &Reader::fileChanged);
        QVERIFY(reader.openBook(id));
        QVERIFY(reader.bookId() != id);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(reader.previousRevision(), id);
        QVERIFY(reader.highlights().isEmpty());
        QCOMPARE(reader.pageCount(), 2);
        reader.close();
        QFile file(dir.path() + "/data/books/" + id + ".json");
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), notes);
        QCOMPARE(library.books().size(), 2);
        QCOMPARE(library.book(id)["replacedBy"].toString(), changed[0][1].toString());
    }

    void epubCacheIsCheckedAgainstTheFile()
    {
        QTemporaryDir dir;
        const QString first = makeEpub(dir.path() + "/a", "First Title");
        const QString second = makeEpub(dir.path() + "/b", "Second Title");
        QString error;
        Epub epub;
        QVERIFY(Epub::extract(first, dir.path() + "/unpacked", &error, Library::fileDigest(first)));
        QVERIFY(epub.load(dir.path() + "/unpacked", &error));
        QCOMPARE(epub.title, QString("First Title"));
        // An unpacked book from another file isn't reused.
        QVERIFY(Epub::extract(second, dir.path() + "/unpacked", &error, Library::fileDigest(second)));
        Epub again;
        QVERIFY(again.load(dir.path() + "/unpacked", &error));
        QCOMPARE(again.title, QString("Second Title"));
    }

    void quireDataMovesToNell()
    {
        QTemporaryDir dir;
        const QString data = dir.path() + "/data", config = dir.path() + "/config", cache = dir.path() + "/cache";
        const QString cover = makeQuire(dir.path());

        QVERIFY(Library::adoptQuire(data, config, cache).isEmpty());
        QVERIFY(!QDir(data + "/quire").exists() && !QDir(config + "/quire").exists() && !QDir(cache + "/quire").exists());
        QVERIFY(QFile::exists(data + "/nell/books/abc.json"));
        QVERIFY(QFile::exists(config + "/nell/nell.conf"));
        Library library(data + "/nell", cache + "/nell");
        const QString moved = library.books().value(0).toMap()["cover"].toString();
        QCOMPARE(moved, cache + "/nell/covers/abc.jpg");
        QVERIFY(QFile::exists(moved));

        // Once Nell has its own, a leftover Quire directory is left alone.
        QDir().mkpath(data + "/quire");
        QVERIFY(Library::adoptQuire(data, config, cache).isEmpty());
        QVERIFY(QDir(data + "/quire").exists());
        QVERIFY(QFile::exists(data + "/nell/library.json"));
        QVERIFY(!Library::quireWaiting(data));
    }

    void quireAdoptionResumes()
    {
        QTemporaryDir dir;
        const QString data = dir.path() + "/data", config = dir.path() + "/config", cache = dir.path() + "/cache";
        makeQuire(dir.path());
        // An earlier run moved the settings directory but not the file in
        // it, and moved the cache but not the data; an empty nell data
        // directory was left behind.
        QVERIFY(QDir().rename(config + "/quire", config + "/nell"));
        QVERIFY(QDir().rename(cache + "/quire", cache + "/nell"));
        QVERIFY(QDir().mkpath(data + "/nell"));
        QVERIFY(Library::quireWaiting(data));

        QVERIFY(Library::adoptQuire(data, config, cache).isEmpty());
        QVERIFY(!QDir(data + "/quire").exists());
        QVERIFY(QFile::exists(data + "/nell/books/abc.json"));
        QVERIFY(QFile::exists(config + "/nell/nell.conf"));
        QVERIFY(!QFile::exists(config + "/nell/quire.conf"));
        Library library(data + "/nell", cache + "/nell");
        QCOMPARE(library.books().value(0).toMap()["cover"].toString(), cache + "/nell/covers/abc.jpg");

        // A cache Nell already had gains Quire's covers but is otherwise its own.
        QTemporaryDir second;
        const QString data2 = second.path() + "/data", config2 = second.path() + "/config", cache2 = second.path() + "/cache";
        makeQuire(second.path());
        write(cache2 + "/nell/other/thing", "x");
        QVERIFY(Library::adoptQuire(data2, config2, cache2).isEmpty());
        QVERIFY(QFile::exists(cache2 + "/nell/covers/abc.jpg"));
        QVERIFY(QFile::exists(cache2 + "/nell/other/thing"));
        Library library2(data2 + "/nell", cache2 + "/nell");
        QCOMPARE(library2.books().value(0).toMap()["cover"].toString(), cache2 + "/nell/covers/abc.jpg");
    }

    void startupLeavesStorageAloneUntilNeeded()
    {
        QTemporaryDir dir;
        makeQuire(dir.path());
        auto quireThere = [&] {
            return QDir(dir.path() + "/data/quire").exists() && QDir(dir.path() + "/config/quire").exists() &&
                   QDir(dir.path() + "/cache/quire").exists() && !QFileInfo::exists(dir.path() + "/data/nell") &&
                   !QFileInfo::exists(dir.path() + "/config/nell") && !QFileInfo::exists(dir.path() + "/cache/nell");
        };

        auto version = runNell(dir.path(), {"--version"});
        QCOMPARE(version.code, 0);
        QVERIFY2(QRegularExpression(R"(^nell \d+\.\d+\.\d+\n$)").match(QString::fromUtf8(version.out)).hasMatch(),
                 version.out.constData());
        QVERIFY(quireThere());
        QCOMPARE(runNell(dir.path(), {"--help"}).code, 0);
        QVERIFY(runNell(dir.path(), {"--no-such-option"}).code != 0);
        QCOMPARE(runNell(dir.path(), {"open", "--version"}).code, 0);
        QCOMPARE(runNell(dir.path(), {"add", "--help"}).code, 0);
        auto list = runNell(dir.path(), {"list"});
        QCOMPARE(list.code, 0);
        QVERIFY2(list.err.contains("hasn't been moved"), list.err.constData());
        QVERIFY(runNell(dir.path(), {"notes", "abc"}).code != 0);
        QVERIFY(quireThere());

        // Adding a book is a write, so Quire's library comes across first
        // and the new book joins it.
        auto add = runNell(dir.path(), {"add", makePdf(dir.path() + "/paper.pdf", 1)});
        QVERIFY2(add.code == 0, add.err.constData());
        QVERIFY(!QDir(dir.path() + "/data/quire").exists());
        QVERIFY(QFile::exists(dir.path() + "/config/nell/nell.conf"));
        Library library(dir.path() + "/data/nell", dir.path() + "/cache/nell");
        QCOMPARE(library.books().size(), 2);
    }

    void windowStartsAndAdoptsQuire()
    {
        QTemporaryDir dir;
        makeQuire(dir.path());
        QProcess nell;
        nell.setProcessEnvironment(nellEnvironment(dir.path()));
        nell.start(nellBinary(), {});
        QVERIFY2(nell.waitForStarted(), qPrintable(nell.errorString()));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(dir.path() + "/data/nell/library.json"), 15000);
        // The window loads and stays up: QML that fails to load exits at once.
        QTest::qWait(1500);
        QVERIFY2(nell.state() == QProcess::Running, nell.readAllStandardError().constData());
        nell.terminate();
        if (!nell.waitForFinished(5000))
            nell.kill();
        QVERIFY(!QDir(dir.path() + "/data/quire").exists());
        QVERIFY(QFile::exists(dir.path() + "/config/nell/nell.conf"));
    }

    void readingSpeedIsLearnedSlowly()
    {
        QTemporaryDir dir;
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        const double start = preferences.readingSpeed();
        preferences.learnReadingSpeed(start * 10);
        QVERIFY(preferences.readingSpeed() > start);
        QVERIFY(preferences.readingSpeed() < start * 3);
        preferences.learnReadingSpeed(100000);
        QVERIFY(preferences.readingSpeed() <= 200);
        Preferences again(nullptr, dir.path() + "/nell.conf");
        QCOMPARE(again.readingSpeed(), preferences.readingSpeed());
    }

    void readingThemesHaveColors()
    {
        QTemporaryDir dir;
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        QCOMPARE(preferences.pageColor(), QString("#ffffff"));
        QVERIFY(!preferences.darkPage());
        preferences.setReadingTheme("night");
        QVERIFY(preferences.darkPage());
        preferences.setReadingTheme("nonsense");
        QCOMPARE(preferences.readingTheme(), QString("night"));
    }

    void dictionaryParsesWiktionary()
    {
        QCOMPARE(Dictionary::cleanWord("“Alice’s,”"), QString("Alice"));
        QCOMPARE(Dictionary::cleanWord("  hurried. "), QString("hurried"));
        const QByteArray json = R"({"en": [{"partOfSpeech": "Noun", "definitions": [{"definition": "A <b>small</b> fruit."}]}],
                                   "fr": [{"partOfSpeech": "Nom", "definitions": [{"definition": "Un fruit."}]}]})";
        const auto english = Dictionary::parse(json, "en");
        QCOMPARE(english.size(), 1);
        QCOMPARE(english[0].toMap()["definitions"].toStringList()[0], QString("A small fruit."));
        QCOMPARE(Dictionary::parse(json, "fr")[0].toMap()["partOfSpeech"].toString(), QString("Nom"));
        QCOMPARE(Dictionary::parse(json, "de")[0].toMap()["partOfSpeech"].toString(), QString("Noun"));
    }

    void starDictReadsPlainFiles()
    {
        QTemporaryDir dir;
        // Out of order on purpose: an index isn't trusted to be sorted.
        const QString ifo = writeStarDict(dir.path() + "/plain", "Plain & Simple", "m",
                                          {{"zebra", "A striped horse."},
                                           {"Apple", "A fruit."},
                                           {"café", "A coffee house."},
                                           {"hurry", "To go fast.\n\n\n\nOr to make go fast.  "}});
        QString error;
        auto dictionary = StarDict::open(ifo, &error);
        QVERIFY2(dictionary, qPrintable(error));
        QCOMPARE(dictionary->name(), QString("Plain & Simple"));
        QCOMPARE(dictionary->wordCount(), 4);
        QCOMPARE(dictionary->lookup("apple").size(), 1);
        QCOMPARE(dictionary->lookup("apple").value(0).text, QString("A fruit."));
        QCOMPARE(dictionary->lookup("APPLE").value(0).headword, QString("Apple"));
        QCOMPARE(dictionary->lookup("Zebra").value(0).text, QString("A striped horse."));
        // Case beyond ASCII, which the index's own order doesn't fold.
        QCOMPARE(dictionary->lookup("Café").value(0).text, QString("A coffee house."));
        // Tidied: no trailing spaces, no run of blank lines.
        QCOMPARE(dictionary->lookup("hurry").value(0).text, QString("To go fast.\n\nOr to make go fast."));
        QVERIFY(dictionary->lookup("pear").isEmpty());
        QVERIFY(dictionary->lookup("").isEmpty());
        QVERIFY(dictionary->problem().isEmpty());

        write(dir.path() + "/other/note.ifo", "Not a dictionary\n");
        QVERIFY(!StarDict::open(dir.path() + "/other/note.ifo", &error));
        QVERIFY(error.contains("isn't a StarDict dictionary"));
        write(dir.path() + "/half/dict.ifo", "StarDict's dict ifo file\nversion=2.4.2\nbookname=Half\n");
        QVERIFY(!StarDict::open(dir.path() + "/half/dict.ifo", &error));
        QVERIFY(error.contains("missing"));
    }

    void starDictReadsPackedFiles()
    {
        QTemporaryDir dir;
        // Articles longer than a chunk, so each lookup crosses several.
        QList<QPair<QByteArray, QByteArray>> entries;
        for (const char *name : {"alpha", "beta", "gamma", "delta", "epsilon"}) {
            const QByteArray word(name);
            QByteArray article;
            for (int i = 0; i < 30; ++i)
                article += word + " line " + QByteArray::number(i) + "\n";
            entries << qMakePair(word, article.trimmed());
        }
        std::sort(entries.begin(), entries.end());
        const QString ifo = writeStarDict(dir.path() + "/packed", "Packed", "m", entries, true, {{"alphas", "alpha"}}, true);
        QVERIFY(QFileInfo::exists(dir.path() + "/packed/dict.dict.dz"));
        QVERIFY(QFileInfo::exists(dir.path() + "/packed/dict.idx.gz"));
        QString error;
        auto dictionary = StarDict::open(ifo, &error);
        QVERIFY2(dictionary, qPrintable(error));
        for (const auto &entry : entries) {
            const auto found = dictionary->lookup(QString::fromUtf8(entry.first));
            QCOMPARE(found.size(), 1);
            QCOMPARE(found[0].text, QString::fromUtf8(entry.second));
        }
        // Another spelling, from the .syn file, and 64-bit offsets throughout.
        QCOMPARE(dictionary->lookup("Alphas").value(0).headword, QString("alpha"));
        QVERIFY(dictionary->problem().isEmpty());

        // Plain gzip, without dictzip's chunk list, is unpacked whole.
        const QString gamma = dictionary->lookup("gamma").value(0).text;
        QVERIFY(gamma.startsWith("gamma line 0"));
        QFile packed(dir.path() + "/packed/dict.dict.dz");
        QVERIFY(packed.open(QIODevice::ReadOnly));
        const QByteArray whole = StarDict::gunzip(packed.fileName(), 1 << 20);
        QVERIFY(whole.startsWith("alpha line 0"));
        write(dir.path() + "/packed/dict.dict.dz", gzip(whole));
        auto again = StarDict::open(ifo, &error);
        QVERIFY2(again, qPrintable(error));
        QCOMPARE(again->lookup("gamma").value(0).text, gamma);

        // A file cut short gives nothing, and says so, rather than garbage.
        QFile index(dir.path() + "/packed/dict.idx.gz");
        QVERIFY(index.open(QIODevice::ReadOnly));
        const QByteArray cut = index.readAll().chopped(9);
        index.close();
        write(index.fileName(), cut);
        auto damaged = StarDict::open(ifo, &error);
        QVERIFY(damaged);
        QVERIFY(damaged->lookup("alpha").isEmpty());
        QVERIFY(damaged->problem().contains("damaged"));
    }

    void starDictArticlesBecomePlainText()
    {
        // The types named up front: the last field runs to the end.
        QByteArray spoken("ˈæp.əl");
        spoken.append('\0');
        spoken.append("A <b>round</b> fruit.<br>Grows on trees.");
        QCOMPARE(StarDict::plainText(spoken, "th"),
                 QString("/ˈæp.əl/\nA round fruit.\nGrows on trees."));
        // A type letter before each field, and a picture to step over.
        QByteArray mixed("mA fruit.");
        mixed.append('\0');
        mixed.append("P\0\0\0\3png", 8);
        mixed.append("xAn <k>apple</k><abr>n.</abr> pome\nof the tree");
        mixed.append('\0');
        QCOMPARE(StarDict::plainText(mixed, {}), QString("A fruit.\nAn n. pome\nof the tree"));
        // A size that runs past the article is not followed.
        QCOMPARE(StarDict::plainText(QByteArray("W\0\0\xff\xffoops", 9), {}), QString());
        QCOMPARE(StarDict::plainText({}, "m"), QString());
    }

    void dictionariesTryTheWordsBaseForm()
    {
        QCOMPARE(Dictionaries::baseForms("hurried").value(0), QString("hurry"));
        QVERIFY(Dictionaries::baseForms("running").contains("run"));
        QVERIFY(Dictionaries::baseForms("making").contains("make"));
        QVERIFY(Dictionaries::baseForms("Houses").contains("house"));
        QVERIFY(Dictionaries::baseForms("stopped").contains("stop"));
        QVERIFY(Dictionaries::baseForms("happiest").contains("happy"));
        QVERIFY(Dictionaries::baseForms("glass").isEmpty());

        QTemporaryDir dir;
        writeStarDict(dir.path() + "/one", "One", "m", {{"hurry", "To go fast."}, {"pain", "An ache."}});
        writeStarDict(dir.path() + "/sub/two", "Two", "m", {{"pain", "Bread, in French."}});
        Dictionaries dictionaries({dir.path()});
        QCOMPARE(dictionaries.names(), QStringList({"One", "Two"}));
        // Every dictionary that has the word answers.
        const auto pain = dictionaries.lookup("pain", "fr");
        QCOMPARE(pain.size(), 2);
        QCOMPARE(pain.value(1).dictionary, QString("Two"));
        // An English inflection finds its headword; in a French book the
        // same letters are left alone.
        const auto hurried = dictionaries.lookup("Hurried", "en");
        QCOMPARE(hurried.size(), 1);
        QCOMPARE(hurried.value(0).headword, QString("hurry"));
        QVERIFY(dictionaries.lookup("hurried", "fr").isEmpty());
        // A dictionary answers only for books in the language its place
        // names: "Seen" is German for lakes, and no help in an English book.
        writeStarDict(dir.path() + "/deu-eng", "German", "m", {{"Seen", "lakes"}});
        writeStarDict(dir.path() + "/fr/larousse", "Petit", "m", {{"seen", "pas un mot"}});
        QVERIFY(dictionaries.lookup("seen", "en").isEmpty());
        QCOMPARE(dictionaries.lookup("seen", "de-DE").value(0).dictionary, QString("German"));
        QCOMPARE(dictionaries.lookup("seen", "fr").value(0).dictionary, QString("Petit"));
        // Not knowing the book's language, all of them.
        QCOMPARE(dictionaries.lookup("seen").size(), 2);
        QCOMPARE(Dictionaries::languageOf("deu-eng/deu-eng.ifo"), QLocale::German);
        QCOMPARE(Dictionaries::languageOf("en/wordnet/wn.ifo"), QLocale::English);
        QCOMPARE(Dictionaries::languageOf("stardict-eng-fra-2.4.2/eng-fra.ifo"), QLocale::English);
        QCOMPARE(Dictionaries::languageOf("new/websters.ifo"), QLocale::AnyLanguage);
        QCOMPARE(Dictionaries::languageOf("wn.ifo"), QLocale::AnyLanguage);
        // One added while running is found by the next lookup.
        QVERIFY(dictionaries.lookup("zebra").isEmpty());
        writeStarDict(dir.path() + "/three", "Three", "m", {{"zebra", "A striped horse."}});
        QCOMPARE(dictionaries.lookup("zebra").size(), 1);
    }

    void aWordInAnInstalledDictionaryNeedsNoNetwork()
    {
        QTemporaryDir dir;
        writeStarDict(dir.path() + "/one", "Pocket English", "m",
                      {{"hurry", "/ˈhʌri/\n\nTo go fast.\n" + QByteArray(400, 'x')}});
        Dictionary dictionary(nullptr, {dir.path()});
        QSignalSpy changed(&dictionary, &Dictionary::changed);
        dictionary.define("“hurried,”", "en-GB");
        // Answered at once: nothing was asked of Wiktionary.
        QCOMPARE(changed.count(), 1);
        QVERIFY(!dictionary.busy());
        QVERIFY(dictionary.offline());
        QCOMPARE(dictionary.word(), QString("hurried"));
        QCOMPARE(dictionary.source(), QString("Pocket English"));
        QCOMPARE(dictionary.entries().size(), 1);
        QCOMPARE(dictionary.entries()[0].toMap()["partOfSpeech"].toString(), QString("Pocket English · hurry"));
        QVERIFY(dictionary.entries()[0].toMap()["text"].toString().startsWith("/ˈhʌri/\n\nTo go fast."));
        // The Words list keeps the article's opening, on one line.
        QVERIFY(dictionary.summary().startsWith("/ˈhʌri/ To go fast. xxx"));
        QCOMPARE(dictionary.summary().size(), 241);
        QVERIFY(dictionary.summary().endsWith("…"));
        QVERIFY(dictionary.error().isEmpty());
    }

    void defineCommandReadsInstalledDictionaries()
    {
        QTemporaryDir dir;
        auto none = runNell(dir.path(), {"define", "hurry"});
        QCOMPARE(none.code, 1);
        QVERIFY2(none.err.contains("No dictionaries installed"), none.err.constData());
        QVERIFY(none.err.contains((dir.path() + "/data/nell/dictionaries").toUtf8()));

        writeStarDict(dir.path() + "/data/nell/dictionaries/pocket", "Pocket English", "m", {{"hurry", "To go fast."}});
        auto listed = runNell(dir.path(), {"define"});
        QCOMPARE(listed.code, 0);
        QCOMPARE(listed.out.trimmed(), QByteArray("Pocket English"));
        auto found = runNell(dir.path(), {"define", "hurried", "--json"});
        QCOMPARE(found.code, 0);
        const auto entry = QJsonDocument::fromJson(found.out).object()["entries"].toArray()[0].toObject();
        QCOMPARE(entry["dictionary"].toString(), QString("Pocket English"));
        QCOMPARE(entry["headword"].toString(), QString("hurry"));
        QCOMPARE(entry["text"].toString(), QString("To go fast."));
        auto missing = runNell(dir.path(), {"define", "zebra"});
        QCOMPARE(missing.code, 1);
        QVERIFY(missing.err.contains("zebra"));
    }

private:
    struct Run {
        int code = -1;
        QByteArray out, err;
    };

    static QString nellBinary()
    {
        const QString binary = qEnvironmentVariable("NELL_BINARY", QCoreApplication::applicationDirPath() + "/../nell");
        if (!QFileInfo(binary).isExecutable())
            qFatal("No nell binary at %s; run bin/test, which builds it.", qPrintable(binary));
        return binary;
    }

    // Everything the app could touch, inside home: never the real storage.
    static QProcessEnvironment nellEnvironment(const QString &home)
    {
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("HOME", home);
        environment.insert("XDG_DATA_HOME", home + "/data");
        environment.insert("XDG_CONFIG_HOME", home + "/config");
        environment.insert("XDG_CACHE_HOME", home + "/cache");
        environment.insert("XDG_STATE_HOME", home + "/state");
        environment.insert("QT_QPA_PLATFORM", "offscreen");
        return environment;
    }

    static Run runNell(const QString &home, const QStringList &arguments)
    {
        QProcess nell;
        nell.setProcessEnvironment(nellEnvironment(home));
        nell.start(nellBinary(), arguments);
        Run run;
        if (!nell.waitForFinished(30000)) {
            nell.kill();
            nell.waitForFinished();
            return run;
        }
        run.code = nell.exitStatus() == QProcess::NormalExit ? nell.exitCode() : -1;
        run.out = nell.readAllStandardOutput();
        run.err = nell.readAllStandardError();
        return run;
    }

    // Quire's data, settings, and cache under root, as 0.2.0 left them, with
    // one book whose cover is in the cache. Returns the cover's path.
    static QString makeQuire(const QString &root)
    {
        const QString data = root + "/data", config = root + "/config", cache = root + "/cache";
        const QString cover = cache + "/quire/covers/abc.jpg";
        write(cover, "jpeg");
        write(config + "/quire/quire.conf", "[reading]\nfontSize=24\n");
        write(data + "/quire/books/abc.json", "{\"version\": 1}");
        Library::writeJson(data + "/quire/library.json",
                           QJsonObject{{"version", 1}, {"books", QJsonArray{QJsonObject{{"id", "abc"}, {"cover", cover}}}}});
        return cover;
    }

    // A gzip file's bytes.
    static QByteArray gzip(const QByteArray &data)
    {
        z_stream stream;
        memset(&stream, 0, sizeof stream);
        if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
            qFatal("deflateInit2 failed");
        QByteArray out(int(deflateBound(&stream, uLong(data.size()))) + 64, Qt::Uninitialized);
        stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.constData()));
        stream.avail_in = uInt(data.size());
        stream.next_out = reinterpret_cast<Bytef *>(out.data());
        stream.avail_out = uInt(out.size());
        if (deflate(&stream, Z_FINISH) != Z_STREAM_END)
            qFatal("deflate failed");
        out.truncate(int(stream.total_out));
        deflateEnd(&stream);
        return out;
    }

    // A dictzip file's bytes: gzip whose header lists each chunk's packed
    // size, every chunk flushed so it unpacks on its own.
    static QByteArray dictzip(const QByteArray &data, int chunkLength)
    {
        z_stream stream;
        memset(&stream, 0, sizeof stream);
        if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK)
            qFatal("deflateInit2 failed");
        QByteArray body, sizes;
        char buffer[4096];
        int chunks = 0;
        for (int position = 0; position < data.size(); position += chunkLength, ++chunks) {
            const QByteArray part = data.mid(position, chunkLength);
            stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(part.constData()));
            stream.avail_in = uInt(part.size());
            stream.next_out = reinterpret_cast<Bytef *>(buffer);
            stream.avail_out = sizeof buffer;
            deflate(&stream, Z_FULL_FLUSH);
            const int produced = int(sizeof buffer - stream.avail_out);
            body.append(buffer, produced);
            sizes.append(char(produced & 0xff)).append(char(produced >> 8));
        }
        stream.next_out = reinterpret_cast<Bytef *>(buffer);
        stream.avail_out = sizeof buffer;
        deflate(&stream, Z_FINISH);
        body.append(buffer, int(sizeof buffer - stream.avail_out));
        deflateEnd(&stream);

        const auto le16 = [](int value) { return QByteArray().append(char(value & 0xff)).append(char(value >> 8)); };
        const auto le32 = [](quint32 value) {
            return QByteArray().append(char(value & 0xff)).append(char((value >> 8) & 0xff))
                               .append(char((value >> 16) & 0xff)).append(char(value >> 24));
        };
        QByteArray file("\x1f\x8b\x08\x0c\0\0\0\0\0\x03", 10);  // extra field and a file name
        file += le16(4 + 6 + sizes.size()) + "RA" + le16(6 + sizes.size()) + le16(1) + le16(chunkLength) + le16(chunks) + sizes;
        file += QByteArray("dict.dict", 10);
        file += body;
        file += le32(quint32(crc32(crc32(0, nullptr, 0), reinterpret_cast<const Bytef *>(data.constData()), uInt(data.size()))));
        file += le32(quint32(data.size()));
        return file;
    }

    // A StarDict dictionary in a directory, as dict.ifo and its files;
    // returns the .ifo. Entries are written in the order given. Packed, the
    // index is gzip, the articles dictzip in 64-byte chunks, and offsets
    // are 64-bit, to cover every form the format takes.
    static QString writeStarDict(const QString &directory, const QByteArray &name, const QByteArray &types,
                                 const QList<QPair<QByteArray, QByteArray>> &entries, bool packed = false,
                                 const QList<QPair<QByteArray, QByteArray>> &synonyms = {}, bool wide = false)
    {
        const auto be32 = [](quint32 value) {
            return QByteArray().append(char(value >> 24)).append(char((value >> 16) & 0xff))
                               .append(char((value >> 8) & 0xff)).append(char(value & 0xff));
        };
        QByteArray index, articles, synonymIndex;
        for (const auto &entry : entries) {
            index += entry.first;
            index += '\0';
            if (wide)
                index += be32(0);
            index += be32(quint32(articles.size())) + be32(quint32(entry.second.size()));
            articles += entry.second;
        }
        for (const auto &synonym : synonyms) {
            int target = 0;
            while (target < entries.size() && entries[target].first != synonym.second)
                ++target;
            synonymIndex += synonym.first;
            synonymIndex += '\0';
            synonymIndex += be32(quint32(target));
        }
        QByteArray ifo = "StarDict's dict ifo file\nversion=" + QByteArray(wide ? "3.0.0" : "2.4.2") + "\nbookname=" + name +
                         "\nwordcount=" + QByteArray::number(entries.size()) + "\nidxfilesize=" +
                         QByteArray::number(index.size()) + "\nsametypesequence=" + types + "\n";
        if (wide)
            ifo += "idxoffsetbits=64\n";
        if (!synonyms.isEmpty())
            ifo += "synwordcount=" + QByteArray::number(synonyms.size()) + "\n";
        write(directory + "/dict.ifo", ifo);
        write(directory + (packed ? "/dict.idx.gz" : "/dict.idx"), packed ? gzip(index) : index);
        write(directory + (packed ? "/dict.dict.dz" : "/dict.dict"), packed ? dictzip(articles, 64) : articles);
        if (!synonyms.isEmpty())
            write(directory + "/dict.syn", synonymIndex);
        return directory + "/dict.ifo";
    }

    static void write(const QString &path, const QByteArray &contents)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(contents);
    }

    // How many pages the test book runs to at 400 by 500, with extras in the
    // middle of chapter two and opening and closing at its ends.
    static int pagesOf(const QByteArray &extras, const QByteArray &opening = {}, const QByteArray &closing = {})
    {
        QTemporaryDir dir;
        Library library(dir.path() + "/data", dir.path() + "/cache");
        Preferences preferences(nullptr, dir.path() + "/nell.conf");
        Reader reader(&library, &preferences);
        if (!reader.openBook(library.add(makeEpub(dir.path(), "The Test Book", extras, opening, closing))))
            return -1;
        reader.setGeometry(400, 500, 1, 0);
        return reader.pageCount();
    }

    // A small EPUB 3 with a nav document, two chapters, an anchor, and a cover.
    static QString makeEpub(const QString &directory, const QByteArray &title = "The Test Book",
                            const QByteArray &extras = {}, const QByteArray &opening = {},
                            const QByteArray &closing = {}, const QByteArray &css = {})
    {
        const QString root = directory + "/source";
        write(root + "/mimetype", "application/epub+zip");
        write(root + "/META-INF/container.xml", R"(<?xml version="1.0"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>)");
        write(root + "/OEBPS/content.opf", R"(<?xml version="1.0"?>
<package xmlns="http://www.idpf.org/2007/opf" version="3.0">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
    <dc:title>)" + title + R"(</dc:title><dc:creator>Ada Writer</dc:creator><dc:language>en</dc:language>
  </metadata>
  <manifest>
    <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>
    <item id="one" href="text/one.xhtml" media-type="application/xhtml+xml"/>
    <item id="two" href="text/two.xhtml" media-type="application/xhtml+xml"/>
    <item id="cover" href="cover.png" media-type="image/png" properties="cover-image"/>
    <item id="css" href="style.css" media-type="text/css"/>
  </manifest>
  <spine><itemref idref="one"/><itemref idref="two"/></spine>
</package>)");
        write(root + "/OEBPS/nav.xhtml", R"(<?xml version="1.0"?>
<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"><body>
<nav epub:type="toc"><ol>
  <li><a href="text/one.xhtml">Chapter One</a></li>
  <li><a href="text/two.xhtml">Chapter Two</a><ol><li><a href="text/two.xhtml#section">A Section</a></li></ol></li>
</ol></nav>
<nav epub:type="landmarks"><ol><li><a href="text/one.xhtml">Start</a></li></ol></nav>
</body></html>)");
        write(root + "/OEBPS/style.css", "p { color: red; font-family: Comic Sans; line-height: 3; text-indent: 1em }\n" + css);
        QByteArray filler;
        for (int i = 0; i < 40; ++i)
            filler += "<p>Alice was beginning to get very tired of sitting by her sister on the bank, and of having "
                      "nothing to do: once or twice she had peeped into the book her sister was reading.</p>\n";
        auto chapter = [&](const QByteArray &title, const QByteArray &middle, const QByteArray &first = {},
                           const QByteArray &last = {}) {
            return "<?xml version=\"1.0\"?>\n<html xmlns=\"http://www.w3.org/1999/xhtml\"><head>"
                   "<link rel=\"stylesheet\" type=\"text/css\" href=\"../style.css\"/></head><body>" + first + "<h1>" + title +
                   "</h1>" + filler + middle + filler + last + "</body></html>";
        };
        write(root + "/OEBPS/text/one.xhtml", chapter("Chapter One", "<p>A jar of ORANGE MARMALADE.</p>"));
        write(root + "/OEBPS/text/two.xhtml",
              chapter("Chapter Two", "<h2 id=\"section\">A Section</h2><p>More marmalade here.</p>" + extras, opening,
                      closing));
        QImage cover(60, 90, QImage::Format_RGB32);
        cover.fill(Qt::darkBlue);
        cover.save(root + "/OEBPS/cover.png");

        const QString book = directory + "/book.epub";
        QProcess zip;
        zip.setWorkingDirectory(root);
        zip.start("bsdtar", {"--format", "zip", "-cf", book, "mimetype", "META-INF", "OEBPS"});
        if (!zip.waitForFinished() || zip.exitCode() != 0)
            qFatal("bsdtar failed: %s", zip.readAllStandardError().constData());
        return book;
    }

    // A4 pages filled top to bottom with lines of text at one size; with
    // running, the text keeps to the middle under a running head and above
    // a numbered running foot.
    static QString makeTextPdf(const QString &path, int pointSize, int pages, bool running = false)
    {
        QPdfWriter writer(path);
        writer.setTitle(QString());
        writer.setPageSize(QPageSize(QPageSize::A4));
        QPainter painter(&writer);
        painter.setFont(QFont("sans", pointSize));
        const double line = writer.resolution() * pointSize * 1.4 / 72;
        for (int page = 0; page < pages; ++page) {
            if (page > 0)
                writer.newPage();
            const double top = running ? writer.height() * 0.16 : line * 2;
            const double bottom = running ? writer.height() * 0.84 : writer.height() - line;
            for (double y = top; y < bottom; y += line)
                painter.drawText(QPointF(line, y), QString("Line at %1 of page %2 with a few more words").arg(int(y)).arg(page + 1));
            if (running) {
                painter.drawText(QPointF(line, writer.height() * 0.05), "Study guide");
                painter.drawText(QPointF(line, writer.height() * 0.97), QString("Page %1").arg(page + 1));
                if (page == 2)
                    painter.drawText(QPointF(writer.width() / 2, writer.height() * 0.05), "Chapter Three");
            }
        }
        painter.end();
        return path;
    }

    // One A4 page of 7 pt text in two columns, the right one's lines half a
    // line lower than the left's.
    static QString makeStaggeredPdf(const QString &path)
    {
        QPdfWriter writer(path);
        writer.setTitle(QString());
        writer.setPageSize(QPageSize(QPageSize::A4));
        QPainter painter(&writer);
        painter.setFont(QFont("sans", 7));
        const double line = writer.resolution() * 7 * 1.4 / 72;
        for (double y = line * 2; y < writer.height() - line * 2; y += line) {
            painter.drawText(QPointF(line, y), "Left column words here");
            painter.drawText(QPointF(writer.width() / 2, y + line / 2), "Right column words too");
        }
        painter.end();
        return path;
    }

    static QString makePdf(const QString &path, int pages)
    {
        QPdfWriter writer(path);
        writer.setTitle(QString());
        QPainter painter(&writer);
        painter.setFont(QFont("sans", 14));
        const char *names[] = {"one", "two", "three", "four"};
        for (int page = 0; page < pages; ++page) {
            if (page > 0)
                writer.newPage();
            painter.drawText(QPointF(400, 800), QString("This is page %1 of the paper.").arg(names[page % 4]));
        }
        painter.end();
        return path;
    }
};

QTEST_MAIN(NellTests)
#include "nell_tests.moc"
