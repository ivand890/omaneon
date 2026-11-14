QT += network core gui quick quickcontrols2 testlib dbus
CONFIG += c++17 testcase
TARGET = omaneon_tests
TEMPLATE = app

INCLUDEPATH += ../src

HEADERS += ../src/cli.h ../src/daemon.h ../src/daemonclient.h ../src/theme.h ../src/translator.h
SOURCES += omaneon_tests.cpp ../src/cli.cpp ../src/daemon.cpp ../src/daemonclient.cpp ../src/theme.cpp ../src/translator.cpp

HEADERS += ../src/transport.h ../src/virtualtransport.h ../src/pluginhost.h
SOURCES += ../src/virtualtransport.cpp ../src/pluginhost.cpp
QT += qml
SOURCES += plugin_tests.cpp

HEADERS += ../src/deviceenumerator.h ../src/virtualenumerator.h ../src/devicemanager.h
SOURCES += ../src/deviceenumerator.cpp ../src/virtualenumerator.cpp ../src/devicemanager.cpp

SOURCES += device_tests.cpp
