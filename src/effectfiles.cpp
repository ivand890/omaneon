#include "effectfiles.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QUuid>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

namespace EffectFiles {

namespace {
struct ScopedFd {
    int fd = -1;
    explicit ScopedFd(int f) : fd(f) {}
    ~ScopedFd()
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }
    ScopedFd(const ScopedFd &) = delete;
    ScopedFd &operator=(const ScopedFd &) = delete;
};

struct UnlinkAtGuard {
    int dirfd = -1;
    QByteArray name;
    bool armed = true;
    ~UnlinkAtGuard()
    {
        if (armed && dirfd >= 0 && !name.isEmpty()) {
            ::unlinkat(dirfd, name.constData(), 0);
        }
    }
    UnlinkAtGuard(const UnlinkAtGuard &) = delete;
    UnlinkAtGuard &operator=(const UnlinkAtGuard &) = delete;
};

QString normalizeDirectory(const QString &directory)
{
    return directory.isEmpty() ? directory : QDir::cleanPath(directory);
}

QString errnoText(int err)
{
    return QString::fromLocal8Bit(std::strerror(err));
}

bool writeAll(int fd, const QByteArray &bytes, int *err)
{
    const char *ptr = bytes.constData();
    qsizetype remaining = bytes.size();
    while (remaining > 0) {
        const ssize_t written = ::write(fd, ptr, size_t(remaining));
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            *err = errno;
            return false;
        }
        if (written == 0) {
            *err = EIO;
            return false;
        }
        ptr += written;
        remaining -= written;
    }
    return true;
}

bool writeAtomicAt(int dirfd, const QByteArray &targetName, const QByteArray &bytes, bool replace,
                   const std::function<void()> &beforePublish, int *errOut)
{
    *errOut = 0;
    // Hidden non-.qml staging name is fixed-length so max-length IDs can be stored and never discovered mid-write.
    const QByteArray stagedName = ".omaneon-" + QUuid::createUuid().toByteArray(QUuid::Id128) + ".tmp";
    const int fd = ::openat(dirfd, stagedName.constData(),
                            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
    if (fd < 0) {
        *errOut = errno;
        return false;
    }
    UnlinkAtGuard cleanup{dirfd, stagedName, true};

    int writeErr = 0;
    bool ok = writeAll(fd, bytes, &writeErr);
    if (ok) {
        while (::fsync(fd) != 0) {
            if (errno == EINTR) {
                continue;
            }
            writeErr = errno;
            ok = false;
            break;
        }
    }
    if (::close(fd) != 0 && ok) {
        writeErr = errno;
        ok = false;
    }
    if (!ok) {
        *errOut = writeErr;
        return false;
    }

    if (beforePublish) {
        beforePublish();
    }

    if (replace) {
        if (::renameat(dirfd, stagedName.constData(), dirfd, targetName.constData()) != 0) {
            *errOut = errno;
            return false;
        }
        cleanup.armed = false;
        return true;
    }

    // Publish atomically without overwriting; closes the race if the destination appeared meanwhile.
    if (::renameat2(dirfd, stagedName.constData(), dirfd, targetName.constData(),
                    RENAME_NOREPLACE) == 0) {
        cleanup.armed = false;
        return true;
    }
    int err = errno;
    if (err == ENOSYS || err == EINVAL || err == EOPNOTSUPP) {
        if (::linkat(dirfd, stagedName.constData(), dirfd, targetName.constData(), 0) == 0) {
            // Keep cleanup armed so the temporary link is unlinked now that targetName holds the inode.
            return true;
        }
        err = errno;
    }
    *errOut = err;
    return false;
}

bool isAsciiAlphaNum(ushort c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

bool checkDirectoryNotSymlink(const QString &directory, QString *code, QString *error)
{
    const QString clean = normalizeDirectory(directory);
    if (clean.isEmpty() || clean.startsWith(':')) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("No user effects directory is configured.");
        return false;
    }
    const QByteArray encoded = QFile::encodeName(clean);
    struct stat st {};
    if (::lstat(encoded.constData(), &st) == 0) {
        if (S_ISLNK(st.st_mode)) {
            *code = QStringLiteral("effect_io_error");
            *error = QObject::tr("User effects directory must not be a symbolic link.");
            return false;
        }
        if (!S_ISDIR(st.st_mode)) {
            *code = QStringLiteral("effect_io_error");
            *error = QObject::tr("User effects path is not a directory.");
            return false;
        }
    } else if (errno != ENOENT) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Cannot access user effects directory: %1").arg(errnoText(errno));
        return false;
    }
    return true;
}

