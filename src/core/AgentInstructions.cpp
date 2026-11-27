// src/core/AgentInstructions.cpp
#include "AgentInstructions.h"
#include "ConfigManager.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

namespace {
QString normalizedPath(const QString& path) {
    QString clean = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    clean.replace('\\', '/');
    return clean;
}

bool isInsideRoot(const QString& path, const QString& root) {
    const QString cleanPath = normalizedPath(path);
    const QString cleanRoot = normalizedPath(root);
    return cleanPath.compare(cleanRoot, Qt::CaseInsensitive) == 0 ||
           cleanPath.startsWith(cleanRoot + '/', Qt::CaseInsensitive);
}

QString readInstructions(const QString& filePath, const QString& label) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    const QString text = QString::fromUtf8(file.readAll()).trimmed();
    if (text.isEmpty()) return {};
    return QString("=== %1 ===\n%2").arg(label, text);
}
}

QString AgentInstructions::globalFilePath() {
    return ConfigManager::instance().configDirPath() + "/AGENTS.md";
}

QString AgentInstructions::buildContext(const QString& projectRootPath, const QString& targetPath) {
    QStringList sections;

    const QString globalText = readInstructions(globalFilePath(), "USER AGENTS.md (~/.aide/AGENTS.md)");
    if (!globalText.isEmpty()) sections.append(globalText);

    if (projectRootPath.trimmed().isEmpty()) return sections.join("\n\n");

    const QString rootPath = normalizedPath(projectRootPath);
    QString targetDirPath = rootPath;
    bool includeProjectFiles = true;

    if (!targetPath.trimmed().isEmpty()) {
        QFileInfo targetInfo(targetPath);
        const QString absoluteTarget = targetInfo.isAbsolute()
                                           ? normalizedPath(targetPath)
                                           : normalizedPath(QDir(rootPath).filePath(targetPath));
        if (!isInsideRoot(absoluteTarget, rootPath)) {
            includeProjectFiles = false;
        } else {
            targetDirPath = targetInfo.exists() && targetInfo.isDir()
                                ? absoluteTarget
                                : normalizedPath(QFileInfo(absoluteTarget).absolutePath());
        }
    }

    if (!includeProjectFiles) return sections.join("\n\n");

    QStringList directories = {rootPath};
    const QString relativeDir = QDir(rootPath).relativeFilePath(targetDirPath);
    if (relativeDir != "." && !relativeDir.startsWith("..")) {
        QString currentPath = rootPath;
        const QStringList parts = relativeDir.split('/', Qt::SkipEmptyParts);
        for (const QString& part : parts) {
            currentPath = QDir(currentPath).filePath(part);
            directories.append(currentPath);
        }
    }

    const QDir rootDir(rootPath);
    for (const QString& directory : directories) {
        const QString filePath = QDir(directory).filePath("AGENTS.md");
        if (!QFileInfo::exists(filePath)) continue;
        QString relativePath = rootDir.relativeFilePath(filePath);
        relativePath.replace('\\', '/');
        const QString text = readInstructions(filePath, "PROJECT AGENTS.md (" + relativePath + ")");
        if (!text.isEmpty()) sections.append(text);
    }

    return sections.join("\n\n");
}
