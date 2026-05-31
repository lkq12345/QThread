QT       += core gui widgets testlib
CONFIG   += c++11 console
TEMPLATE = app
TARGET   = test_worker
DESTDIR  = $$PWD/../bin

SOURCES += \
    test_worker.cpp \
    ../src/dataworker.cpp

HEADERS += \
    ../src/dataworker.h

INCLUDEPATH += ../src
