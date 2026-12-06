// src/core/SkillRegistry.cpp
#include "SkillRegistry.h"
#include "ConfigManager.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QLoggingCategory>
#include <QMap>
#include <QSet>
#include <algorithm>

namespace {
Q_LOGGING_CATEGORY(lcSkillRegistry, "aide.skills", QtWarningMsg)

constexpr qint64 kMaxSkillFileBytes = 64 * 1024;
constexpr int kMaxSingleSkillChars = 8000;
constexpr int kMaxTotalSkillsChars = 16000;

QString unquote(QString value) {
    value = value.trimmed();
    if (value.size() >= 2 &&
        ((value.startsWith('"') && value.endsWith('"')) ||
         (value.startsWith('\'') && value.endsWith('\'')))) {
        value = value.mid(1, value.size() - 2).trimmed();
    }
    return value;
}

bool isBlockScalarIndicator(const QString& value) {
    const QString v = value.trimmed();
    return v == QStringLiteral("|") || v == QStringLiteral("|-") || v == QStringLiteral("|+") ||
           v == QStringLiteral(">") || v == QStringLiteral(">-") || v == QStringLiteral(">+");
}

QString normalizeDirKey(const QString& path) {
    QString clean = QDir::cleanPath(path);
    clean.replace('\\', '/');
    return clean;
}

bool loadSkill(const QString& skillFilePath,
               const QString& expectedName,
               SkillScope scope,
               SkillDefinition* outSkill) {
    QFile file(skillFilePath);
    if (!file.open(QIODevice::ReadOnly)) return false;

    QByteArray raw = file.read(kMaxSkillFileBytes + 1);
    const bool byteTruncated = raw.size() > kMaxSkillFileBytes;
    if (byteTruncated) raw.truncate(kMaxSkillFileBytes);
    if (raw.left(4096).contains('\0')) {
        qCDebug(lcSkillRegistry) << "Skipping binary SKILL.md:" << skillFilePath;
        return false;
    }

    raw.replace("\r\n", "\n");
    raw.replace('\r', '\n');
    QString text = QString::fromUtf8(raw);
    if (!text.isEmpty() && text.at(0) == QChar::ByteOrderMark) text.remove(0, 1);

    const QStringList lines = text.split('\n');
    if (lines.isEmpty() || lines.first().trimmed() != QStringLiteral("---")) {
        qCDebug(lcSkillRegistry) << "Missing YAML frontmatter in" << skillFilePath;
        return false;
    }

    int frontmatterEnd = -1;
    QString name;
    QString description;
    for (int i = 1; i < lines.size(); ++i) {
        const QString trimmed = lines[i].trimmed();
        if (trimmed == QStringLiteral("---")) {
            frontmatterEnd = i;
            break;
        }
        if (trimmed.startsWith(QStringLiteral("name:"), Qt::CaseInsensitive)) {
            name = unquote(lines[i].mid(lines[i].indexOf(':') + 1));
        } else if (trimmed.startsWith(QStringLiteral("description:"), Qt::CaseInsensitive)) {
            const QString rawVal = lines[i].mid(lines[i].indexOf(':') + 1).trimmed();
            if (isBlockScalarIndicator(rawVal)) {
                QStringList descLines;
                while (i + 1 < lines.size()) {
                    const QString& nextLine = lines[i + 1];
                    const QString nextTrimmed = nextLine.trimmed();
                    if (nextTrimmed == QStringLiteral("---")) break;
                    if (!nextTrimmed.isEmpty() && !nextLine.at(0).isSpace()) break;
                    ++i;
                    if (!nextTrimmed.isEmpty()) descLines.append(nextTrimmed);
                }
                description = descLines.join(rawVal.startsWith('>') ? QStringLiteral(" ") : QStringLiteral("\n")).trimmed();
            } else {
                description = unquote(rawVal);
            }
        }
    }

    QString instructions = frontmatterEnd >= 0
                               ? lines.mid(frontmatterEnd + 1).join('\n').trimmed()
                               : QString();
    if (frontmatterEnd < 0 || name.isEmpty() || description.isEmpty() ||
        name.compare(expectedName, Qt::CaseInsensitive) != 0 || instructions.isEmpty()) {
        qCDebug(lcSkillRegistry) << "Invalid SKILL.md metadata or folder/name mismatch in" << skillFilePath;
        return false;
    }

    if (instructions.size() > kMaxSingleSkillChars) {
        instructions = instructions.left(kMaxSingleSkillChars) +
                       QStringLiteral("\n... [skill instructions truncated by %1 characters to preserve context budget]")
                           .arg(instructions.size() - kMaxSingleSkillChars);
    } else if (byteTruncated) {
        instructions += QStringLiteral("\n... [skill file truncated at 64 KiB to preserve context budget]");
    }

    if (outSkill) {
        outSkill->name = name;
        outSkill->description = description;
        outSkill->instructions = instructions;
        outSkill->filePath = QDir::cleanPath(skillFilePath);
        outSkill->scope = scope;
    }
    return true;
}
} // namespace

