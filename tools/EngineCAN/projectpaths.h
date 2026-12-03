#ifndef PROJECTPATHS_H
#define PROJECTPATHS_H

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QString>

inline QString engineCanDataDirectory()
{
    QDir directory(QCoreApplication::applicationDirPath());
    for (;;) {
        if (QFileInfo::exists(directory.filePath(QStringLiteral("EngineCAN.pro"))))
            return directory.canonicalPath();
        if (!directory.cdUp()) break;
    }
    return QDir(QCoreApplication::applicationDirPath()).canonicalPath();
}

inline bool engineCanOutputPath(const QString &path)
{
    if (path.isEmpty()) return false;
    const QString root = engineCanDataDirectory();
    const QString parent = QFileInfo(path).absoluteDir().canonicalPath();
    if (root.isEmpty() || parent.isEmpty()) return false;
#ifdef Q_OS_WIN
    constexpr Qt::CaseSensitivity sensitivity = Qt::CaseInsensitive;
#else
    constexpr Qt::CaseSensitivity sensitivity = Qt::CaseSensitive;
#endif
    if (parent.compare(root, sensitivity) != 0 &&
        !parent.startsWith(root + QLatin1Char('/'), sensitivity)) return false;
    const QFileInfo target(path);
    if (target.exists() && target.isSymLink()) {
        const QString resolved = target.canonicalFilePath();
        return resolved.startsWith(root + QLatin1Char('/'), sensitivity);
    }
    return true;
}

#endif
