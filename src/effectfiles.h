#pragma once

#include <QByteArray>
#include <QString>
#include <QTextStream>
#include <functional>

namespace EffectFiles {

inline constexpr qsizetype MaxBytes = 256 * 1024;
inline constexpr int MaxFileNameBytes = 255;
inline constexpr int MaxIdLength = MaxFileNameBytes - 4; // "<id>.qml" must fit in 255 bytes

bool validImportId(const QString &id);
bool validDeleteId(const QString &id);
QString deriveIdFromPath(const QString &filePath);

bool validUtf8(const QByteArray &bytes);
bool validateSourceBytes(const QByteArray &bytes, QString *error);
bool decodeBase64Source(const QString &encoded, QByteArray *bytes, QString *error);

bool readSourceFile(const QString &path, QByteArray *bytes, QString *error);
bool writeExportFile(const QString &path, const QByteArray &bytes, bool replace, QString *error,
                     const std::function<void()> &beforePublish = {},
                     bool *alreadyExists = nullptr);

QString trustWarning();
bool confirmImport(const QString &id, const QString &filePath, bool trust, bool json,
                   bool interactive, QTextStream &in, QTextStream &err);

// Opens an existing user effects directory without following a symlink at the final component.
// Sets *missing = true if the directory does not exist.
int openUserDirectory(const QString &directory, bool *missing, QString *error);

// Writes a validated effect into the pinned user effects directory atomically via a staged
// temporary file, refusing symlinks for the directory and target file and never overwriting without replace.
bool writeUserEffect(const QString &directory, const QString &id, const QByteArray &bytes,
                     bool replace, QString *code, QString *error,
                     const std::function<void()> &beforePublish = {});

// Checks whether the user directory and target file allow import before executing any QML.
bool checkUserEffectWritable(const QString &directory, const QString &id, bool replace,
                             QString *code, QString *error);

// Deletes a regular file directly inside the user effects directory without following symlinks.
// Sets *notFound = true if the file (or directory) does not exist.
bool deleteUserEffect(const QString &directory, const QString &id, bool *notFound,
                      QString *code, QString *error);

// Inspects whether a regular file exists for id in the user effects directory without following symlinks.
bool checkUserEffectDeletable(const QString &directory, const QString &id, bool *notFound,
                              QString *code, QString *error);

} // namespace EffectFiles