SkillRegistry::SkillRegistry(QObject* parent)
    : QObject(parent),
    m_watcher(new QFileSystemWatcher(this)) {
    m_refreshTimer.setSingleShot(true);
    m_refreshTimer.setInterval(250);
    connect(&m_refreshTimer, &QTimer::timeout, this, &SkillRegistry::refresh);
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, &SkillRegistry::onWatchedDirectoryChanged);
    connect(m_watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString&) {
        if (!m_refreshing) m_refreshTimer.start();
    });
    refresh();
}

void SkillRegistry::onWatchedDirectoryChanged(const QString& path) {
    if (m_refreshing) return;

    const QString changed = normalizeDirKey(path);
    const QString configDir = normalizeDirKey(ConfigManager::instance().configDirPath());
    const QString userSkillsDir = normalizeDirKey(QDir(configDir).filePath(QStringLiteral("skills")));

    // Если следили за родительским ~/.aide (пока skills/ не существовала),
    // игнорируем записи config.json и реагируем только на появление папки skills/
    if (changed.compare(configDir, Qt::CaseInsensitive) == 0) {
        if (!QDir(userSkillsDir).exists()) return;
    }

    if (!m_projectRootPath.isEmpty()) {
        const QString projRoot = normalizeDirKey(m_projectRootPath);
        const QString agentsDir = normalizeDirKey(QDir(projRoot).filePath(QStringLiteral(".agents")));
        const QString projSkillsDir = normalizeDirKey(QDir(agentsDir).filePath(QStringLiteral("skills")));

        // Аналогично: игнорируем записи <project>.aide в корне проекта, пока не появится .agents/
        if (changed.compare(projRoot, Qt::CaseInsensitive) == 0) {
            if (!QDir(agentsDir).exists()) return;
        } else if (changed.compare(agentsDir, Qt::CaseInsensitive) == 0) {
            if (!QDir(projSkillsDir).exists()) return;
        }
    }

    m_refreshTimer.start();
}

void SkillRegistry::setProjectRootPath(const QString& rootPath) {
    const QString cleanRoot = rootPath.trimmed().isEmpty()
    ? QString()
    : QDir::cleanPath(QFileInfo(rootPath).absoluteFilePath());
    if (m_projectRootPath == cleanRoot) return;
    m_projectRootPath = cleanRoot;
    refresh();
}

void SkillRegistry::scanSkillsRoot(const QString& rootPath,
                                   SkillScope scope,
                                   QMap<QString, SkillDefinition>& outByKey) const {
    QDir rootDir(rootPath);
    if (!rootDir.exists()) return;

    const QFileInfoList skillDirs = rootDir.entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden,
        QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo& dirInfo : skillDirs) {
        if (dirInfo.isSymLink()) continue;
        const QString skillPath = QDir(dirInfo.absoluteFilePath()).filePath(QStringLiteral("SKILL.md"));
        const QFileInfo skillInfo(skillPath);
        if (!skillInfo.exists() || !skillInfo.isFile() || skillInfo.isSymLink()) continue;

        SkillDefinition skill;
        if (loadSkill(skillPath, dirInfo.fileName(), scope, &skill)) {
            outByKey.insert(skill.name.toLower(), skill);
        }
    }
}

void SkillRegistry::refresh() {
    if (m_refreshing) return;
    m_refreshing = true;

    QMap<QString, SkillDefinition> loadedByKey;
    scanSkillsRoot(ConfigManager::instance().configDirPath() + QStringLiteral("/skills"),
                   SkillScope::User, loadedByKey);
    if (!m_projectRootPath.isEmpty()) {
        scanSkillsRoot(QDir(m_projectRootPath).filePath(QStringLiteral(".agents/skills")),
                       SkillScope::Project, loadedByKey);
    }

    QVector<SkillDefinition> nextSkills;
    nextSkills.reserve(loadedByKey.size());
    for (auto it = loadedByKey.constBegin(); it != loadedByKey.constEnd(); ++it) {
        nextSkills.append(it.value());
    }
    std::sort(nextSkills.begin(), nextSkills.end(), [](const SkillDefinition& a, const SkillDefinition& b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });

    const bool changed = (nextSkills != m_skills);
    if (changed) {
        m_skills = std::move(nextSkills);
    }

    rebuildWatchPaths();
    m_refreshing = false;

    if (changed) {
        emit skillsChanged();
    }
}

