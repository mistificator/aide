// src/ui/PromptEnhancer.h
#pragma once
#include <QHash>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <functional>
#include "../agent/AgentTaskTemplates.h"
#include "../ai/AiTaskQueue.h"
#include "../core/ConfigManager.h"

class ProjectManager;
class QPlainTextEdit;
class QPushButton;
class QToolButton;

enum class PromptEnhancementMode {
    Auto,
    Clarify,
    AcceptanceCriteria,
    ImplementationReady,
    AgentReady
};

struct PromptEnhancementRequest {
    QString activeFilePath;
    QStringList selectedFiles;
    QStringList selectedSkills;
    QString scope;
    QVector<AiChatMessage> conversationHistory;
    AgentTaskRequest agentRequest;
    bool agentTask = false;
};

class PromptEnhancer : public QObject {
    Q_OBJECT
public:
    explicit PromptEnhancer(AiTaskQueue* taskQueue,
                            ProjectManager* projectManager,
                            QObject* parent = nullptr);

    void setOpenBuffersProvider(std::function<QMap<QString, QString>()> provider);

    QToolButton* createButton(QWidget* parent,
                              QPlainTextEdit* promptEdit,
                              QPushButton* runButton,
                              std::function<PromptEnhancementRequest()> requestProvider);
    QToolButton* createAgentButton(QWidget* parent,
                                   QPlainTextEdit* promptEdit,
                                   QPushButton* runButton,
                                   std::function<AgentTaskRequest()> requestProvider);
    void cancelEnhancement(QPlainTextEdit* promptEdit);

    AiTask buildTask(const QString& originalPrompt,
                     const PromptEnhancementRequest& request,
                     PromptEnhancementMode mode) const;
    QString buildCompactProjectContext(const PromptEnhancementRequest& request) const;

signals:
    void statusMessage(const QString& message);

private:
    struct Binding {
        QPointer<QPlainTextEdit> promptEdit;
        QPointer<QToolButton> enhanceButton;
        QPointer<QPushButton> runButton;
        std::function<PromptEnhancementRequest()> requestProvider;
        QString activeTaskId;
        QString originalText;
        bool runButtonWasEnabled = true;
        bool agentTask = false;
    };

    QToolButton* createButton(QWidget* parent,
                              QPlainTextEdit* promptEdit,
                              QPushButton* runButton,
                              std::function<PromptEnhancementRequest()> requestProvider,
                              bool agentTask);
    void startEnhancement(QPlainTextEdit* promptEdit, PromptEnhancementMode mode);
    void finishBinding(Binding& binding);
    void removeBinding(QPlainTextEdit* promptEdit, bool cancelTask);
    QString buildUserPrompt(const QString& originalPrompt,
                            const PromptEnhancementRequest& request,
                            PromptEnhancementMode mode,
                            bool includeProjectContext,
                            bool includeConversation) const;

    AiTaskQueue* m_taskQueue = nullptr;
    ProjectManager* m_projectManager = nullptr;
    std::function<QMap<QString, QString>()> m_openBuffersProvider;
    QHash<QPlainTextEdit*, Binding> m_bindings;
    QHash<QString, QPlainTextEdit*> m_taskEditors;
};
