QT += core gui quick quickcontrols2 dbus network concurrent
CONFIG += c++17 link_pkgconfig release
PKGCONFIG += poppler-qt6 zlib
TARGET = nell_bench
TEMPLATE = app

INCLUDEPATH += ../../src
DEFINES += NELL_VERSION=\\\"bench\\\"

HEADERS += ../../src/hyphenator.h ../../src/library.h ../../src/preferences.h ../../src/reader.h ../../src/record.h ../../src/epub.h ../../src/theme.h
SOURCES += nell_bench.cpp ../../src/epub.cpp ../../src/hyphenator.cpp ../../src/library.cpp ../../src/preferences.cpp \
    ../../src/reader.cpp ../../src/record.cpp ../../src/theme.cpp
RESOURCES += ../../src/resources.qrc
