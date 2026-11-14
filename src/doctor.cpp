#include "doctor.h"
#include "cli.h"
#include "conflictdetector.h"
#include "daemon.h"
#include "daemonclient.h"
#include "hostconfig.h"
#include "hidrawenumerator.h"
#include "smbusenumerator.h"
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTextStream>
#include <unistd.h>

QJsonArray Doctor::check(const DoctorPaths &paths, const QJsonObject &status)
{
    QJsonArray checks;
    const auto add = [&](const QString &name, const QString &level, const QString &advice) {
        checks.append(QJsonObject{{"name", name}, {"level", level}, {"advice", advice}});
    };
    add(QObject::tr("Daemon"), status.isEmpty() ? "problem" : "ok",
        status.isEmpty() ? QObject::tr("Start with systemctl --user start omaneon.")
                         : QObject::tr("Daemon is running."));
    if (!status.isEmpty()) {
        add(QObject::tr("Version"), status.value("version") == Cli::Version ? "ok" : "warning",
            QObject::tr("Client %1; daemon %2. Restart after upgrading.")
                .arg(Cli::Version, status.value("version").toString()));
    }
    const auto backend = status.value("renderBackend").toString();
    add(QObject::tr("Render backend"), backend == "opengl" ? "ok" : "warning",
        backend.isEmpty() ? QObject::tr("Start the daemon inside a graphical session to check rendering.")
                          : QObject::tr("Backend: %1. Use a graphical session for GPU rendering.")
                                .arg(backend));
    EffectRenderer renderer;
    const auto effects = renderer.discover(paths.effects);
    int found = 0;
    for (const auto &value : effects) {
        const auto effect = value.toObject();
        const auto error = effect.value("error").toString();
        if (error.isEmpty()) {
            ++found;
        } else {
            add(effect.value("id").toString(), "problem", error);
        }
    }
    add(QObject::tr("Effects"), found ? "ok" : "problem", QObject::tr("%1 effects found.").arg(found));
    HidrawEnumerator hid(paths.sys, paths.dev);
    SmbusEnumerator smbus(paths.sys, paths.dev);
    const auto accessible = [](const QString &path) {
        return ::access(QFile::encodeName(path).constData(), R_OK | W_OK) == 0;
    };
    int plugins = 0;
    QSet<QString> claims;
    for (const auto &directory : paths.plugins) {
        for (const auto &file : QDir(directory).entryList({"*.js"}, QDir::Files, QDir::Name)) {
            PluginMetadata metadata;
            QString error;
            if (!PluginHost::probe(QDir(directory).filePath(file), &metadata, &error)) {
                add(file, "problem", error);
                continue;
            }
            const QString claim = QString("%1:%2:%3").arg(metadata.type)
                .arg(metadata.vendorId).arg(metadata.productId);
            if (metadata.type != "smbus" && claims.contains(claim)) {
                add(file, "problem", QObject::tr("An earlier plugin already claims this bus and VID/PID."));
                continue;
            }
            claims.insert(claim);
            ++plugins;
            if (metadata.type != "hid") {
                continue;
            }
            bool present = false;
            for (const auto &endpoint : hid.endpoints()) {
                if (endpoint.vendorId == metadata.vendorId && endpoint.productId == metadata.productId) {
                    present = true;
                    add(file, accessible(hid.nodePath(endpoint)) ? "ok" : "problem",
                        accessible(hid.nodePath(endpoint))
                            ? QObject::tr("Matching hidraw node is accessible.")
                            : QObject::tr("Install Omaneon's udev rules and reconnect the device."));
                }
            }
            if (!present) {
                add(file, "warning", QObject::tr("No matching HID device present; connect the device."));
            }
        }
    }
    add(QObject::tr("Plugins"), plugins ? "ok" : "problem",
        QObject::tr("%1 plugins found.").arg(plugins));
    const bool loaded = QFileInfo::exists(paths.sys + "/class/i2c-dev")
        || !QDir(paths.dev).entryList({"i2c-*"}, QDir::System | QDir::Files).isEmpty();
    add(QObject::tr("i2c-dev"), loaded ? "ok" : "warning",
        loaded ? QObject::tr("i2c-dev is available.")
               : QObject::tr("Load i2c-dev at next boot or with sudo modprobe i2c-dev."));
    const bool enabled = HostConfig::smbusEnabled(paths.config);
    add(QObject::tr("SMBus configuration"), enabled ? "ok" : "warning",
        enabled ? QObject::tr("SMBus is enabled.") : QObject::tr("SMBus is disabled by configuration."));
    const auto adapters = smbus.endpoints();
    add(QObject::tr("GPU adapters"), adapters.isEmpty() ? "warning" : "ok",
        QObject::tr("%1 eligible GPU adapters found.").arg(adapters.size()));
    for (const auto &adapter : adapters) {
        add(adapter.name, accessible(smbus.nodePath(adapter)) ? "ok" : "problem",
            accessible(smbus.nodePath(adapter)) ? QObject::tr("Adapter node is accessible.")
                : QObject::tr("Install GPU udev rules and reload them or reboot."));
    }
    const auto conflicts = ConflictDetector::scan(paths.proc);
    add(QObject::tr("Conflicts"), conflicts.isEmpty() ? "ok" : "problem",
        conflicts.isEmpty() ? QObject::tr("No competing RGB programs found.")
                           : QObject::tr("Stop competing RGB programs: %1")
                               .arg(QString::fromUtf8(QJsonDocument(conflicts)
                                                         .toJson(QJsonDocument::Compact))));
    add(QObject::tr("Graphical session"), paths.graphical ? "ok" : "warning",
        QObject::tr("Hyprland must activate graphical-session.target and import WAYLAND_DISPLAY."));
    QFileInfo config(paths.config);
    while (!config.exists() && config.absoluteFilePath() != "/") {
        config.setFile(config.absolutePath());
    }
    const bool writable = config.isDir()
        && ::access(QFile::encodeName(config.absoluteFilePath()).constData(), W_OK | X_OK) == 0;
    add(QObject::tr("Config directory"), writable
            ? "ok" : "problem",
        QObject::tr("The config directory or its nearest existing parent must be writable."));
    return checks;
}

