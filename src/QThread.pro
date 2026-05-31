QT       += core gui
greaterThan(QT_MAJOR_VERSION, 4): QT += widgets

TARGET = QThread
TEMPLATE = app
DESTDIR = $$PWD/../bin

DEFINES += QT_DEPRECATED_WARNINGS

CONFIG += c++11

SOURCES += \
    main.cpp \
    mainwindow.cpp \
    dataworker.cpp

HEADERS += \
    mainwindow.h \
    dataworker.h

FORMS += \
    mainwindow.ui
