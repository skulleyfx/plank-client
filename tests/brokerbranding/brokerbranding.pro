QT += core testlib
CONFIG += console testcase c++17
TEMPLATE = app

SOURCES += \
    test_brokerbranding.cpp \
    ../../app/gui/brokerbranding.cpp \
    ../../app/settings/plankclientpolicy.cpp

HEADERS += \
    ../../app/gui/brokerbranding.h \
    ../../app/settings/plankclientpolicy.h

INCLUDEPATH += ../../app ../../app/gui ../../app/settings
