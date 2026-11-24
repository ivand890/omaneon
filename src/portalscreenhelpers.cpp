// Source: original work for Omaneon; xdg-desktop-portal ScreenCast and PipeWire/SPA public APIs.
#include "portalscreenhelpers.h"

#include <QDBusArgument>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTransform>
#include <spa/buffer/buffer.h>
#include <spa/param/video/raw.h>
#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

namespace {
// Monitors and windows. A region is a monitor source the portal crops.
constexpr uint MonitorOrWindow = 1 | 2;
constexpr uint HiddenCursor = 1;
constexpr uint PersistUntilRevoked = 2;
constexpr qsizetype MaxTokenBytes = 64 * 1024;

bool validToken(const QString &token)
{
    return !token.isEmpty() && !token.contains(QChar::Null) && token.toUtf8().size() <= MaxTokenBytes;
}

bool privateDirectory(const QString &path)
{
    const auto name = QFile::encodeName(path);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    if (::mkdir(name.constData(), 0700) == 0) {
        return true;
    }
    struct stat info{};
    return ::lstat(name.constData(), &info) == 0 && S_ISDIR(info.st_mode) && info.st_uid == ::geteuid()
        && ((info.st_mode & 07777) == 0700 || ::chmod(name.constData(), 0700) == 0);
}

QImage::Format imageFormat(spa_video_format format)
{
    switch (format) {
    case SPA_VIDEO_FORMAT_BGRx:
        // Both supported package architectures store native RGB32 in BGR byte order.
        return QImage::Format_RGB32;
    case SPA_VIDEO_FORMAT_BGRA:
        return QImage::Format_ARGB32;
    case SPA_VIDEO_FORMAT_RGBx:
        return QImage::Format_RGBX8888;
    case SPA_VIDEO_FORMAT_RGBA:
        return QImage::Format_RGBA8888;
    default:
        return QImage::Format_Invalid;
    }
}
}

namespace PortalScreen {
const QDBusArgument &operator>>(const QDBusArgument &argument, StreamEntry &entry)
{
    argument.beginStructure();
    argument >> entry.node >> entry.properties;
    argument.endStructure();
    return argument;
}

QVariantMap requestOptions(const QString &requestToken)
{
    return {{"handle_token", requestToken}};
}

QVariantMap createOptions(const QString &requestToken, const QString &sessionToken)
{
    auto options = requestOptions(requestToken);
    options.insert("session_handle_token", sessionToken);
    return options;
}

QVariantMap selectOptions(const QString &requestToken, const QString &restoreToken)
{
    auto options = requestOptions(requestToken);
    options.insert("types", MonitorOrWindow);
    options.insert("multiple", false);
    options.insert("cursor_mode", HiddenCursor);
    options.insert("persist_mode", PersistUntilRevoked);
    if (validToken(restoreToken)) {
        // ScreenCast falls back to its normal consent dialog if it cannot restore this token.
        options.insert("restore_token", restoreToken);
    }
    return options;
}

RequestResult requestResult(uint response)
{
    switch (response) {
    case 0: return RequestResult::Granted;
    case 1: return RequestResult::Denied;
    default: return RequestResult::Failed;
    }
}

StartResult startResult(uint response, const QVariantMap &results)
{
    StartResult reply{requestResult(response), std::nullopt, {}};
    if (reply.result != RequestResult::Granted) {
        return reply;
    }
    const auto streams = results.value("streams");
    QList<StreamEntry> entries;
    if (streams.metaType() == QMetaType::fromType<QDBusArgument>()) {
        const auto wire = streams.value<QDBusArgument>();
        if (wire.currentSignature() == QStringLiteral("a(ua{sv})")) {
            wire >> entries;
        }
    } else if (streams.metaType() == QMetaType::fromType<QList<StreamEntry>>()) {
        entries = streams.value<QList<StreamEntry>>();
    }
    if (entries.size() != 1) {
        return reply;
    }
    const auto &[node, properties] = entries.constFirst();
    // Whatever the owner picked in the consent dialog is accepted: a monitor,
    // a window or a region.
    if (node == 0 || node == std::numeric_limits<quint32>::max()) {
        return reply;
    }
    const auto serial = properties.value("pipewire-serial");
    reply.stream = Stream{node, serial.metaType().id() == QMetaType::ULongLong ? serial.toULongLong() : 0};
    const auto token = results.value("restore_token");
    if (token.metaType().id() == QMetaType::QString && validToken(token.toString())) {
        reply.restoreToken = token.toString();
    }
    return reply;
}

QString defaultTokenPath()
{
    const auto serviceState = qEnvironmentVariable("STATE_DIRECTORY");
    if (QDir::isAbsolutePath(serviceState)) {
        return QDir(serviceState).filePath("screen-restore-token");
    }
    auto state = qEnvironmentVariable("XDG_STATE_HOME");
    if (!QDir::isAbsolutePath(state)) {
        state = QDir::home().filePath(".local/state");
    }
    return QDir(state).filePath("omaneon/screen-restore-token");
}

QString takeRestoreToken(const QString &path)
{
    QFile file(path);
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return {};
    }
    struct stat info{};
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_uid != ::geteuid()
        || (info.st_mode & 07777) != 0600 || !file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return {};
    }
    // Remove before offering the token so an interrupted request cannot reuse it.
    if (::unlink(QFile::encodeName(path).constData()) != 0) {
        return {};
    }
    const auto data = file.read(MaxTokenBytes * 6 + 128);
    const auto token = QJsonDocument::fromJson(data).object().value("restore_token").toString();
    return file.atEnd() && validToken(token) ? token : QString{};
}

