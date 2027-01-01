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

HEADERS += ../src/hidrawenumerator.h ../src/hidrawtransport.h ../src/compositeenumerator.h
SOURCES += ../src/hidrawenumerator.cpp ../src/hidrawtransport.cpp ../src/compositeenumerator.cpp
SOURCES += hidraw_tests.cpp

SOURCES += nollie_tests.cpp
SOURCES += msi_tests.cpp
SOURCES += logitech_tests.cpp
SOURCES += aula_tests.cpp
SOURCES += asus_tests.cpp
SOURCES += logitech_g733_tests.cpp

QT += opengl
HEADERS += ../src/parameters.h ../src/effectrenderer.h ../src/effectfiles.h ../src/layout.h ../src/shape.h ../src/sampler.h
SOURCES += ../src/parameters.cpp ../src/effectrenderer.cpp ../src/effectfiles.cpp ../src/layout.cpp ../src/shape.cpp ../src/sampler.cpp

RESOURCES += ../src/resources.qrc

SOURCES += effect_tests.cpp effect_file_tests.cpp

QT += gui-private
HEADERS += ../src/settings.h ../src/profiles.h
SOURCES += ../src/settings.cpp ../src/profiles.cpp

SOURCES += product_tests.cpp profile_tests.cpp shape_tests.cpp order_tests.cpp hidden_tests.cpp group_tests.cpp arrange_tests.cpp copysize_tests.cpp

HEADERS += ../src/layouteditor.h
SOURCES += ../src/layouteditor.cpp

HEADERS += ../src/smbusbus.h ../src/i2cdevbus.h ../src/smbustransport.h ../src/smbusenumerator.h
SOURCES += ../src/i2cdevbus.cpp ../src/smbustransport.cpp ../src/smbusenumerator.cpp

HEADERS += ../src/hostconfig.h
SOURCES += ../src/hostconfig.cpp

SOURCES += smbus_tests.cpp

HEADERS += ../src/sleepnotifier.h ../src/conflictdetector.h
SOURCES += ../src/sleepnotifier.cpp ../src/conflictdetector.cpp

HEADERS += ../src/doctor.h
SOURCES += ../src/doctor.cpp

SOURCES += installation_tests.cpp

HEADERS += ../src/outputcorrection.h
SOURCES += ../src/outputcorrection.cpp

HEADERS += ../src/displaytext.h
SOURCES += ../src/displaytext.cpp
SOURCES += i18n_tests.cpp

HEADERS += ../src/audioanalyzer.h ../src/audiosource.h
SOURCES += ../src/audioanalyzer.cpp
SOURCES += audio_tests.cpp

HEADERS += ../src/screensource.h ../src/screenview.h
SOURCES += ../src/screenview.cpp screen_tests.cpp

CONFIG += link_pkgconfig
PKGCONFIG += libpipewire-0.3
HEADERS += ../src/portalscreenhelpers.h
SOURCES += ../src/portalscreenhelpers.cpp

HEADERS += ../src/identify.h
SOURCES += ../src/identify.cpp
SOURCES += identify_tests.cpp
