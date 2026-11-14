#pragma once

#include "deviceenumerator.h"

// Children and their immutable routing list outlive all manager workers.
class CompositeEnumerator final : public DeviceEnumerator
{
    Q_OBJECT
public:
    explicit CompositeEnumerator(const QList<DeviceEnumerator *> &children, QObject *parent = nullptr);
    void rescan() override;
    QList<DeviceEndpoint> endpoints() const override;
    std::unique_ptr<Transport> open(const DeviceEndpoint &endpoint, QString *error) override;

private:
    const QList<DeviceEnumerator *> m_children;
};
