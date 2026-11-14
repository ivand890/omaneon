#include "displaytext.h"

#include <QRegularExpression>

QVariantMap DisplayText::error(const QString &source)
{
    // Only the host's unambiguous Error shape is split; other diagnostics stay intact.
    static const QRegularExpression host(
        QStringLiteral("^([^\\r\\n]+):([0-9]+): Error: ([^\\r\\n]*)$"));
    const auto match = host.match(source);
    if (!match.hasMatch()) {
        return {{"message", source}, {"file", QString()}, {"line", QString()}};
    }
    return {{"message", match.captured(3)}, {"file", match.captured(1)},
            {"line", match.captured(2)}};
}
