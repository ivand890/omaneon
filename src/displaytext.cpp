#include "displaytext.h"

#include <QRegularExpression>

namespace {
bool isUnsafeDisplayChar(QChar ch)
{
    const ushort code = ch.unicode();
    const auto category = ch.category();
    if (category == QChar::Other_Control
        || category == QChar::Separator_Line
        || category == QChar::Separator_Paragraph) {
        return true;
    }
    // Replace Unicode Bidi_Control formatting characters so untrusted names
    // cannot reorder or spoof visible paths and extensions.
    return code == 0x061C
        || code == 0x200E || code == 0x200F
        || (code >= 0x202A && code <= 0x202E)
        || (code >= 0x2066 && code <= 0x2069);
}
} // namespace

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

QString DisplayText::sanitize(const QString &source)
{
    bool clean = true;
    for (const QChar ch : source) {
        if (isUnsafeDisplayChar(ch)) {
            clean = false;
            break;
        }
    }
    if (clean) {
        return source;
    }
    QString out;
    out.reserve(source.size());
    for (const QChar ch : source) {
        out.append(isUnsafeDisplayChar(ch) ? QChar(QChar::ReplacementCharacter) : ch);
    }
    return out;
}
