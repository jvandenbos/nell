# Architecture

Nell is one C++17 / Qt 6 Quick binary. C++ owns the state (the library, the
open book, preferences); QML draws it. `src/main.cpp` builds one of each object
and hands them to QML as context properties, so there is no model layer between
them.

```
main.cpp ──► Translator   ~/.config/omarchy/language → i18n/<lang>.json
         ├─► Theme        ~/.local/state/omarchy/current → accent, rounding, colors
         ├─► Preferences  ~/.config/nell/nell.conf
         ├─► Library      ~/.local/share/nell/{library.json, books/<id>.json}
         ├─► Reader       the open book: pagination, place, marks
         ├─► Dictionary   Wiktionary look-ups
         ├─► PortalFilePicker   xdg-desktop-portal file chooser over D-Bus
         └─► Main.qml     LibraryView ⇄ ReaderView (PageView paints the pages)
```

If the first argument is a CLI command (`list`, `add`, `info`, `notes`,
`import`, `skill`), `main.cpp` sets `QT_QPA_PLATFORM=offscreen`, never loads QML, and
hands over to `cli.cpp`. That is why the commands work over ssh and from agents.
`--help` and `--version` are handled the same way, before any storage is
touched.

Quire's storage (Nell's name before 0.3.0) is moved across by
`Library::adoptQuire` only when Nell is about to use its storage for real: the
window opening, or `nell add`. Commands that only read leave it alone and say
so on stderr. Each part (data, settings, cache, the cover paths in
`library.json`) is checked and redone on its own, so a run that stopped half
way is finished by the next one; problems go to stderr.

## The pieces

