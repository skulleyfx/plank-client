QT += core gui testlib
CONFIG += console testcase c++17
TEMPLATE = app

SOURCES += test_plankbroker.cpp

HEADERS += ../../app/backend/plankbroker.h \
    ../../app/backend/brokersessionstore.h

INCLUDEPATH += ../../app/backend
