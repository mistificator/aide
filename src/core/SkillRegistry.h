// src/core/SkillRegistry.h
#pragma once
#include <QObject>
#include <QVector>
#include <QStringList>
#include <QTimer>

class QFileSystemWatcher;

enum class SkillScope {
    User,
    Project
};

struct SkillDefinition {
    QString name;
    QString description;
    QString instructions;
    QString filePath;
    SkillScope scope = SkillScope::User;

    bool operator==(const SkillDefinition& other) const {
        return name == other.name &&
               description == other.description &&
               instructions == other.instructions &&
               filePath == other.filePath &&
               scope == other.scope;
    }
    bool operator!=(const SkillDefinition& other) const { return !(*this == other); }
};

class SkillRegistry : public QObject {
    Q_OBJECT
public:
    explicit SkillRegistry(QObject* parent = nullptr);

    void setProjectRootPath(const QString& rootPath);
    const QVector<SkillDefinition>& skills() const { return m_skills; }
    QString buildContext(const QStringList& selectedSkillNames) const;
    QStringList missingSkillNames(const QStringList& selectedSkillNames) const;
    static QStringList missingSkillNames(const QVector<SkillDefinition>& availableSkills,
                                         const QStringList& selectedSkillNames);
    static QString formatMissingSkillsWarning(const QStringList& missingSkills);

public slots:
    void refresh();

signals:
    void skillsChanged();

private:
    void onWatchedDirectoryChanged(const QString& path);
    void scanSkillsRoot(const QString& rootPath,
                        SkillScope scope,
                        QMap<QString, SkillDefinition>& outByKey) const;
    void rebuildWatchPaths();

    QString m_projectRootPath;
    QVector<SkillDefinition> m_skills;
    QFileSystemWatcher* m_watcher = nullptr;
    QTimer m_refreshTimer;
    bool m_refreshing = false;
};
