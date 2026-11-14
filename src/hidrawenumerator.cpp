#include "hidrawenumerator.h"
#include "hidrawtransport.h"

#include <QDir>
#include <QFile>
#include <QMutexLocker>
#include <QRegularExpression>
#include <cerrno>
#include <cstring>
#include <fcntl.h>

namespace {
QByteArray contents(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.read(65536) : QByteArray();
}
}

HidrawEnumerator::HidrawEnumerator(const QString &sysRoot, const QString &devRoot, QObject *parent)
    : DeviceEnumerator(parent), m_sysRoot(sysRoot), m_devRoot(devRoot)
{
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(250);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &HidrawEnumerator::rescan);
    rescan();
}

QPair<int, int> HidrawEnumerator::collectionUsage(const QByteArray &descriptor)
{
    quint32 page = 0;
    quint32 usage = 0;
    QList<quint32> pages;
    bool hasUsage = false;
    for (qsizetype offset = 0; offset < descriptor.size();) {
        const quint8 prefix = quint8(descriptor[offset++]);
        if (prefix == 0xfe) {
            if (descriptor.size() - offset < 2) {
                return {};
            }
            const int length = quint8(descriptor[offset]);
            offset += 2;
            if (descriptor.size() - offset < length) {
                return {};
            }
            offset += length;
            continue;
        }
        const int size = (prefix & 3) == 3 ? 4 : prefix & 3;
        if (descriptor.size() - offset < size) {
            return {};
        }
        quint32 data = 0;
        for (int i = 0; i < size; ++i) {
            data |= quint32(quint8(descriptor[offset++])) << (8 * i);
        }
        const int type = (prefix >> 2) & 3;
        const int tag = prefix >> 4;
        if (type == 1 && tag == 0) {
            page = data;
        } else if (type == 1 && tag == 10) {
            pages.append(page);
        } else if (type == 1 && tag == 11) {
            if (pages.isEmpty()) {
                return {};
            }
            page = pages.takeLast();
        } else if (type == 2 && (tag == 0 || tag == 1) && !hasUsage) {
            usage = data & 0xffff;
            if (size == 4) {
                // Extended local usages carry their own page.
                usage |= data & 0xffff0000;
            } else {
                usage |= (page & 0xffff) << 16;
            }
            hasUsage = true;
        } else if (type == 0) {
            if (tag == 10) {
                return {int(hasUsage ? usage >> 16 : page), int(usage & 0xffff)};
            }
            if (tag == 12) {
                return {};
            }
            hasUsage = false;
            usage = 0;
        }
    }
    return {};
}

