// src/agent/AgentTaskTemplates.cpp
#include "AgentTaskTemplates.h"
#include "../core/ConfigManager.h"

QVector<AgentTaskTemplate> AgentTaskTemplates::all() {
    const QJsonObject prompts = ConfigManager::defaultPromptTemplates();
    return {
            {QStringLiteral("explore"), QStringLiteral("Explore Project"),
             QStringLiteral("Answer a question about architecture, behavior or ownership without changing files."),
             prompts[QStringLiteral("AgentExploreProject")].toString(),
             AgentTaskAccessMode::ReadOnly, 16, 0},
            {QStringLiteral("diagnose"), QStringLiteral("Diagnose Problem"),
             QStringLiteral("Trace a symptom to likely causes and gather evidence before proposing a fix."),
             prompts[QStringLiteral("AgentDiagnoseProblem")].toString(),
             AgentTaskAccessMode::ReadOnly, 20, 0},
            {QStringLiteral("fix"), QStringLiteral("Fix Bug"),
             QStringLiteral("Make a narrow correction with expected behavior and acceptance criteria."),
             prompts[QStringLiteral("AgentFixBug")].toString(),
             AgentTaskAccessMode::EditWithDiffApproval, 24, 3},
            {QStringLiteral("feature"), QStringLiteral("Small Feature"),
             QStringLiteral("Implement a bounded feature in a few files without a broad rewrite."),
             prompts[QStringLiteral("AgentSmallFeature")].toString(),
             AgentTaskAccessMode::EditWithDiffApproval, 32, 5},
            {QStringLiteral("refactor"), QStringLiteral("Refactor Safely"),
             QStringLiteral("Improve structure while explicitly preserving observable behavior."),
             prompts[QStringLiteral("AgentRefactorSafely")].toString(),
             AgentTaskAccessMode::EditWithDiffApproval, 28, 4},
            {QStringLiteral("docs"), QStringLiteral("Documentation"),
             QStringLiteral("Explain code or update existing documentation with verified references."),
             prompts[QStringLiteral("AgentDocumentation")].toString(),
             AgentTaskAccessMode::EditWithDiffApproval, 16, 2},
            {QStringLiteral("tests"), QStringLiteral("Draft Tests"),
             QStringLiteral("Prepare test cases and test code without running external tools or modifying source."),
             prompts[QStringLiteral("AgentDraftTests")].toString(),
             AgentTaskAccessMode::PlanOnly, 20, 0},
            {QStringLiteral("document"), QStringLiteral("Document Edit"),
             QStringLiteral("Review or edit prose while preserving meaning, terminology and voice."),
             prompts[QStringLiteral("AgentDocumentEdit")].toString(),
             AgentTaskAccessMode::EditWithDiffApproval, 20, 1},
            {QStringLiteral("summary"), QStringLiteral("Summary Crawler"),
             QStringLiteral("Gather and summarize information across the scope into a single new or existing target file."),
             prompts[QStringLiteral("AgentSummaryCrawler")].toString(),
             AgentTaskAccessMode::EditTargetFile, 40, 1},
            };
}

AgentTaskTemplate AgentTaskTemplates::byId(const QString& id) {
    const QVector<AgentTaskTemplate> templates = all();
    for (const auto& taskTemplate : templates) {
        if (taskTemplate.id == id) return taskTemplate;
    }
    return templates.first();
}

QString AgentTaskTemplates::promptKeyForTaskType(const QString& taskType) {
    if (taskType == QStringLiteral("diagnose")) return QStringLiteral("AgentDiagnoseProblem");
    if (taskType == QStringLiteral("fix")) return QStringLiteral("AgentFixBug");
    if (taskType == QStringLiteral("feature")) return QStringLiteral("AgentSmallFeature");
    if (taskType == QStringLiteral("refactor")) return QStringLiteral("AgentRefactorSafely");
    if (taskType == QStringLiteral("docs")) return QStringLiteral("AgentDocumentation");
    if (taskType == QStringLiteral("tests")) return QStringLiteral("AgentDraftTests");
    if (taskType == QStringLiteral("document")) return QStringLiteral("AgentDocumentEdit");
    if (taskType == QStringLiteral("summary")) return QStringLiteral("AgentSummaryCrawler");
    return QStringLiteral("AgentExploreProject");
}

