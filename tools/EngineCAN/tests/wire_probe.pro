QT += core serialport
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = enginecan_wire_probe
SOURCES += wire_probe.cpp ../usbv2link.cpp ../diagnosticlog.cpp ../obdcatalog.cpp
HEADERS += ../usbv2link.h ../diagnosticlog.h ../projectpaths.h