bool checkTargetWritableAt(int dirfd, const QByteArray &fileName, const QString &id, bool replace,
                           QString *code, QString *error)
{
    struct stat st {};
    if (::fstatat(dirfd, fileName.constData(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISLNK(st.st_mode)) {
            *code = QStringLiteral("effect_io_error");
            *error = QObject::tr("Refusing to overwrite symbolic link: %1").arg(id);
            return false;
        }
        if (!S_ISREG(st.st_mode)) {
            *code = QStringLiteral("effect_io_error");
            *error = QObject::tr("Refusing to overwrite non-regular file: %1").arg(id);
            return false;
        }
        if (!replace) {
            *code = QStringLiteral("effect_exists");
            *error = QObject::tr("Effect already exists: %1. Pass --replace to overwrite.").arg(id);
            return false;
        }
    } else if (errno != ENOENT) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Cannot inspect effect file: %1").arg(errnoText(errno));
        return false;
    }
    return true;
}
} // namespace

bool validImportId(const QString &id)
{
    if (id.isEmpty() || id.size() > MaxIdLength) {
        return false;
    }
    if (!isAsciiAlphaNum(id.at(0).unicode())) {
        return false;
    }
    for (qsizetype i = 1; i < id.size(); ++i) {
        const ushort c = id.at(i).unicode();
        if (!isAsciiAlphaNum(c) && c != '-' && c != '_') {
            return false;
        }
    }
    return true;
}

bool validDeleteId(const QString &id)
{
    if (id.isEmpty() || id.startsWith('.') || id.contains('/') || id.contains(QChar('\0'))) {
        return false;
    }
    const QByteArray fileName = QFile::encodeName(id + QStringLiteral(".qml"));
    return !fileName.isEmpty() && fileName.size() <= MaxFileNameBytes;
}

QString deriveIdFromPath(const QString &filePath)
{
    const QString name = QFileInfo(filePath).fileName();
    return name.endsWith(QStringLiteral(".qml")) ? name.chopped(4) : name;
}

