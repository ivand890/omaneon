#pragma once

#include <QString>
#include <QVariantMap>

namespace DisplayText {
QVariantMap error(const QString &source);
QString sanitize(const QString &source);
}
