// Source: original work for Omaneon; xdg-desktop-portal ScreenCast and PipeWire/SPA public APIs.
#pragma once

#include <QImage>
#include <QVariantMap>
#include <optional>

struct spa_buffer;
struct spa_video_info_raw;
class QDBusArgument;

namespace PortalScreen {
enum class RequestResult { Granted, Denied, Failed };

// Wire type for each element of the portal's a(ua{sv}) stream list.
struct StreamEntry {
    quint32 node = 0;
    QVariantMap properties;
};
const QDBusArgument &operator>>(const QDBusArgument &argument, StreamEntry &entry);

struct Stream {
    quint32 node;
    quint64 serial;
};

struct StartResult {
    RequestResult result;
    std::optional<Stream> stream;
    QString restoreToken;
};

QVariantMap requestOptions(const QString &requestToken);
QVariantMap createOptions(const QString &requestToken, const QString &sessionToken);
QVariantMap selectOptions(const QString &requestToken, const QString &restoreToken);
RequestResult requestResult(uint response);
StartResult startResult(uint response, const QVariantMap &results);
QString defaultTokenPath();
QString takeRestoreToken(const QString &path);
bool saveRestoreToken(const QString &path, const QString &token);

// The image can borrow the buffer; use it only while the buffer is dequeued.
QImage screenImage(const spa_buffer &buffer, const spa_video_info_raw &format);
}