QString AgentTaskTemplates::accessModeName(AgentTaskAccessMode mode) {
    switch (mode) {
    case AgentTaskAccessMode::ReadOnly: return QStringLiteral("Read only");
    case AgentTaskAccessMode::PlanOnly: return QStringLiteral("Plan only");
    case AgentTaskAccessMode::EditWithDiffApproval: return QStringLiteral("Edit project files");
    case AgentTaskAccessMode::EditTargetFile: return QStringLiteral("Collect & patch target file");
    }
    return QStringLiteral("Read only");
}

QString AgentTaskTemplates::buildGoal(const AgentTaskRequest& request) {
    const bool diffApprovalRequired =
        ConfigManager::instance().aiBehavior().agentExecutionMode == AgentExecutionMode::ConfirmEachChange;
    const QString changeHandlingRule = diffApprovalRequired
        ? QStringLiteral("Every change requires an individually approved unsaved-buffer diff.")
        : QStringLiteral("Run-to-completion mode applies changes automatically to unsaved editor buffers without diff prompts.");
    const AgentTaskTemplate taskTemplate = byId(request.taskType);
    const QString workflow = ConfigManager::instance()
                                 .promptTemplate(promptKeyForTaskType(taskTemplate.id))
                                 .trimmed();
    QStringList sections{
        QStringLiteral("TASK TYPE: %1").arg(taskTemplate.displayName),
        QStringLiteral("PRIMARY GOAL:\n%1").arg(request.goal.trimmed())
    };
    if (!workflow.isEmpty()) {
        sections.append(QStringLiteral("WORKFLOW:\n%1").arg(workflow));
    }
    if (!request.expectedResult.trimmed().isEmpty()) {
        sections.append(QStringLiteral("EXPECTED RESULT / BEHAVIOR:\n%1").arg(request.expectedResult.trimmed()));
    }
    if (!request.actualResult.trimmed().isEmpty()) {
        sections.append(QStringLiteral("ACTUAL RESULT / SYMPTOMS:\n%1").arg(request.actualResult.trimmed()));
    }
    if (!request.acceptanceCriteria.trimmed().isEmpty()) {
        sections.append(QStringLiteral("ACCEPTANCE CRITERIA:\n%1").arg(request.acceptanceCriteria.trimmed()));
    }
    if (!request.constraints.trimmed().isEmpty()) {
        sections.append(QStringLiteral("USER CONSTRAINTS (DO NOT RELAX OR DROP):\n%1").arg(request.constraints.trimmed()));
    }
    sections.append(QStringLiteral("ACCESS MODE: %1").arg(accessModeName(request.accessMode)));
    const QString scopeLabel = request.scope.trimmed().isEmpty()
                                   ? QStringLiteral("entire project root")
                                   : request.scope.trimmed();
    if (request.accessMode == AgentTaskAccessMode::EditTargetFile) {
        sections.append(QStringLiteral("AUTHORIZED READ SCOPE: %1").arg(scopeLabel));
        const QString target = request.targetFile.trimmed();
        sections.append(QStringLiteral("TARGET FILE TO PATCH: %1")
                            .arg(target.isEmpty() ? QStringLiteral("(not specified)") : target));
        sections.append(QStringLiteral("You may read and search across the authorized read scope. Patch ONLY the single target file (%1) when it exists, or create it with create_file when it does not. %2 Do not write any other file and do not save files to disk.")
                            .arg(target.isEmpty() ? QStringLiteral("specified target file") : target,
                                 changeHandlingRule));
    } else {
        sections.append(QStringLiteral("AUTHORIZED SCOPE: %1").arg(scopeLabel));
        if (request.accessMode == AgentTaskAccessMode::EditWithDiffApproval) {
            sections.append(QStringLiteral("You may change at most %1 unique file(s). %2 Do not save files to disk.")
                                .arg(request.maxChangedFiles)
                                .arg(changeHandlingRule));
        } else {
            sections.append(QStringLiteral("Do not use apply_patch or create_file. Return findings and, when useful, a concrete ordered plan in the final response."));
        }
    }
    return sections.join(QStringLiteral("\n\n"));
}
