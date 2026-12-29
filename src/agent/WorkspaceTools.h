// src/agent/WorkspaceTools.h
#pragma once
#include <QObject>
#include <QJsonObject>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <atomic>
#include <memory>

class QDialog;
class ProjectManager;
class EditorTabWidget;

struct WorkspaceToolResult {
    bool success = false;
    bool cancelled = false;
    bool userRejected = false;
    QString content;
    QJsonObject data;
};

struct WorkspaceAccessPolicy {
    QString scope;
    QString targetFile;
    bool readOnly = true;
    int maxChangedFiles = 0;
};

class WorkspaceTools : public QObject {
    Q_OBJECT
public:
    WorkspaceTools(ProjectManager* projectManager, EditorTabWidget* tabs, QObject* parent = nullptr);
    ~WorkspaceTools() override;

    void setAccessPolicy(const WorkspaceAccessPolicy& policy, const QStringList& alreadyChangedFiles = {});
    void setDiffApprovalRequired(bool required) { m_diffApprovalRequired = required; }
    bool diffApprovalRequired() const { return m_diffApprovalRequired; }
    void cancelPending();
    void execute(const QString& requestId, const QString& name, const QJsonObject& arguments);
    static QStringList names();

signals:
    void toolFinished(const QString& requestId, const WorkspaceToolResult& result);

private:
    QString resolveExistingFile(const QString& path, QString* error = nullptr) const;
    QString resolveNewFile(const QString& path, QString* error = nullptr) const;
    QString searchScope(const QJsonObject& arguments, QString* error = nullptr) const;
    bool isPathInScope(const QString& relativePath) const;
    bool isTargetFile(const QString& relativePath) const;
    bool isPathAllowedForRead(const QString& relativePath) const;
    bool isPathAllowedForWrite(const QString& relativePath) const;
    QString currentText(const QString& absolutePath, QString* error = nullptr) const;
    QString currentSummarySha256(const QString& absolutePath, QString* error = nullptr) const;
    WorkspaceToolResult searchFiles(const QJsonObject& arguments) const;
    WorkspaceToolResult readFile(const QJsonObject& arguments);
    WorkspaceToolResult readSummary(const QJsonObject& arguments) const;
    WorkspaceToolResult outlineFile(const QJsonObject& arguments);
    WorkspaceToolResult applyPatch(const QJsonObject& arguments);
    WorkspaceToolResult createFile(const QJsonObject& arguments);
    void startTextSearch(const QString& requestId, const QJsonObject& arguments);
    void cancelActiveSearch();

    ProjectManager* m_projectManager = nullptr;
    EditorTabWidget* m_tabs = nullptr;
    WorkspaceAccessPolicy m_accessPolicy;
    QSet<QString> m_changedPaths;
    QPointer<QDialog> m_activeDiffDialog;
    bool m_diffApprovalRequired = true;
    std::shared_ptr<std::atomic<bool>> m_activeSearchCancelFlag;
    quint64 m_policyGeneration = 0;
    bool m_activeRequestCancelled = false;
};
