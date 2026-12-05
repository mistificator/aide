// src/core/AgentInstructions.cpp
#include "AgentInstructions.h"
#include "ConfigManager.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStringList>

namespace {
constexpr qint64 kMaxInstructionFileBytes = 64 * 1024;
constexpr int kMaxSingleInstructionChars = 8000;
constexpr int kMaxTotalInstructionChars = 16000;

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

QString clipInstructionText(const QString& text, int maxChars) {
    if (maxChars <= 0 || text.size() <= maxChars) return text;
    return text.left(maxChars) +
           QStringLiteral("\n... [AGENTS.md truncated by %1 characters to preserve context budget]")
               .arg(text.size() - maxChars);
}

QString readInstructions(const QString& filePath,
                         const QString& label,
                         const QString& canonicalRootGuard,
                         int maxChars,
                         QSet<QString>& seenCanonicalPaths) {
    if (maxChars <= 0) return {};

    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile() || info.isSymLink()) return {};

    const QString canonical = info.canonicalFilePath();
    if (!canonicalRootGuard.isEmpty() && !canonical.isEmpty() &&
        !isInsideRoot(canonical, canonicalRootGuard)) {
        return {};
    }

    const QString dedupKey = (canonical.isEmpty() ? normalizedPath(filePath) : normalizedPath(canonical)).toLower();
    if (seenCanonicalPaths.contains(dedupKey)) return {};

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QByteArray raw = file.read(kMaxInstructionFileBytes + 1);
    const bool byteTruncated = raw.size() > kMaxInstructionFileBytes;
    if (byteTruncated) raw.truncate(kMaxInstructionFileBytes);
    if (raw.left(4096).contains('\0')) return {};

    raw.replace("\r\n", "\n");
    raw.replace('\r', '\n');
    QString text = QString::fromUtf8(raw);
    if (!text.isEmpty() && text.at(0) == QChar::ByteOrderMark) text.remove(0, 1);
    text = text.trimmed();
    if (text.isEmpty()) return {};

    seenCanonicalPaths.insert(dedupKey);
    text = clipInstructionText(text, maxChars);
    if (byteTruncated && !text.contains(QStringLiteral("AGENTS.md truncated"))) {
        text += QStringLiteral("\n... [AGENTS.md truncated at 64 KiB to preserve context budget]");
    }
    return QStringLiteral("=== %1 ===\n%2").arg(label, text);
}
} // namespace

QString AgentInstructions::globalFilePath() {
    return ConfigManager::instance().configDirPath() + QStringLiteral("/AGENTS.md");
}

QString AgentInstructions::buildContext(const QString& projectRootPath, const QString& targetPath) {
    QStringList sections;
    QSet<QString> seenPaths;
    int remainingChars = kMaxTotalInstructionChars;

    auto appendSection = [&](const QString& section) {
        if (section.isEmpty()) return;
        sections.append(section);
        remainingChars = qMax(0, remainingChars - section.size());
    };

    appendSection(readInstructions(globalFilePath(),
                                   QStringLiteral("USER AGENTS.md (~/.aide/AGENTS.md)"),
                                   QString(),
                                   qMin(kMaxSingleInstructionChars, remainingChars),
                                   seenPaths));

    if (projectRootPath.trimmed().isEmpty() || remainingChars <= 0) {
        return sections.join(QStringLiteral("\n\n"));
    }

    const QString rootPath = normalizedPath(projectRootPath);
    const QString canonicalRoot = QFileInfo(rootPath).canonicalFilePath();
    QString targetDirPath = rootPath;
    bool includeProjectFiles = true;

    const QString trimmedTarget = targetPath.trimmed();
    if (!trimmedTarget.isEmpty()) {
        const QString absoluteTarget = QDir::isAbsolutePath(trimmedTarget)
        ? normalizedPath(trimmedTarget)
        : normalizedPath(QDir(rootPath).filePath(trimmedTarget));
        if (!isInsideRoot(absoluteTarget, rootPath)) {
            includeProjectFiles = false;
        } else {
            const QFileInfo absTargetInfo(absoluteTarget);
            targetDirPath = (absTargetInfo.exists() && absTargetInfo.isDir())
                                ? absoluteTarget
                                : normalizedPath(absTargetInfo.absolutePath());
        }
    }

    if (!includeProjectFiles) return sections.join(QStringLiteral("\n\n"));

    QStringList directories = {rootPath};
    QString relativeDir = QDir(rootPath).relativeFilePath(targetDirPath);
    relativeDir.replace('\\', '/');
    if (relativeDir != QStringLiteral(".") && !relativeDir.startsWith(QStringLiteral(".."))) {
        QString currentPath = rootPath;
        const QStringList parts = relativeDir.split('/', Qt::SkipEmptyParts);
        for (const QString& part : parts) {
            currentPath = QDir(currentPath).filePath(part);
            directories.append(currentPath);
        }
    }

    const QDir rootDir(rootPath);
    for (const QString& directory : directories) {
        if (remainingChars < 200) break;
        const QString filePath = QDir(directory).filePath(QStringLiteral("AGENTS.md"));
        if (!QFileInfo::exists(filePath)) continue;
        QString relativePath = rootDir.relativeFilePath(filePath);
        relativePath.replace('\\', '/');
        appendSection(readInstructions(filePath,
                                       QStringLiteral("PROJECT AGENTS.md (%1)").arg(relativePath),
                                       canonicalRoot,
                                       qMin(kMaxSingleInstructionChars, remainingChars),
                                       seenPaths));
    }

    return sections.join(QStringLiteral("\n\n"));
}