int Doctor::exitCode(const QJsonArray &checks)
{
    for (const auto &check : checks) {
        if (check.toObject().value("level") != "ok") {
            return 1;
        }
    }
    return 0;
}

int Doctor::run(bool json)
{
    QJsonObject status;
    DaemonClient client(daemonSocketPath());
    QEventLoop loop;
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(&client, &DaemonClient::connectionFailed, &loop, &QEventLoop::quit);
    QObject::connect(&client, &DaemonClient::changed, &loop, [&] {
        if (client.connected()) {
            client.request("status", {}, [&](const QJsonObject &value, const QString &) {
                status = value;
                loop.quit();
            });
        }
    });
    deadline.start(2500);
    QTimer::singleShot(0, &client, &DaemonClient::connectToDaemon);
    loop.exec();
    DoctorPaths paths;
    paths.config = HostConfig::directory();
    paths.plugins = DeviceManager::pluginPaths();
    paths.effects = EffectRenderer::effectPaths();
    paths.effects.append(":/effects");
    paths.graphical = !qEnvironmentVariable("WAYLAND_DISPLAY").isEmpty()
        || !qEnvironmentVariable("DISPLAY").isEmpty();
    const auto checks = check(paths, status);
    QTextStream out(stdout);
    if (json) {
        out << QJsonDocument(checks).toJson(QJsonDocument::Compact) << Qt::endl;
    } else {
        for (const auto &value : checks) {
            const auto row = value.toObject();
            out << row.value("level").toString() << ": " << row.value("name").toString()
                << ": " << row.value("advice").toString() << Qt::endl;
        }
    }
    return exitCode(checks);
}