void HidrawEnumerator::rescan()
{
    const QString hidRoot = m_sysRoot + "/class/hidraw";
    // Watch parents too so a missing class directory can appear later.
    for (const auto &path : {m_devRoot, m_sysRoot, m_sysRoot + "/class", hidRoot}) {
        if (QFileInfo(path).isDir() && !m_watcher.directories().contains(path)) {
            m_watcher.addPath(path);
        }
    }
    QList<DeviceEndpoint> endpoints;
    QMap<QString, QString> nodes;
    for (const auto &node : QDir(hidRoot).entryList({"hidraw*"}, QDir::Dirs, QDir::Name)) {
        if (!QRegularExpression("^hidraw[0-9]+$").match(node).hasMatch()) {
            continue;
        }
        const QString devicePath = hidRoot + '/' + node + "/device";
        QMap<QByteArray, QByteArray> values;
        for (const auto &line : contents(devicePath + "/uevent").split('\n')) {
            const auto equals = line.indexOf('=');
            if (equals > 0 && line.left(equals) != "HID_UNIQ") {
                values.insert(line.left(equals), line.mid(equals + 1));
            }
        }
        const auto ids = values.value("HID_ID").split(':');
        if (ids.size() != 3) {
            continue;
        }
        bool busOk = false;
        bool vendorOk = false;
        bool productOk = false;
        const uint bus = ids[0].toUInt(&busOk, 16);
        const uint vendor = ids[1].toUInt(&vendorOk, 16);
        const uint product = ids[2].toUInt(&productOk, 16);
        if (!busOk || bus != 3 || !vendorOk || !productOk || vendor > 65535 || product > 65535) {
            continue;
        }
        DeviceEndpoint endpoint;
        endpoint.bus = "hid";
        endpoint.vendorId = int(vendor);
        endpoint.productId = int(product);
        endpoint.name = QString::fromUtf8(values.value("HID_NAME"));
        const QString resolved = QFileInfo(devicePath).canonicalFilePath();
        if (resolved.isEmpty()) {
            continue;
        }
        QDir ancestor(resolved);
        QString interfacePath;
        bool interfaceFound = false;
        while (!ancestor.path().isEmpty()) {
            const auto number = contents(ancestor.filePath("bInterfaceNumber")).trimmed();
            if (!number.isEmpty()) {
                bool ok = false;
                endpoint.interface = number.toInt(&ok, 16);
                if (ok && endpoint.interface >= 0 && endpoint.interface <= 255) {
                    interfacePath = ancestor.dirName();
                    interfaceFound = true;
                }
                break;
            }
            if (!ancestor.cdUp()) {
                break;
            }
        }
        if (!interfaceFound) {
            continue;
        }
        // The USB interface basename preserves topology across hidraw renumbering.
        if (!QRegularExpression("^[0-9]+-[0-9]+(?:\\.[0-9]+)*:[0-9]+\\.[0-9]+$")
                 .match(interfacePath).hasMatch()) {
            const QString phys = QString::fromUtf8(values.value("HID_PHYS"));
            const auto match = QRegularExpression("^usb-(.+)-([0-9]+(?:\\.[0-9]+)*)/input[0-9]+$")
                                   .match(phys);
            if (!match.hasMatch()) {
                continue;
            }
            interfacePath = match.captured(1) + '-' + match.captured(2)
                + QString(":1.%1").arg(endpoint.interface);
        }
        endpoint.path = interfacePath;
        const auto usage = collectionUsage(contents(devicePath + "/report_descriptor"));
        endpoint.usagePage = usage.first;
        endpoint.usage = usage.second;
        if (!nodes.contains(endpoint.id())) {
            endpoints.append(endpoint);
            nodes.insert(endpoint.id(), m_devRoot + '/' + node);
        }
    }
    bool different = false;
    {
        QMutexLocker lock(&m_mutex);
        QMap<QString, QVariantMap> previous;
        QMap<QString, QVariantMap> current;
        for (const auto &endpoint : m_endpoints) {
            previous.insert(endpoint.id(), endpoint.properties());
        }
        for (const auto &endpoint : endpoints) {
            current.insert(endpoint.id(), endpoint.properties());
        }
        different = previous != current;
        m_endpoints = endpoints;
        m_nodes = nodes;
    }
    if (different) {
        emit changed();
    }
}

QList<DeviceEndpoint> HidrawEnumerator::endpoints() const
{
    QMutexLocker lock(&m_mutex);
    return m_endpoints;
}

std::unique_ptr<Transport> HidrawEnumerator::open(const DeviceEndpoint &endpoint, QString *error)
{
    error->clear();
    // Serialize against map replacement; no QObject watcher is touched on a worker.
    QMutexLocker lock(&m_mutex);
    const auto node = m_nodes.value(endpoint.id());
    const int fd = node.isEmpty() ? -1
        : ::open(QFile::encodeName(node).constData(), O_RDWR | O_CLOEXEC | O_NONBLOCK);
    const int code = node.isEmpty() ? ENOENT : errno;
    if (fd >= 0) {
        return std::make_unique<HidrawTransport>(fd);
    }
    if (code == EACCES) {
        *error = tr("HID access denied. Install the Omaneon udev rules and reconnect the device.");
    } else if (code == ENOENT || code == ENODEV) {
        *error = tr("HID device went away.");
    } else {
        *error = tr("Cannot open HID device: %1").arg(QString::fromLocal8Bit(std::strerror(code)));
    }
    return {};
}

QString HidrawEnumerator::nodePath(const DeviceEndpoint &endpoint) const
{
    QMutexLocker lock(&m_mutex);
    return m_nodes.value(endpoint.id());
}
