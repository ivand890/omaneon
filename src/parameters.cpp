#include "parameters.h"
#include "theme.h"
#include <QJSEngine>
#include <QRegularExpression>
#include <QSet>
#include <cmath>

namespace {
bool numeric(const QVariant &v)
{
    return v.metaType().id() == QMetaType::Double || v.metaType().id() == QMetaType::Int
        || v.metaType().id() == QMetaType::LongLong;
}
}

bool Parameters::value(const QVariantMap &spec, const QVariant &value)
{
    const QString type = spec.value("type").toString();
    if (type == "boolean") {
        return value.metaType().id() == QMetaType::Bool;
    }
    if (type == "color") {
        return value.metaType().id() == QMetaType::QString
            && QRegularExpression(QStringLiteral("^#[0-9a-fA-F]{6}$")).match(value.toString()).hasMatch();
    }
    if (type == "combobox") {
        return value.metaType().id() == QMetaType::QString
            && spec.value("values").toList().contains(value);
    }
    if (type != "number" || !numeric(value) || !std::isfinite(value.toDouble())) {
        return false;
    }
    double n = value.toDouble();
    if ((spec.contains("min") && n < spec.value("min").toDouble())
        || (spec.contains("max") && n > spec.value("max").toDouble())) {
        return false;
    }
    if (spec.contains("step")) {
        double steps = (n - spec.value("min", 0).toDouble()) / spec.value("step").toDouble();
        if (std::abs(steps - std::round(steps)) > 1e-8) {
            return false;
        }
    }
    return true;
}

bool Parameters::integer(const QVariantMap &spec)
{
    // Valid values are min + n * step, so both must be whole for every value to be whole.
    const double step = spec.value("step", 0).toDouble();
    const double min = spec.value("min", 0).toDouble();
    return spec.value("type").toString() == "number" && step >= 1
        && step == std::floor(step) && min == std::floor(min);
}

bool Parameters::themeKey(const QVariant &value)
{
    return value.metaType().id() == QMetaType::QString
        && (Theme::colorKeys() + QStringList{"accent", "background", "foreground"}).contains(value.toString());
}

bool Parameters::effectValue(const QVariantMap &spec, const QVariant &v)
{
    return value(spec, v) || (spec.value("type") == "color" && themeKey(v));
}

bool Parameters::spec(const QJSValue &item, QJSEngine *engine, bool effect)
{
    const QVariantMap spec = item.toVariant().toMap();
    const QString property = spec.value("property").toString();
    QString type = spec.value("type").toString();
    if (!item.property("property").isString()
        || !QRegularExpression(QStringLiteral("^[A-Za-z_$][A-Za-z0-9_$]*$"))
                .match(property).hasMatch()
        || property == "device" || engine->globalObject().hasProperty(property)
        || QStringList({"let", "const", "var", "for", "while", "if", "else", "return",
                        "function", "class", "new", "this", "super", "import", "export",
                        "default", "delete", "typeof", "void", "in", "instanceof", "do",
                        "switch", "case", "break", "continue", "try", "catch", "finally",
                        "throw", "with", "debugger", "yield", "await", "enum", "extends",
                        "implements", "interface", "package", "private", "protected",
                        "public", "static", "null", "true", "false"}).contains(property)
        || !item.property("label").isString() || spec.value("label").toString().isEmpty()
        || !item.property("type").isString()
        || !QStringList({"number", "boolean", "color", "combobox"}).contains(type)) {
        return false;
    }

    const QStringList fields = {QStringLiteral("min"), QStringLiteral("max"), QStringLiteral("step")};
    for (const QString &field : fields) {
        if (spec.contains(field) && (type != "number" || !numeric(spec.value(field))
            || !std::isfinite(spec.value(field).toDouble())
            || (field == "step" && spec.value(field).toDouble() <= 0))) {
            return false;
        }
    }
    if (spec.contains("min") && spec.contains("max")
        && spec.value("min").toDouble() > spec.value("max").toDouble()) {
        return false;
    }
    if (type == "combobox") {
        QJSValue choices = item.property("values");
        if (!choices.isArray() || choices.property("length").toUInt() == 0
            || choices.property("length").toUInt() > 256) {
            return false;
        }
        QSet<QString> seen;
        for (uint j = 0; j < choices.property("length").toUInt(); ++j) {
            QJSValue choice = choices.property(j);
            if (!choice.isString() || seen.contains(choice.toString())) {
                return false;
            }
            seen.insert(choice.toString());
        }
    } else if (spec.contains("values")) {
        return false;
    }
    const bool validDefault = effect ? effectValue(spec, spec.value("default"))
                                     : value(spec, spec.value("default"));
    if (!spec.contains("default") || !validDefault) {
        return false;
    }
    return true;
}
