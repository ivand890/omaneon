#include "deviceenumerator.h"

QString DeviceEndpoint::id() const
{
    if (bus == "smbus") {
        return QString("smbus:%1:0x%2").arg(path).arg(address, 2, 16, QChar('0'));
    }
    if (bus == "virtual") {
        return "virtual:" + path;
    }
    return QString("%1:%2:%3:%4").arg(bus).arg(vendorId, 4, 16, QChar('0'))
        .arg(productId, 4, 16, QChar('0')).arg(serial.isEmpty() ? path : serial);
}

QVariantMap DeviceEndpoint::properties() const
{
    return {{"bus", bus}, {"adapter", adapter}, {"address", address}, {"vendorId", vendorId}, {"productId", productId},
            {"interface", interface}, {"usage", usage}, {"usagePage", usagePage},
            {"collection", collection}, {"featureReports", featureReports}, {"path", path}, {"serial", serial}, {"name", name}};
}