bool saveRestoreToken(const QString &path, const QString &token)
{
    if (token.isEmpty()) {
        return !QFileInfo::exists(path) || QFile::remove(path);
    }
    if (!validToken(token) || !privateDirectory(QFileInfo(path).absolutePath()) || QFileInfo(path).isSymLink()) {
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)
        || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        return false;
    }
    const auto json = QJsonDocument(QJsonObject{{"restore_token", token}}).toJson(QJsonDocument::Compact);
    return file.write(json) == json.size() && file.commit();
}

QImage screenImage(const spa_buffer &buffer, const spa_video_info_raw &format)
{
    const auto qtFormat = imageFormat(format.format);
    const auto [width, height] = format.size;
    constexpr uint MaxDimension = 32768;
    if (qtFormat == QImage::Format_Invalid || !width || !height || width > MaxDimension || height > MaxDimension
        || buffer.n_datas != 1 || !buffer.datas) {
        return {};
    }
    const auto &plane = buffer.datas[0];
    const auto *chunk = plane.chunk;
    if ((plane.type != SPA_DATA_MemFd && plane.type != SPA_DATA_MemPtr) || !plane.data || !plane.maxsize
        || !chunk || (chunk->flags & (SPA_CHUNK_FLAG_CORRUPTED | SPA_CHUNK_FLAG_EMPTY))) {
        return {};
    }
    const auto offset = chunk->offset % plane.maxsize;
    const auto *pixels = static_cast<const uchar *>(plane.data) + offset;
    const uint rowBytes = width * 4;
    const qint64 stride = chunk->stride ? chunk->stride : rowBytes;
    const qint64 bytes = std::min(chunk->size, plane.maxsize - offset);
    if (stride < rowBytes || bytes < stride * (height - 1) + rowBytes) {
        return {};
    }

    QImage image;
    if (stride % 4 == 0 && quintptr(pixels) % 4 == 0 && bytes >= stride * height) {
        image = QImage(pixels, int(width), int(height), stride, qtFormat);
    } else {
        // QImage blitters can assume alignment and storage for the last row's padding.
        image = QImage(int(width), int(height), qtFormat);
        if (image.isNull()) {
            return {};
        }
        for (uint y = 0; y < height; ++y) {
            std::memcpy(image.scanLine(int(y)), pixels + y * stride, rowBytes);
        }
    }
    const auto *crop = static_cast<const spa_meta_region *>(
        spa_buffer_find_meta_data(&buffer, SPA_META_VideoCrop, sizeof(spa_meta_region)));
    if (crop && spa_meta_region_is_valid(crop)) {
        const auto &[position, size] = crop->region;
        if (position.x < 0 || position.y < 0 || uint(position.x) >= width || uint(position.y) >= height
            || size.width > width - uint(position.x) || size.height > height - uint(position.y)) {
            return {};
        }
        const QRect rect(position.x, position.y, int(size.width), int(size.height));
        if (rect != image.rect()) {
            image = image.copy(rect);
        }
    }
    const auto *transform = static_cast<const spa_meta_videotransform *>(
        spa_buffer_find_meta_data(&buffer, SPA_META_VideoTransform, sizeof(spa_meta_videotransform)));
    const auto orientation = transform ? transform->transform : uint(SPA_META_TRANSFORMATION_None);
    if (orientation > SPA_META_TRANSFORMATION_Flipped270) {
        return {};
    }
    if (orientation != SPA_META_TRANSFORMATION_None) {
        QTransform matrix;
        matrix.rotate(-90 * int(orientation % 4));
        if (orientation >= SPA_META_TRANSFORMATION_Flipped) {
            matrix.scale(-1, 1);
        }
        image = image.transformed(matrix);
    }
    return image;
}
}