bool validUtf8(const QByteArray &bytes)
{
    const auto *data = reinterpret_cast<const unsigned char *>(bytes.constData());
    const qsizetype n = bytes.size();
    qsizetype i = 0;
    while (i < n) {
        const unsigned char c = data[i];
        if (c <= 0x7F) {
            ++i;
        } else if (c >= 0xC2 && c <= 0xDF) {
            if (i + 1 >= n || (data[i + 1] & 0xC0) != 0x80) {
                return false;
            }
            i += 2;
        } else if (c == 0xE0) {
            if (i + 2 >= n || data[i + 1] < 0xA0 || data[i + 1] > 0xBF
                || (data[i + 2] & 0xC0) != 0x80) {
                return false;
            }
            i += 3;
        } else if ((c >= 0xE1 && c <= 0xEC) || (c >= 0xEE && c <= 0xEF)) {
            if (i + 2 >= n || (data[i + 1] & 0xC0) != 0x80 || (data[i + 2] & 0xC0) != 0x80) {
                return false;
            }
            i += 3;
        } else if (c == 0xED) {
            if (i + 2 >= n || data[i + 1] < 0x80 || data[i + 1] > 0x9F
                || (data[i + 2] & 0xC0) != 0x80) {
                return false;
            }
            i += 3;
        } else if (c == 0xF0) {
            if (i + 3 >= n || data[i + 1] < 0x90 || data[i + 1] > 0xBF
                || (data[i + 2] & 0xC0) != 0x80 || (data[i + 3] & 0xC0) != 0x80) {
                return false;
            }
            i += 4;
        } else if (c >= 0xF1 && c <= 0xF3) {
            if (i + 3 >= n || (data[i + 1] & 0xC0) != 0x80 || (data[i + 2] & 0xC0) != 0x80
                || (data[i + 3] & 0xC0) != 0x80) {
                return false;
            }
            i += 4;
        } else if (c == 0xF4) {
            if (i + 3 >= n || data[i + 1] < 0x80 || data[i + 1] > 0x8F
                || (data[i + 2] & 0xC0) != 0x80 || (data[i + 3] & 0xC0) != 0x80) {
                return false;
            }
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

bool validateSourceBytes(const QByteArray &bytes, QString *error)
{
    if (bytes.size() > MaxBytes) {
        *error = QObject::tr("Effect source exceeds 256 KiB.");
        return false;
    }
    if (!validUtf8(bytes)) {
        *error = QObject::tr("Effect source must be valid UTF-8.");
        return false;
    }
    return true;
}

bool decodeBase64Source(const QString &encoded, QByteArray *bytes, QString *error)
{
    for (const QChar ch : encoded) {
        if (ch.unicode() > 0x7F) {
            *error = QObject::tr("Effect source must be valid base64.");
            return false;
        }
    }
    const auto decoded = QByteArray::fromBase64Encoding(
        encoded.toLatin1(), QByteArray::Base64Encoding | QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) {
        *error = QObject::tr("Effect source must be valid base64.");
        return false;
    }
    if (!validateSourceBytes(*decoded, error)) {
        return false;
    }
    *bytes = *decoded;
    return true;
}

bool readSourceFile(const QString &path, QByteArray *bytes, QString *error)
{
    if (path.isEmpty()) {
        *error = QObject::tr("Effect file path must not be empty.");
        return false;
    }
    const QFileInfo info(path);
    if (info.isDir()) {
        *error = QObject::tr("Cannot read effect file: %1 is a directory.").arg(path);
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QObject::tr("Cannot read effect file %1: %2").arg(path, file.errorString());
        return false;
    }
    // Read one byte past the limit so oversized files fail without loading gigabytes into memory.
    const QByteArray data = file.read(MaxBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        *error = QObject::tr("Cannot read effect file %1: %2").arg(path, file.errorString());
        return false;
    }
    if (!validateSourceBytes(data, error)) {
        return false;
    }
    *bytes = data;
    return true;
}

bool writeExportFile(const QString &path, const QByteArray &bytes, bool replace, QString *error,
                     const std::function<void()> &beforePublish, bool *alreadyExists)
{
    if (alreadyExists) {
        *alreadyExists = false;
    }
    if (path.isEmpty() || path.endsWith('/')) {
        *error = QObject::tr("Invalid destination path: %1").arg(path);
        return false;
    }
    const QFileInfo info(path);
    const QString fileName = info.fileName();
    if (fileName.isEmpty() || fileName == "." || fileName == "..") {
        *error = QObject::tr("Invalid destination path: %1").arg(path);
        return false;
    }
    const QByteArray encodedDir = QFile::encodeName(info.absolutePath());
    ScopedFd dirfd(::open(encodedDir.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (dirfd.fd < 0) {
        *error = QObject::tr("Cannot write effect file %1: %2").arg(path, errnoText(errno));
        return false;
    }
    const QByteArray encodedFileName = QFile::encodeName(fileName);
    struct stat st {};
    if (::fstatat(dirfd.fd, encodedFileName.constData(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISDIR(st.st_mode)) {
            *error = QObject::tr("Cannot write effect file: %1 is a directory.").arg(path);
            return false;
        }
        if (!replace) {
            if (alreadyExists) {
                *alreadyExists = true;
            }
            *error = QObject::tr("File already exists: %1. Pass --replace to overwrite.").arg(path);
            return false;
        }
    } else if (errno != ENOENT) {
        *error = QObject::tr("Cannot write effect file %1: %2").arg(path, errnoText(errno));
        return false;
    }

    int err = 0;
    if (writeAtomicAt(dirfd.fd, encodedFileName, bytes, replace, beforePublish, &err)) {
        return true;
    }
    if (!replace && err == EEXIST) {
        if (alreadyExists) {
            *alreadyExists = true;
        }
        *error = QObject::tr("File already exists: %1. Pass --replace to overwrite.").arg(path);
    } else {
        *error = QObject::tr("Cannot write effect file %1: %2").arg(path, errnoText(err));
    }
    return false;
}

QString trustWarning()
{
    return QCoreApplication::translate(
        "Cli",
        "Warning: An effect is a program that runs with your user permissions. "
        "Only import effects from an author you trust.");
}

bool confirmImport(const QString &id, const QString &filePath, bool trust, bool json,
                   bool interactive, QTextStream &in, QTextStream &err)
{
    if (trust) {
        return true;
    }
    err << trustWarning() << Qt::endl;
    if (json) {
        err << QCoreApplication::translate(
                   "Cli", "Pass --trust when importing an effect with --json.")
            << Qt::endl;
        return false;
    }
    if (!interactive) {
        err << QCoreApplication::translate(
                   "Cli", "Pass --trust to import an effect without an interactive terminal.")
            << Qt::endl;
        return false;
    }
    err << QCoreApplication::translate("Cli", "Import effect '%1' from '%2'? [y/N] ")
               .arg(id, filePath)
        << Qt::flush;
    const QString line = in.readLine();
    if (line.isNull()) {
        err << Qt::endl
            << QCoreApplication::translate("Cli", "Import cancelled.") << Qt::endl;
        return false;
    }
    const QString answer = line.trimmed().toLower();
    if (answer == QStringLiteral("y") || answer == QStringLiteral("yes")) {
        return true;
    }
    err << QCoreApplication::translate("Cli", "Import cancelled.") << Qt::endl;
    return false;
}

int openUserDirectory(const QString &directory, bool *missing, QString *error)
{
    *missing = false;
    const QString clean = normalizeDirectory(directory);
    const QByteArray encoded = QFile::encodeName(clean);
    const int fd = ::open(encoded.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        return fd;
    }
    const int err = errno;
    if (err == ENOENT) {
        *missing = true;
        return -1;
    }
    if (err == ELOOP) {
        *error = QObject::tr("User effects directory must not be a symbolic link.");
    } else if (err == ENOTDIR) {
        *error = QObject::tr("User effects path is not a directory.");
    } else {
        *error = QObject::tr("Cannot access user effects directory: %1").arg(errnoText(err));
    }
    return -1;
}

bool checkUserEffectWritable(const QString &directory, const QString &id, bool replace,
                             QString *code, QString *error)
{
    const QString cleanDir = normalizeDirectory(directory);
    if (!checkDirectoryNotSymlink(cleanDir, code, error)) {
        return false;
    }
    bool missing = false;
    QString openError;
    ScopedFd dirfd(openUserDirectory(cleanDir, &missing, &openError));
    if (missing) {
        return true;
    }
    if (dirfd.fd < 0) {
        *code = QStringLiteral("effect_io_error");
        *error = openError;
        return false;
    }
    const QByteArray fileName = QFile::encodeName(id + QStringLiteral(".qml"));
    return checkTargetWritableAt(dirfd.fd, fileName, id, replace, code, error);
}

bool writeUserEffect(const QString &directory, const QString &id, const QByteArray &bytes,
                     bool replace, QString *code, QString *error,
                     const std::function<void()> &beforePublish)
{
    const QString cleanDir = normalizeDirectory(directory);
    if (!checkDirectoryNotSymlink(cleanDir, code, error)) {
        return false;
    }
    if (!QDir().mkpath(cleanDir)) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Cannot create user effects directory.");
        return false;
    }
    bool missing = false;
    QString openError;
    ScopedFd dirfd(openUserDirectory(cleanDir, &missing, &openError));
    if (dirfd.fd < 0) {
        *code = QStringLiteral("effect_io_error");
        *error = missing ? QObject::tr("Cannot create user effects directory.") : openError;
        return false;
    }
    const QByteArray fileName = QFile::encodeName(id + QStringLiteral(".qml"));
    if (!checkTargetWritableAt(dirfd.fd, fileName, id, replace, code, error)) {
        return false;
    }
    int err = 0;
    if (writeAtomicAt(dirfd.fd, fileName, bytes, replace, beforePublish, &err)) {
        return true;
    }
    if (!replace && err == EEXIST) {
        struct stat raced {};
        if (::fstatat(dirfd.fd, fileName.constData(), &raced, AT_SYMLINK_NOFOLLOW) == 0) {
            if (S_ISLNK(raced.st_mode)) {
                *code = QStringLiteral("effect_io_error");
                *error = QObject::tr("Refusing to overwrite symbolic link: %1").arg(id);
                return false;
            }
            if (!S_ISREG(raced.st_mode)) {
                *code = QStringLiteral("effect_io_error");
                *error = QObject::tr("Refusing to overwrite non-regular file: %1").arg(id);
                return false;
            }
        }
        *code = QStringLiteral("effect_exists");
        *error = QObject::tr("Effect already exists: %1. Pass --replace to overwrite.").arg(id);
        return false;
    }
    *code = QStringLiteral("effect_io_error");
    *error = QObject::tr("Cannot save effect file: %1").arg(errnoText(err));
    return false;
}

bool checkUserEffectDeletable(const QString &directory, const QString &id, bool *notFound,
                              QString *code, QString *error)
{
    *notFound = false;
    const QString cleanDir = normalizeDirectory(directory);
    if (!checkDirectoryNotSymlink(cleanDir, code, error)) {
        return false;
    }
    bool missing = false;
    QString openError;
    ScopedFd dirfd(openUserDirectory(cleanDir, &missing, &openError));
    if (missing) {
        *notFound = true;
        return false;
    }
    if (dirfd.fd < 0) {
        *code = QStringLiteral("effect_io_error");
        *error = openError;
        return false;
    }
    const QByteArray fileName = QFile::encodeName(id + QStringLiteral(".qml"));
    struct stat st {};
    if (::fstatat(dirfd.fd, fileName.constData(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT) {
            *notFound = true;
            return false;
        }
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Cannot inspect effect file: %1").arg(errnoText(errno));
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Refusing to delete symbolic link: %1").arg(id);
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Refusing to delete non-regular file: %1").arg(id);
        return false;
    }
    return true;
}

bool deleteUserEffect(const QString &directory, const QString &id, bool *notFound,
                      QString *code, QString *error)
{
    *notFound = false;
    const QString cleanDir = normalizeDirectory(directory);
    if (!checkDirectoryNotSymlink(cleanDir, code, error)) {
        return false;
    }
    bool missing = false;
    QString openError;
    ScopedFd dirfd(openUserDirectory(cleanDir, &missing, &openError));
    if (missing) {
        *notFound = true;
        return false;
    }
    if (dirfd.fd < 0) {
        *code = QStringLiteral("effect_io_error");
        *error = openError;
        return false;
    }
    const QByteArray fileName = QFile::encodeName(id + QStringLiteral(".qml"));
    struct stat st {};
    if (::fstatat(dirfd.fd, fileName.constData(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT) {
            *notFound = true;
            return false;
        }
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Cannot inspect effect file: %1").arg(errnoText(errno));
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Refusing to delete symbolic link: %1").arg(id);
        return false;
    }
    if (!S_ISREG(st.st_mode)) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Refusing to delete non-regular file: %1").arg(id);
        return false;
    }
    if (::unlinkat(dirfd.fd, fileName.constData(), 0) != 0) {
        *code = QStringLiteral("effect_io_error");
        *error = QObject::tr("Cannot delete effect file: %1").arg(errnoText(errno));
        return false;
    }
    return true;
}

} // namespace EffectFiles
