#pragma once
#include <QJSValue>
#include <QVariantMap>
class QJSEngine;
namespace Parameters {
bool value(const QVariantMap &spec, const QVariant &value);
bool spec(const QJSValue &item, QJSEngine *engine);
}
