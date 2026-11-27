// src/core/SkillRegistry.cpp
#include "SkillRegistry.h"
#include "ConfigManager.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QMap>

namespace {
QString unquote(QString value) {
    value = value.trimmed();
    if (value.size() >= 2 &&
        ((value.startsWith('"') && value.endsWith('"')) ||
         (value.startsWith('\'') && value.endsWith('\'')))) {
        value = value.mid(1, value.size() - 2).trimmed();
    }
    return value;
}

bool loadSkill(const QString& skillFilePath,
               const QString& expectedName,
               SkillScope scope,
               SkillDefinition* outSkill) {
    QFile file(skillFilePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return false;

    QString text = QString::fromUtf8(file.readAll());
    text.replace("\r\n", "\n");
    text.replace('\r', '\n');
    if (!text.isEmpty() && text.at(0) == QChar::ByteOrderMark) text.remove(0, 1);
    const QStringList lines = text.split('\n');
    if (lines.isEmpty() || lines.first().trimmed() != "---") return false;

    int frontmatterEnd = -1;
    QString name;
    QString description;
    for (int i = 1; i < lines.size(); ++i) {
        const QString line = lines[i].trimmed();
        if (line == "---") {
            frontmatterEnd = i;
            break;
        }
        if (line.startsWith("name:")) {
            name = unquote(lines[i].mid(lines[i].indexOf(':') + 1));
        } else if (line.startsWith("description:")) {
            description = unquote(lines[i].mid(lines[i].indexOf(':') + 1));
        }
    }

    const QString instructions = frontmatterEnd >= 0
                                     ? lines.mid(frontmatterEnd + 1).join('\n').trimmed()
                                     : QString();
    if (frontmatterEnd < 0 || name.isEmpty() || description.isEmpty() ||
        name != expectedName || instructions.isEmpty()) {
        return false;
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
}

SkillRegistry::SkillRegistry(QObject* parent)
    : QObject(parent),
      m_watcher(new QFileSystemWatcher(this)) {
    m_refreshTimer.setSingleShot(true);
    m_refreshTimer.setInterval(250);
    connect(&m_refreshTimer, &QTimer::timeout, this, &SkillRegistry::refresh);
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString&) {
        if (!m_refreshing) m_refreshTimer.start();
    });
    connect(m_watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString&) {
        if (!m_refreshing) m_refreshTimer.start();
    });
    refresh();
}

void SkillRegistry::setProjectRootPath(const QString& rootPath) {
    const QString cleanRoot = rootPath.trimmed().isEmpty()
                                  ? QString()
                                  : QDir::cleanPath(QFileInfo(rootPath).absoluteFilePath());
    if (m_projectRootPath == cleanRoot) return;
    m_projectRootPath = cleanRoot;
    refresh();
}

void SkillRegistry::scanSkillsRoot(const QString& rootPath, SkillScope scope) {
    QDir rootDir(rootPath);
    if (!rootDir.exists()) return;

    QMap<QString, SkillDefinition> loaded;
    for (const SkillDefinition& skill : m_skills) loaded.insert(skill.name, skill);

    const QFileInfoList skillDirs = rootDir.entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden,
        QDir::Name | QDir::IgnoreCase);
    for (const QFileInfo& dirInfo : skillDirs) {
        if (dirInfo.isSymLink()) continue;
        const QString skillPath = QDir(dirInfo.absoluteFilePath()).filePath("SKILL.md");
        const QFileInfo skillInfo(skillPath);
        if (!skillInfo.exists() || !skillInfo.isFile() || skillInfo.isSymLink()) continue;

        SkillDefinition skill;
        if (loadSkill(skillPath, dirInfo.fileName(), scope, &skill)) {
            loaded.insert(skill.name, skill);
        }
    }

    m_skills.clear();
    for (auto it = loaded.constBegin(); it != loaded.constEnd(); ++it) {
        m_skills.append(it.value());
    }
}

void SkillRegistry::refresh() {
    if (m_refreshing) return;
    m_refreshing = true;
    m_skills.clear();
    scanSkillsRoot(ConfigManager::instance().configDirPath() + "/skills", SkillScope::User);
    if (!m_projectRootPath.isEmpty()) {
        scanSkillsRoot(QDir(m_projectRootPath).filePath(".agents/skills"), SkillScope::Project);
    }
    rebuildWatchPaths();
    m_refreshing = false;
    emit skillsChanged();
}

void SkillRegistry::rebuildWatchPaths() {
    const QStringList oldDirectories = m_watcher->directories();
    const QStringList oldFiles = m_watcher->files();
    if (!oldDirectories.isEmpty()) m_watcher->removePaths(oldDirectories);
    if (!oldFiles.isEmpty()) m_watcher->removePaths(oldFiles);

    QStringList directories;
    const QString configDir = ConfigManager::instance().configDirPath();
    if (QDir(configDir).exists()) directories.append(configDir);
    const QString userSkillsDir = QDir(configDir).filePath("skills");
    if (QDir(userSkillsDir).exists()) directories.append(userSkillsDir);

    if (!m_projectRootPath.isEmpty()) {
        directories.append(m_projectRootPath);
        const QString agentsDir = QDir(m_projectRootPath).filePath(".agents");
        if (QDir(agentsDir).exists()) directories.append(agentsDir);
        const QString projectSkillsDir = QDir(agentsDir).filePath("skills");
        if (QDir(projectSkillsDir).exists()) directories.append(projectSkillsDir);
    }

    for (const SkillDefinition& skill : m_skills) {
        const QFileInfo info(skill.filePath);
        if (QDir(info.absolutePath()).exists()) directories.append(info.absolutePath());
        if (info.exists()) m_watcher->addPath(info.absoluteFilePath());
    }

    directories.removeDuplicates();
    if (!directories.isEmpty()) m_watcher->addPaths(directories);
}

QString SkillRegistry::buildContext(const QStringList& selectedSkillNames) const {
    QStringList sections;
    for (const QString& selectedName : selectedSkillNames) {
        for (const SkillDefinition& skill : m_skills) {
            if (skill.name != selectedName) continue;
            const QString scope = skill.scope == SkillScope::Project ? "Project" : "User";
            sections.append(QString("=== ACTIVE %1 SKILL: %2 ===\nDescription: %3\n\n%4")
                                .arg(scope.toUpper(), skill.name, skill.description, skill.instructions));
            break;
        }
    }
    return sections.join("\n\n");
}
