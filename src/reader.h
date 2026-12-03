#pragma once

#include <QCache>
#include <QElapsedTimer>
#include <QFuture>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QRectF>
#include <QSet>
#include <QSizeF>
#include <QThreadPool>
#include <QTimer>
#include <QTransform>
#include <QVariantList>
#include <functional>
#include <memory>
#include <vector>

#include "epub.h"

class BookDocument;
class ImageHandler;
class Library;
class ReadingRecord;
class Preferences;
class QPainter;
namespace Poppler { class Document; }
struct PdfBackground;

// The book that's open: its pages at the current window size and settings,
// where the reader is, and what they've marked.
//
// Every place in a book is a (chapter, offset) pair. In an EPUB the chapter
// is a spine document and the offset a character in it, which survives any
// change of font or window size; in a PDF the chapter is the page and the
// offset a word on it. Pages are counted across the whole book, and the view
// shows `columns` of them side by side, starting at `page`.
//
// A PDF set in small print (most of its words under SmallPrintPixels when the
// page fits the window) is read with fit text instead: the page is zoomed
// until its body text is the reader's font size and shown one screen-high
// slice at a time, so a page turn moves down the page before it moves on.
class Reader : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool open READ isOpen NOTIFY openChanged)
    Q_PROPERTY(QString bookId READ bookId NOTIFY openChanged)
    Q_PROPERTY(QString format READ format NOTIFY openChanged)
    Q_PROPERTY(QString title READ title NOTIFY openChanged)
    Q_PROPERTY(QString author READ author NOTIFY openChanged)
    Q_PROPERTY(QString language READ language NOTIFY openChanged)
    // The library id of an earlier version of this book's file, whose notes
    // stayed with it when the file changed in place; empty if none.
    Q_PROPERTY(QString previousRevision READ previousRevision NOTIFY openChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(int pageCount READ pageCount NOTIFY layoutChanged)
    Q_PROPERTY(int page READ page NOTIFY positionChanged)
    Q_PROPERTY(int columns READ columns NOTIFY layoutChanged)
    Q_PROPERTY(double progress READ progress NOTIFY positionChanged)
    Q_PROPERTY(QString chapterTitle READ chapterTitle NOTIFY positionChanged)
    Q_PROPERTY(int tocIndex READ tocIndex NOTIFY positionChanged)
    Q_PROPERTY(int pagesLeftInChapter READ pagesLeftInChapter NOTIFY positionChanged)
    Q_PROPERTY(int minutesLeftInChapter READ minutesLeftInChapter NOTIFY positionChanged)
    Q_PROPERTY(int minutesLeftInBook READ minutesLeftInBook NOTIFY positionChanged)
    Q_PROPERTY(int location READ location NOTIFY positionChanged)
    Q_PROPERTY(int locationCount READ locationCount NOTIFY layoutChanged)
    Q_PROPERTY(bool atEnd READ atEnd NOTIFY positionChanged)
    Q_PROPERTY(QVariantList toc READ toc NOTIFY layoutChanged)
    Q_PROPERTY(QVariantList bookmarks READ bookmarks NOTIFY annotationsChanged)
    Q_PROPERTY(QVariantList highlights READ highlights NOTIFY annotationsChanged)
    Q_PROPERTY(QVariantList vocabulary READ vocabulary NOTIFY annotationsChanged)
    Q_PROPERTY(bool bookmarked READ bookmarked NOTIFY annotationsChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY annotationsChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY annotationsChanged)
    Q_PROPERTY(bool hasSelection READ hasSelection NOTIFY selectionChanged)
    Q_PROPERTY(QString selectionText READ selectionText NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedHighlight READ selectedHighlight NOTIFY selectionChanged)
    Q_PROPERTY(QVariantList searchResults READ searchResults NOTIFY searchChanged)
    Q_PROPERTY(bool smallPrint READ smallPrint NOTIFY layoutChanged)
    // Whether fit text is on. Setting it is an explicit choice for this book.
    Q_PROPERTY(bool fitText READ fitText WRITE setFitText NOTIFY fitTextChanged)
    // The reader's choice for this book: "auto" follows small-print
    // detection, "on" and "off" are kept as chosen, even when detection would
    // pick the same.
    Q_PROPERTY(QString fitTextMode READ fitTextMode WRITE setFitTextMode NOTIFY fitTextChanged)
    // The book's notes file can't be written safely (damaged, or from a
    // newer Nell): marks shown are as saved, and changes aren't kept.
    Q_PROPERTY(bool notesLocked READ notesLocked NOTIFY openChanged)
    Q_PROPERTY(int slice READ slice NOTIFY positionChanged)
    Q_PROPERTY(int sliceCount READ sliceCount NOTIFY positionChanged)
    // Whether this book's language has hyphenation patterns (bundled, or a
    // libhyphen dictionary installed), so the Hyphenate switch can say when
    // it has nothing to work with.
    Q_PROPERTY(bool hyphenationAvailable READ hyphenationAvailable NOTIFY openChanged)
    // A place kept to come back to: set by hand to peek elsewhere, or by
    // any jump (contents, search, a link, Go To) so there's a way back.
    // A jump's pin goes once a page is turned from where it landed.
    Q_PROPERTY(bool pinned READ pinned NOTIFY pinChanged)
    Q_PROPERTY(int pinPage READ pinPage NOTIFY pinChanged)
    // The lines of text in view, as bands across their column, for the
    // reading ruler: {x, y, width, height} in the view's coordinates, and
    // the characters each holds, which is how long it takes to read.
    Q_PROPERTY(QVariantList lines READ lines NOTIFY positionChanged)
    // How long what's in view takes this reader, at the pace learned from
    // them: what auto page turn waits before it turns.
    Q_PROPERTY(double viewSeconds READ viewSeconds NOTIFY positionChanged)

public:
    static constexpr int CharactersPerLocation = 150;
    // Body text smaller than this on screen is small print: just over 12 px,
    // the smallest size a book's text can be set to.
    static constexpr double SmallPrintPixels = 12.5;

    Reader(Library *library, Preferences *preferences, QObject *parent = nullptr);
    // Where the time spent on pages is counted; none means it isn't.
    void setRecord(ReadingRecord *record) { m_record = record; }
    ~Reader() override;

    Q_INVOKABLE bool openBook(const QString &id);
    // For the command line: read a book's notes without moving its place
    // or its spot in the library.
    void setReadOnly(bool readOnly) { m_readOnly = readOnly; }
    Q_INVOKABLE void close();
    // The page area handed over by the view: the size of all columns
    // together, without margins, and the gap between two columns.
    Q_INVOKABLE void setGeometry(double width, double height, int columns, double gap);

    // automatic: the timer turned the page, not the reader.
    Q_INVOKABLE void next(bool automatic = false);
    Q_INVOKABLE void previous();
    Q_INVOKABLE void goToPage(int page);
    // The last page, and in fit text the foot of it.
    Q_INVOKABLE void goToEnd();
    Q_INVOKABLE void goToFraction(double fraction);
    Q_INVOKABLE void goToToc(int index);
    Q_INVOKABLE void goToChapterStart(int direction);
    Q_INVOKABLE void goTo(int chapter, int offset);
    // Follows an internal link; returns an external URL for QML to open.
    Q_INVOKABLE QString follow(const QString &href);
    // Whether a link (as linkAt gives it) is a footnote reference: marked
    // as one by the book, or a short numbered or starred link to an anchor.
    Q_INVOKABLE bool isNoteRef(const QString &href) const;
    // The note a reference points at: its text, or an empty map.
    Q_INVOKABLE QVariantMap footnote(const QString &href) const;
    // The picture at a point in an EPUB page, as a file in the unpacked book.
    QString imageAt(int column, const QPointF &point) const;

    Q_INVOKABLE void pin();
    Q_INVOKABLE void unpin();
    Q_INVOKABLE void returnToPin();
    bool pinned() const { return m_pinned; }
    int pinPage() const;
    QVariantList lines() const;
    double viewSeconds() const;

    Q_INVOKABLE void toggleBookmark();
    Q_INVOKABLE void removeBookmark(int index);
    Q_INVOKABLE QString highlight(const QString &color);
    Q_INVOKABLE void setHighlightColor(const QString &id, const QString &color);
    Q_INVOKABLE void setNote(const QString &id, const QString &note);
    Q_INVOKABLE void removeHighlight(const QString &id);
    Q_INVOKABLE void goToHighlight(const QString &id);
    Q_INVOKABLE void addWord(const QString &word, const QString &definition);
    Q_INVOKABLE void removeWord(int index);
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    // The open book's notes as Markdown, placed by page (PDF) or location
    // (EPUB), never by layout-dependent page numbers.
    Q_INVOKABLE QString notesMarkdown() const;
    // Writes the open book's notes: JSON (the versioned export, which
    // `nell import` reads back) when the file ends in .json, else Markdown.
    Q_INVOKABLE bool exportNotes(const QUrl &url);
    // The same for any book in the library, open or not, from its stored
    // notes when it isn't: works when the book file itself is gone.
    Q_INVOKABLE bool exportNotesFor(const QString &id, const QUrl &url);

    // The open book's notes for export, with locations and sections.
    QJsonObject notesJson() const;
    // A book's notes for export from the library alone: no locations for an
    // EPUB, since those need the book.
    static QJsonObject notesJson(const QVariantMap &book, const QJsonObject &annotations);
    static QString notesMarkdown(const QJsonObject &notes);

    Q_INVOKABLE void search(const QString &query);
    Q_INVOKABLE void goToResult(int index);
    Q_INVOKABLE void clearSearch();
    Q_INVOKABLE void clearSelection();
    Q_INVOKABLE QString selectionContext() const;
    Q_INVOKABLE void copySelection() const;

    // For the page view, in its own coordinates.
    void paint(QPainter *painter, const QSizeF &size);
    // PDF pages painted from a render done ahead of the turn, since the
    // book opened: for the tests and bin/bench, to see it's being used.
    int pdfPagesRenderedAhead() const { return m_pdfRenderedAhead; }
    int columnAt(const QPointF &point) const;
    int positionAt(int column, const QPointF &point) const;
    // Where a drag that started in anchorColumn has reached, as a position
    // in the anchor's chapter: it stops at the chapter's edge when the
    // other page belongs to the next or previous chapter.
    int dragPosition(int anchorColumn, const QPointF &point) const;
    QString linkAt(int column, const QPointF &point) const;
    QString highlightAt(int column, const QPointF &point) const;
    void select(int column, int anchor, int position);
    void selectWord(int column, const QPointF &point);
    void selectHighlight(const QString &id);
    QRectF selectionBounds() const;

    bool isOpen() const { return !m_id.isEmpty(); }
    QString bookId() const { return m_id; }
    QString format() const { return m_format; }
    QString title() const { return m_title; }
    QString author() const { return m_author; }
    QString language() const { return m_language; }
    QString previousRevision() const { return m_previousRevision; }
    QString error() const { return m_error; }
    int pageCount() const;
    int page() const { return m_page; }
    int columns() const { return m_columns; }
    double progress() const;
    QString chapterTitle() const;
    int tocIndex() const;
    int pagesLeftInChapter() const;
    int minutesLeftInChapter() const;
    int minutesLeftInBook() const;
    int location() const;
    int locationCount() const;
    bool atEnd() const;
    QVariantList toc() const;
    QVariantList bookmarks() const;
    QVariantList highlights() const;
    QVariantList vocabulary() const { return m_vocabulary.toVariantList(); }
    bool bookmarked() const;
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    bool hasSelection() const { return m_selectionStart >= 0 && m_selectionEnd > m_selectionStart; }
    QString selectionText() const;
    QString selectedHighlight() const { return m_selectedHighlight; }
    QVariantList searchResults() const { return m_searchResults; }
    bool smallPrint() const;
    bool notesLocked() const { return m_notesLocked; }
    bool fitText() const { return m_fitText; }
    void setFitText(bool fit);
    QString fitTextMode() const;
    void setFitTextMode(const QString &mode);
    int slice() const { return m_slice; }
    int sliceCount() const;
    bool hyphenationAvailable() const;
    // The part of the current PDF page in view, top and bottom in points:
    // the slice in fit text, else the whole page.
    QPair<double, double> visibleSpan() const;
    // The height most of a PDF's words are set at, in points: the font size,
    // or up to an eighth more for fonts with tall ascenders. 0 for an EPUB or
    // a PDF without text.
    double bodySize() const { return m_pdfBodySize; }

    // A place as one number across the whole book, for progress and time.
    qint64 globalOffset(int chapter, int offset) const;

signals:
    void openChanged();
    void pinChanged();
    // Opening oldId found its file changed, so newId, a new library entry
    // for what's there now, was opened instead. oldId keeps its notes.
    void fileChanged(const QString &oldId, const QString &newId);
    void errorChanged();
    void layoutChanged();
    // Queued: the view's layout depends on it, and it changes while the
    // view is still applying a new size.
    void fitTextChanged();
    void positionChanged();
    void annotationsChanged();
    void selectionChanged();
    void searchChanged();
    void repaint();

private:
    struct Word {
        QRectF box;
        QString text;
        bool space = false;
    };
    struct TocTarget {
        QString title;
        int level = 0;
        int chapter = 0;
        int offset = 0;
    };

    void setError(const QString &message);
    bool loadEpub(const QString &directory, const QString &digest);
    bool loadPdf(const QString &path);
    void loadChapters();
    // Soft hyphens go into a chapter's document where its words may break,
    // and come out of every offset: a stored place never counts them.
    void hyphenate(BookDocument *document, QList<int> *positions) const;
    int docPos(int chapter, int offset) const;
    int cleanPos(int chapter, int position) const;
    int cleanCount(int chapter) const;
    void styleChapters();
    // The Original theme shows an EPUB in its publisher's colors.
    bool keepColors() const;
    void paginate();
    void setPage(int page, bool keepPlace);
    // Around a jump: the place before it is pinned if nothing is, and the
    // page differs afterwards.
    void jump(const std::function<void()> &move);
    void setSlice(int slice);
    void applyColumns();
    void measurePdf();
    double pageFitScale() const;
    double fitScale(int page) const;
    QRectF pdfContent(int page) const;
    const QList<QPair<double, double>> &slices(int page) const;
    QPair<double, double> sliceSpan(int page, int slice) const;
    int sliceOf(int page, int word) const;
    int firstWordInSlice(int page, int slice) const;
    int chapterOfPage(int page) const;
    int pageOf(int chapter, int offset) const;
    int firstPositionOnPage(int page) const;
    int viewEnd() const;
    int tocIndexAt(qint64 offset) const;
    qint64 tocOffset(int index) const;
    QRectF columnRect(int column) const;
    QTransform pdfTransform(int column) const;
    const QList<Word> &pdfWords(int page) const;
    QImage pdfImage(int page, const QSize &size) const;
    // The size a PDF page is drawn at in the view's coordinates, and in
    // screen pixels under the painter's transform.
    QSizeF pdfViewSize(int page, int column) const;
    QSize pdfPixelSize(int page, int column, const QTransform &device) const;
    // Renders the pages the next page turn shows, in the background.
    void prefetchPdf();
    // How many PDF pages were painted from a render done ahead of the turn.
    mutable int m_pdfRenderedAhead = 0;
    void paintEpub(QPainter *painter, int column);
    void paintPdf(QPainter *painter, int column);
    QList<QRectF> pdfRects(int page, int start, int end) const;
    QString textOf(int chapter, int start, int end) const;
    qint64 charactersInView(int fromPage) const;
    void trackReading(int fromPage, bool learn = true);
    // Counts the time on the page being left, when the page isn't being read on from.
    void spendTime();
    double unreadOfPage() const;
    bool bookmarkInView(const QJsonObject &bookmark) const;
    void annotationsEdited();
    void checkpoint();
    void restore(const QJsonObject &snapshot);
    void scheduleSave();
    // False when the notes couldn't be written; they're kept to try again.
    bool save();

    Library *m_library;
    ReadingRecord *m_record = nullptr;
    Preferences *m_preferences;
    QString m_id, m_path, m_format, m_title, m_author, m_language, m_error;
    QString m_previousRevision;

    std::vector<std::unique_ptr<BookDocument>> m_chapters;
    QString m_root;
    QStringList m_chapterPaths;
    QHash<QString, QSize> m_imageSizes;
    QCache<QString, QImage> m_bookImages;
    ImageHandler *m_imageHandler;
    QList<QHash<QString, int>> m_anchors;
    QList<QSet<QString>> m_noteRefs;
    QList<qint64> m_charactersBefore;
    qint64 m_characterCount = 0;
    QList<int> m_pageStart;
    bool m_keepFonts = false;
    bool m_keepColors = false;
    bool m_hyphenating = false;
    // Per chapter, where soft hyphens sit in the document, and the offset
    // in the text without them that each one precedes (position - index).
    QList<QList<int>> m_hyphenDoc, m_hyphenClean;

    std::unique_ptr<Poppler::Document> m_pdf;
    mutable QHash<int, QList<Word>> m_pdfWordCache;
    mutable QCache<QString, QImage> m_pdfImages;
    // Poppler documents mustn't be used from two threads at once, so the
    // background work gets copies of its own: one renders the pages the next
    // turn shows, one reads every page's text once for search. Each pool has
    // one thread, so each copy is only ever used by one thread at a time.
    std::shared_ptr<PdfBackground> m_pdfRender, m_pdfTextSource;
    QThreadPool m_renderPool, m_textPool;
    mutable QHash<QString, QFuture<QImage>> m_pdfPending;
    QFuture<QStringList> m_pdfText;
    // The painter's scale when the view was last painted: Qt Quick hands
    // the screen's scale over as a transform (see paintPdf).
    QTransform m_deviceScale;
    double m_pdfCharactersPerPage = 1800;
    QHash<int, QList<QRectF>> m_pdfSearchHits;
    double m_pdfBodySize = 0;
    // Running heads and feet: the words that recur in the same place on most
    // pages, and how far down (and up from the foot) ink beside them, such as
    // a rule under a heading, goes with them, in points.
    QSet<QString> m_pdfRunning;
    double m_pdfHeadCut = 0;
    double m_pdfFootCut = 1e9;
    mutable QHash<int, QRectF> m_pdfContentCache;
    mutable QHash<int, QList<QPair<double, double>>> m_sliceCache;
    int m_fitTextChoice = -1;  // -1 follows detection, 0 off, 1 on
    bool m_fitText = false;
    int m_slice = 0;

    QList<TocTarget> m_toc;
    QSizeF m_area;
    QSizeF m_pageSize;
    int m_columns = 1;
    int m_requestedColumns = 1;  // what the view asked for; fit text uses one
    double m_gap = 0;

    int m_page = 0;
    int m_chapter = 0;
    int m_offset = 0;
    bool m_pinned = false;
    bool m_pinByHand = false;
    bool m_returning = false;
    int m_pinChapter = 0, m_pinOffset = 0;
    QElapsedTimer m_pageTimer;

    QJsonArray m_bookmarks, m_highlights, m_vocabulary;
    QList<QJsonObject> m_undo, m_redo;
    int m_selectionChapter = -1, m_selectionStart = -1, m_selectionEnd = -1;
    QString m_selectedHighlight;
    QVariantList m_searchResults;
    int m_searchChapter = -1, m_searchStart = -1, m_searchEnd = -1;
    // The notes file as last read or written: fields this version doesn't
    // know are kept from it, and it's the base a save merges against.
    QJsonObject m_savedAnnotations;
    bool m_notesLocked = false;
    // Notes that failed to save, by book, with what was read before them:
    // written on the next save, and used in place of the file if the book
    // is opened again first.
    QHash<QString, QPair<QJsonObject, QJsonObject>> m_unsaved;
    QTimer m_saveTimer;
    QTimer m_layoutTimer;
    bool m_readOnly = false;
};
