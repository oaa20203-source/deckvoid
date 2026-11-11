TEMPLATE = app
TARGET = tst_inkhost
QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
INCLUDEPATH += $$PWD/../../app
SOURCES += $$PWD/tst_inkhost.cpp \
    $$PWD/../../app/backend/inkhost/inkcrypto.cpp \
    $$PWD/../../app/backend/inkhost/inkcontrol.cpp \
    $$PWD/../../app/backend/inkhost/inkvideo.cpp
HEADERS += $$PWD/../../app/backend/inkhost/inkwire.h \
    $$PWD/../../app/backend/inkhost/inkcrypto.h \
    $$PWD/../../app/backend/inkhost/inkcontrol.h \
    $$PWD/../../app/backend/inkhost/inkvideo.h
macx {
    exists($$PWD/../../libs/mac/include) {
        INCLUDEPATH += $$PWD/../../libs/mac/include
        LIBS += -L$$PWD/../../libs/mac/lib -lssl.3 -lcrypto.3
        QMAKE_RPATHDIR += $$PWD/../../libs/mac/lib
    } else {
        CONFIG += link_pkgconfig
        PKGCONFIG += openssl
    }
}
unix:!macx {
    CONFIG += link_pkgconfig
    PKGCONFIG += openssl
}
