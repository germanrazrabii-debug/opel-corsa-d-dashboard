QT += core serialport
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = enginecan_diagnostic_regression
SOURCES += diagnostic_regression.cpp ../diagnosticlog.cpp ../canlogrecorder.cpp
HEADERS += ../diagnosticlog.h ../canlogrecorder.h ../projectpaths.h
