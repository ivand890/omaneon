#include "compositeenumerator.h"

CompositeEnumerator::CompositeEnumerator(const QList<DeviceEnumerator *> &children, QObject *parent)
    : DeviceEnumerator(parent), m_children(children)
{
    for (auto *child : m_children) {
        child->setParent(this);
        connect(child, &DeviceEnumerator::changed, this, &DeviceEnumerator::changed);
    }
}

QList<DeviceEndpoint> CompositeEnumerator::endpoints() const
{
    QList<DeviceEndpoint> result;
    for (auto *child : m_children) {
        result.append(child->endpoints());
    }
    return result;
}

std::unique_ptr<Transport> CompositeEnumerator::open(const DeviceEndpoint &endpoint, QString *error)
{
    for (auto *child : m_children) {
        for (const auto &candidate : child->endpoints()) {
            if (candidate.id() == endpoint.id()
                || (candidate.bus == "smbus" && endpoint.bus == "smbus"
                    && candidate.path == endpoint.path)) {
                return child->open(endpoint, error);
            }
        }
    }
    *error = tr("Device went away.");
    return {};
}

void CompositeEnumerator::rescan()
{
    for (auto *child : m_children) {
        child->rescan();
    }
}
