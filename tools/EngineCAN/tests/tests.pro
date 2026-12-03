QT += core serialport network
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = enginecan_protocol_smoke
SOURCES += protocol_smoke.cpp \
    ../diagnosticlog.cpp \
    ../obdcatalog.cpp \
    ../usbv2link.cpp \
    ../canlogrecorder.cpp \
    ../canlogreader.cpp \
    ../gvretlink.cpp
HEADERS += ../obdcatalog.h ../usbv2link.h ../canlogrecorder.h ../canlogreader.h ../gvretlink.h ../projectpaths.h ../diagnosticlog.h
