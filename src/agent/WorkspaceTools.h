// src/agent/WorkspaceTools.h
#pragma once
#include <QObject>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QStringList>

class ProjectManager;
class EditorTabWidget;

struct WorkspaceToolResult {
    bool success = false;
    bool cancelled = false;
    QString content;
    QJsonObject data;
};

struct WorkspaceAccessPolicy {
    QString scope;
    bool readOnly = true;
    int maxChangedFiles = 0;
};

class WorkspaceTools : public QObject {
    Q_OBJECT
public:
    WorkspaceTools(ProjectManager* projectManager, EditorTabWidget* tabs, QObject* parent = nullptr);

    void setAccessPolicy(const WorkspaceAccessPolicy& policy, const QStringList& alreadyChangedFiles = {});
    void execute(const QString& requestId, const QString& name, const QJsonObject& arguments);
    static QStringList names();

signals:
    void toolFinished(const QString& requestId, const WorkspaceToolResult& result);

private:
    QString resolveExistingFile(const QString& path, QString* error = nullptr) const;
    QString searchScope(const QJsonObject& arguments, QString* error = nullptr) const;
    bool isPathInScope(const QString& relativePath) const;
    QString currentText(const QString& absolutePath, QString* error = nullptr) const;
    WorkspaceToolResult searchFiles(const QJsonObject& arguments) const;
    WorkspaceToolResult readFile(const QJsonObject& arguments);
    WorkspaceToolResult outlineFile(const QJsonObject& arguments);
    WorkspaceToolResult applyPatch(const QJsonObject& arguments);
    void startTextSearch(const QString& requestId, const QJsonObject& arguments);

    ProjectManager* m_projectManager = nullptr;
    EditorTabWidget* m_tabs = nullptr;
    WorkspaceAccessPolicy m_accessPolicy;
    QSet<QString> m_changedPaths;
};
