#pragma once
#include <QJSValue>
#include <QVariantMap>
class QJSEngine;
namespace Parameters {
bool value(const QVariantMap &spec, const QVariant &value);
bool spec(const QJSValue &item, QJSEngine *engine, bool effect = false);
bool integer(const QVariantMap &spec);
bool themeKey(const QVariant &value);
bool effectValue(const QVariantMap &spec, const QVariant &value);
}
