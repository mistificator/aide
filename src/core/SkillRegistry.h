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
};

class SkillRegistry : public QObject {
    Q_OBJECT
public:
    explicit SkillRegistry(QObject* parent = nullptr);

    void setProjectRootPath(const QString& rootPath);
    const QVector<SkillDefinition>& skills() const { return m_skills; }
    QString buildContext(const QStringList& selectedSkillNames) const;

public slots:
    void refresh();

signals:
    void skillsChanged();

private:
    void scanSkillsRoot(const QString& rootPath, SkillScope scope);
    void rebuildWatchPaths();

    QString m_projectRootPath;
    QVector<SkillDefinition> m_skills;
    QFileSystemWatcher* m_watcher = nullptr;
    QTimer m_refreshTimer;
    bool m_refreshing = false;
};
