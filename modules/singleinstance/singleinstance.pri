QT           += core gui network widgets
CONFIG       += c++17

unix:!macx {
    CONFIG += link_pkgconfig
    packagesExist(x11) {
        PKGCONFIG += x11
        DEFINES   += DOER_HAS_X11
    }
}

INCLUDEPATH  += $${PWD}/inc

HEADERS      += $${PWD}/inc/singleinstance.hpp

SOURCES      += $${PWD}/src/singleinstance.cpp
