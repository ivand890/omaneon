QT += network core gui qml quick quickcontrols2 dbus

CONFIG += c++17 release link_pkgconfig
PKGCONFIG += libpipewire-0.3
TARGET = omaneon
TEMPLATE = app

HEADERS += \
    src/cli.h src/daemon.h src/daemonclient.h \
    src/theme.h \
    src/translator.h

SOURCES += \
    src/main.cpp \
    src/cli.cpp src/daemon.cpp src/daemonclient.cpp \
    src/theme.cpp \
    src/translator.cpp

RESOURCES += src/resources.qrc

HEADERS += src/transport.h src/virtualtransport.h src/pluginhost.h
SOURCES += src/virtualtransport.cpp src/pluginhost.cpp

HEADERS += src/deviceenumerator.h src/virtualenumerator.h src/devicemanager.h
SOURCES += src/deviceenumerator.cpp src/virtualenumerator.cpp src/devicemanager.cpp

HEADERS += src/hidrawenumerator.h src/hidrawtransport.h src/compositeenumerator.h
SOURCES += src/hidrawenumerator.cpp src/hidrawtransport.cpp src/compositeenumerator.cpp

QT += opengl
HEADERS += src/parameters.h src/effectrenderer.h src/effectfiles.h src/layout.h src/shape.h src/sampler.h
SOURCES += src/parameters.cpp src/effectrenderer.cpp src/effectfiles.cpp src/layout.cpp src/shape.cpp src/sampler.cpp

QT += gui-private
HEADERS += src/settings.h src/profiles.h
SOURCES += src/settings.cpp src/profiles.cpp

HEADERS += src/layouteditor.h
SOURCES += src/layouteditor.cpp

HEADERS += src/smbusbus.h src/i2cdevbus.h src/smbustransport.h src/smbusenumerator.h
SOURCES += src/i2cdevbus.cpp src/smbustransport.cpp src/smbusenumerator.cpp

HEADERS += src/hostconfig.h
SOURCES += src/hostconfig.cpp

HEADERS += src/sleepnotifier.h src/conflictdetector.h
SOURCES += src/sleepnotifier.cpp src/conflictdetector.cpp

HEADERS += src/doctor.h
SOURCES += src/doctor.cpp

HEADERS += src/outputcorrection.h
SOURCES += src/outputcorrection.cpp

HEADERS += src/displaytext.h
SOURCES += src/displaytext.cpp

HEADERS += src/audioanalyzer.h src/audiosource.h
SOURCES += src/audioanalyzer.cpp

HEADERS += src/pipewireaudiosource.h
SOURCES += src/pipewireaudiosource.cpp

HEADERS += src/screensource.h src/screenview.h
SOURCES += src/screenview.cpp

HEADERS += src/portalscreensource.h src/portalscreenhelpers.h
SOURCES += src/portalscreensource.cpp src/portalscreenhelpers.cpp

HEADERS += src/identify.h
SOURCES += src/identify.cpp
