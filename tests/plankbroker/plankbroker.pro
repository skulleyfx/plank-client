QT += core gui testlib
CONFIG += console testcase c++17
TEMPLATE = app

SOURCES += test_plankbroker.cpp \
    ../../app/gui/brokerlayout.cpp

HEADERS += ../../app/backend/plankbroker.h \
    ../../app/backend/plankautopick.h \
    ../../app/backend/brokersessionstore.h \
    ../../app/backend/brokertpmkeyfile.h \
    ../../app/backend/brokermachineid_linux.h \
    ../../app/gui/brokerlayout.h

INCLUDEPATH += ../../app/backend ../../app/gui
