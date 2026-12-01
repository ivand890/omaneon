#pragma once

#include "transport.h"
#include <QObject>
#include <QVariantMap>
#include <memory>

struct DeviceEndpoint
{
    QString bus;
    QVariantMap adapter;
    int address = 0;
    int vendorId = 0;
    int productId = 0;
    int interface = 0;
    int usage = 0;
    int usagePage = 0;
    int collection = 0;
    QVariantList featureReports;
    QString path;
    QString serial;
    QString name;

    QString id() const;
    QVariantMap properties() const;
};

class DeviceEnumerator : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void rescan() {}
    virtual QList<DeviceEndpoint> endpoints() const = 0;
    // Called on a device worker. Implementations must be thread-safe, bounded,
    // and return a transport created on that calling thread, even during removal.
    virtual std::unique_ptr<Transport> open(const DeviceEndpoint &endpoint, QString *error) = 0;

signals:
    void changed();
};