void SkillRegistry::rebuildWatchPaths() {
    QStringList desiredDirs;
    QStringList desiredFiles;

    const QString configDir = ConfigManager::instance().configDirPath();
    const QString userSkillsDir = QDir(configDir).filePath(QStringLiteral("skills"));
    if (QDir(userSkillsDir).exists()) {
        desiredDirs.append(QDir::cleanPath(userSkillsDir));
    } else if (QDir(configDir).exists()) {
        desiredDirs.append(QDir::cleanPath(configDir));
    }

    if (!m_projectRootPath.isEmpty()) {
        const QString agentsDir = QDir(m_projectRootPath).filePath(QStringLiteral(".agents"));
        const QString projectSkillsDir = QDir(agentsDir).filePath(QStringLiteral("skills"));
        if (QDir(projectSkillsDir).exists()) {
            desiredDirs.append(QDir::cleanPath(projectSkillsDir));
        } else if (QDir(agentsDir).exists()) {
            desiredDirs.append(QDir::cleanPath(agentsDir));
        } else if (QDir(m_projectRootPath).exists()) {
            desiredDirs.append(QDir::cleanPath(m_projectRootPath));
        }
    }

    for (const SkillDefinition& skill : m_skills) {
        const QFileInfo info(skill.filePath);
        if (QDir(info.absolutePath()).exists()) desiredDirs.append(QDir::cleanPath(info.absolutePath()));
        if (info.exists()) desiredFiles.append(QDir::cleanPath(info.absoluteFilePath()));
    }

    desiredDirs.removeDuplicates();
    desiredFiles.removeDuplicates();
    desiredDirs.sort();
    desiredFiles.sort();

    QStringList currentDirs = m_watcher->directories();
    QStringList currentFiles = m_watcher->files();
    currentDirs.sort();
    currentFiles.sort();

    if (currentDirs != desiredDirs) {
        if (!currentDirs.isEmpty()) m_watcher->removePaths(currentDirs);
        if (!desiredDirs.isEmpty()) m_watcher->addPaths(desiredDirs);
    }
    if (currentFiles != desiredFiles) {
        if (!currentFiles.isEmpty()) m_watcher->removePaths(currentFiles);
        if (!desiredFiles.isEmpty()) m_watcher->addPaths(desiredFiles);
    }
}

QStringList SkillRegistry::missingSkillNames(const QVector<SkillDefinition>& availableSkills,
                                             const QStringList& selectedSkillNames) {
    QSet<QString> availableKeys;
    availableKeys.reserve(availableSkills.size());
    for (const SkillDefinition& skill : availableSkills) {
        const QString key = skill.name.trimmed().toLower();
        if (!key.isEmpty()) availableKeys.insert(key);
    }

    QStringList missing;
    QSet<QString> seenMissing;
    for (const QString& rawName : selectedSkillNames) {
        const QString clean = rawName.trimmed();
        const QString key = clean.toLower();
        if (key.isEmpty() || availableKeys.contains(key) || seenMissing.contains(key)) {
            continue;
        }
        seenMissing.insert(key);
        missing.append(clean);
    }
    return missing;
}

QStringList SkillRegistry::missingSkillNames(const QStringList& selectedSkillNames) const {
    return missingSkillNames(m_skills, selectedSkillNames);
}

QString SkillRegistry::formatMissingSkillsWarning(const QStringList& missingSkills) {
    if (missingSkills.isEmpty()) return {};
    return QStringLiteral("Warning: saved skill(s) not found in current user/project skills: %1 (skipped).")
        .arg(missingSkills.join(QStringLiteral(", ")));
}

QString SkillRegistry::buildContext(const QStringList& selectedSkillNames) const {
    QStringList sections;
    QSet<QString> includedKeys;
    int totalChars = 0;

    for (const QString& selectedName : selectedSkillNames) {
        const QString key = selectedName.trimmed().toLower();
        if (key.isEmpty() || includedKeys.contains(key)) continue;

        for (const SkillDefinition& skill : m_skills) {
            if (skill.name.compare(selectedName.trimmed(), Qt::CaseInsensitive) != 0) continue;
            includedKeys.insert(key);

            const QString scope = skill.scope == SkillScope::Project ? QStringLiteral("PROJECT") : QStringLiteral("USER");
            QString body = skill.instructions;
            const int remaining = kMaxTotalSkillsChars - totalChars;
            if (remaining <= 200) {
                sections.append(QStringLiteral("=== ACTIVE %1 SKILL: %2 ===\nDescription: %3\n[Omitted to preserve context budget]")
                                    .arg(scope, skill.name, skill.description));
                break;
            }
            if (body.size() > remaining) {
                body = body.left(remaining) +
                       QStringLiteral("\n... [skill truncated to preserve total skills context budget]");
            }
            const QString section = QStringLiteral("=== ACTIVE %1 SKILL: %2 ===\nDescription: %3\n\n%4")
                                        .arg(scope, skill.name, skill.description, body);
            sections.append(section);
            totalChars += section.size();
            break;
        }
    }
    return sections.join(QStringLiteral("\n\n"));
}
