QT += widgets svg serialport network concurrent

CONFIG += c++17
VERSION = 0.3.0
QMAKE_TARGET_PRODUCT = EngineCAN
QMAKE_TARGET_DESCRIPTION = EngineCAN 0.3.0 CTX1 workspace

SOURCES += \
    workbench.cpp \
    main.cpp \
    diagnosticlog.cpp \
    mainwindow.cpp \
    obdcatalog.cpp \
    obdcatalogwidget.cpp \
    usbv2link.cpp \
    canlogrecorder.cpp \
    canlogreader.cpp \
    gvretlink.cpp

HEADERS += \
    workbench.h \
    scanengine.h \
    projectpaths.h \
    diagnosticlog.h \
    mainwindow.h \
    obdcatalog.h \
    obdcatalogwidget.h \
    usbv2link.h \
    canlogrecorder.h \
    canlogreader.h \
    gvretlink.h

FORMS += \
    mainwindow.ui

RESOURCES += \
    assets.qrc

# Каталог установки на Unix и QNX.
qnx: target.path = /tmp/$${TARGET}/bin
else: unix:!android: target.path = /opt/$${TARGET}/bin
!isEmpty(target.path): INSTALLS += target