| File | What it does |
| --- | --- |
| `library.{h,cpp}` | The list of books and each book's saved marks. Every write locks the file, rereads it, and merges (see [file-formats.md](file-formats.md)), so two Nells don't lose each other's changes. A book is identified by the first 16 hex digits of the SHA-256 of its file, so a moved or re-added file keeps its notes; the full digest, size, and time are kept too, so a file changed in place is noticed on open and becomes a new entry instead of inheriting notes made on other text. Books are never written to. |
| `epub.{h,cpp}` | Unpacks an EPUB with `bsdtar` into `~/.cache/nell/<id>/` and reads the OPF: metadata, spine (reading order), and the table of contents from `nav.xhtml` or the NCX. |
| `reader.{h,cpp}` | The open book. EPUB chapters load into a `QTextDocument` subclass (`BookDocument`) and are laid out at the window's page size; PDFs are rendered by Poppler. Owns bookmarks, highlights, words, undo/redo, search, and the reading-speed estimate. For a PDF it also keeps two background copies of the document, each used by a one-thread pool, since a Poppler document mustn't be shared between threads: one renders the next spread after each paint, at the exact pixel size the turn will ask for, and one reads every page's text once for search. |
| `pageview.{h,cpp}` | The `QQuickPaintedItem` that paints the current page or spread and turns clicks and drags into page turns, selections, links, and highlight picks. It keeps no state. |
| `preferences.{h,cpp}` | Reading settings and the learned reading speed. A change that moves text (font, size, spacing, margins) emits `layoutChanged` so the Reader paginates again; a color change only repaints. |
| `theme.{h,cpp}` | Watches the Omarchy theme directory and exposes its colors, accent, and window rounding live. |
| `translator.{h,cpp}` | A `QTranslator` that reads `src/i18n/<lang>.json`, keyed by the English source string, with CLDR plural forms. Follows the Omarchy language live. |
| `dictionary.{h,cpp}` | Looks a word up: in the installed dictionaries first, and in Wiktionary when none has it. Then only the selected word goes out, and only on request. |
| `stardict.{h,cpp}` | `StarDict` reads one dictionary in place: the index is loaded on the first lookup and binary-searched (re-sorted first if the file isn't in order), and a dictzip `.dict.dz` is unpacked one chunk at a time with zlib. Every size and offset in the files is bounds-checked, since they're whatever the reader downloaded. `Dictionaries` finds them under the data folder, rescans on each lookup so a new one needs no restart, and scopes each to a language by where it sits. |
| `hyphenator.{h,cpp}`, `hyphen/` | Liang's algorithm over TeX's `hyph-utf8` patterns, bundled for en-US, en-GB, de, fr, es, nl and da (licences in `hyphen/LICENSES.md`). The Reader inserts soft hyphens into each chapter and keeps a map from document positions to the positions without them, so every stored offset, selection and search result is in clean coordinates; a `/usr/share/hyphen/hyph_*.dic` is used for a language that isn't bundled. |
| `record.{h,cpp}` | The reading record, `reading.json`: seconds and characters per day and per book, written read-merge-write under a lock like the library. Derives today against the goal, streaks, the week, the year and the badges; emits `goalReached` and `badgeEarned`. The Reader feeds it from the page timer: a page left in under five seconds was flipped (time counts, characters don't), one held past ten minutes was a break (nothing counts). |
| `catalog.{h,cpp}` | `BookCatalog`: OPDS feeds parsed with `QXmlStreamReader`; navigation, paging, OpenSearch; Basic or Digest login answered from `catalogs.json`; thumbnails cached; downloads saved to the downloads folder and added to the library. **Named `BookCatalog`, not `Catalog`** — Poppler exports a `Catalog` class, and an executable's `Catalog::~Catalog` interposes it, so closing a PDF would jump into ours. |
| `portalfilepicker.{h,cpp}`, `filepicker.h` | The native file chooser through the desktop portal. |
| `cli.{h,cpp}` | The headless commands, each with a `--json` form. |
| `skill.md` | The agent skill `nell skill install` writes out. |
| `*.qml` | The interface: `Main.qml` switches between `LibraryView`, `CatalogView` and `ReaderView`, with `Sidebar` beside the first two in a wide window; the panels (contents, search, appearance, notes, the Reading panel, the footnote card, the lightbox) are separate files. |

## Places in a book

Every position is a `(chapter, offset)` pair. In an EPUB, `chapter` is the index
of a spine document and `offset` is a character position in it. That survives
any change of font or window size, which page numbers don't. In a PDF, `chapter`
is the page and `offset` is a word on it. Page numbers are worked out from
these pairs on every pagination and are never stored.

## Fit text

A PDF counts as small print when its body text, which is the height most of
its characters are set at, would be drawn under `Reader::SmallPrintPixels`
(12.5 px) with the page fitted to one column of the view, as it would be drawn
without fit text (half the width in a two-page spread). That is smaller than the
smallest size an EPUB can be set to. For such a book the Reader:

- zooms each page until the body text is the reader's font size, capped so the
  page's content still fits the window's width, and uses one column;
- crops the page to its content: the ink found by a 24 dpi render plus the word
  boxes, minus running heads and feet (words near the top or bottom edge that
  recur in the same place on most of the first ten pages, ignoring digits).
  Only those recurring words are left out, on any page, so a heading that sits
  as high as the running head on its own page stays. `Preferences::hideRunningHeads`
  (on by default) turns this part off by itself;
- cuts the page into slices one view high, moving each cut up until it crosses
  no word box on the page. If that leaves under three quarters of a view (no
  clean cut, as with staggered columns), the slice is a full view and the next
  one starts at the top of the line cut at its foot, so lines repeat but none
  is skipped. Only a word taller than the view is ever shown in parts.

`m_page` stays the PDF page and `m_slice` picks the slice, so the rest of the
reader still counts pages as it always has. The saved place is the first word
of the slice, which finds the right slice again after the window or text size
changes; a word belongs to the first slice that shows it whole.

`Reader::fitTextMode` is the reader's choice for the book: `"auto"` follows
detection, `"on"` and `"off"` are kept as chosen, even when detection would
pick the same, and are saved with the book as `fitText`.

## Borrowed code

The theme watcher, the translator, and the portal file chooser follow the
versions in Omacut, Monologue, and Hype (the Omarchy apps by David Heinemeier
Hansson), so Nell behaves like its neighbours on the desktop.

## Speed

`bin/bench <book> [width height columns] [query…]` builds
`tests/bench/nell_bench.cpp` from the same sources and times, headless and on a
throwaway library: adding and opening the book, forty page turns forward (each
after a 300 ms pause, as a reader would pause) and back, and each search twice.
It also says how many pages turned to were already rendered ahead. Use it before
and after any change meant to make Nell faster.

## Tests

`tests/nell_tests.cpp` is one Qt Test suite covering the Omarchy theme
and language watchers, the shipped translation catalogs, EPUB parsing, the
library (including damaged and newer files, two writers at once, and files
changed in place), the reader (pagination, marks and undo, search, PDFs and fit
text, exports), the reading-speed estimate, and Wiktionary parsing. It builds
the same sources as the app minus QML and runs offscreen through `bin/test`,
which first runs `bin/check-version` and builds the app: some tests start
`build/nell` itself, with every XDG directory and `HOME` in a temporary
directory, to check `--version`, `--help`, the commands, Quire's migration, and
that the window's QML loads.
