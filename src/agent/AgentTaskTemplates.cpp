#include "AgentTaskTemplates.h"

QVector<AgentTaskTemplate> AgentTaskTemplates::all() {
    return {
        {QStringLiteral("explore"), QStringLiteral("Explore Project"),
         QStringLiteral("Answer a question about architecture, behavior or ownership without changing files."),
         QStringLiteral("Investigate the smallest relevant set of files. Return a concise answer with project-relative file and line references, distinguish verified facts from assumptions, and do not edit anything."),
         AgentTaskAccessMode::ReadOnly, 16, 0},
        {QStringLiteral("diagnose"), QStringLiteral("Diagnose Problem"),
         QStringLiteral("Trace a symptom to likely causes and gather evidence before proposing a fix."),
         QStringLiteral("Diagnose the reported problem. Search for concrete evidence, identify the most likely root cause and relevant code paths, and propose a focused fix plan. Do not edit anything."),
         AgentTaskAccessMode::ReadOnly, 20, 0},
        {QStringLiteral("fix"), QStringLiteral("Fix Bug"),
         QStringLiteral("Make a narrow correction with expected behavior and acceptance criteria."),
         QStringLiteral("Implement the smallest justified fix. Preserve unrelated behavior, inspect exact source before every patch, and report each changed buffer. The user will build and test; do not claim validation you did not perform."),
         AgentTaskAccessMode::EditWithDiffApproval, 24, 3},
        {QStringLiteral("feature"), QStringLiteral("Small Feature"),
         QStringLiteral("Implement a bounded feature in a few files without a broad rewrite."),
         QStringLiteral("Implement the requested small feature within the stated scope. Prefer existing project patterns and minimal cohesive changes. Stop and explain if the task requires a larger redesign or exceeds the file limit."),
         AgentTaskAccessMode::EditWithDiffApproval, 32, 5},
        {QStringLiteral("refactor"), QStringLiteral("Refactor Safely"),
         QStringLiteral("Improve structure while explicitly preserving observable behavior."),
         QStringLiteral("Perform a behavior-preserving refactor within the stated scope. Avoid unrelated cleanup and public API changes unless explicitly required. Explain compatibility risks and leave build/test validation to the user."),
         AgentTaskAccessMode::EditWithDiffApproval, 28, 4},
        {QStringLiteral("docs"), QStringLiteral("Documentation"),
         QStringLiteral("Explain code or update existing documentation with verified references."),
         QStringLiteral("Create or improve documentation based on verified source. Use clear Markdown, correct file references, and avoid inventing behavior. In edit mode modify only existing files through approved patches."),
         AgentTaskAccessMode::ReadOnly, 16, 2},
        {QStringLiteral("tests"), QStringLiteral("Draft Tests"),
         QStringLiteral("Prepare test cases and test code without running external tools or modifying source."),
         QStringLiteral("Draft useful focused tests for the stated behavior, following frameworks already present in the project. Return complete test code and setup notes in the final answer; do not claim to create files or run tests."),
         AgentTaskAccessMode::PlanOnly, 20, 0},
        {QStringLiteral("document"), QStringLiteral("Document Edit"),
         QStringLiteral("Review or edit prose while preserving meaning, terminology and voice."),
         QStringLiteral("Work on the document as prose, not source code. Preserve facts, established terminology and authorial voice. In edit mode propose only focused changes to the existing document through diff approval."),
         AgentTaskAccessMode::EditWithDiffApproval, 20, 1}
    };
}

AgentTaskTemplate AgentTaskTemplates::byId(const QString& id) {
    for (const auto& taskTemplate : all()) {
        if (taskTemplate.id == id) return taskTemplate;
    }
    return all().first();
}

QString AgentTaskTemplates::accessModeName(AgentTaskAccessMode mode) {
    switch (mode) {
    case AgentTaskAccessMode::ReadOnly: return QStringLiteral("Read only");
    case AgentTaskAccessMode::PlanOnly: return QStringLiteral("Plan only");
    case AgentTaskAccessMode::EditWithDiffApproval: return QStringLiteral("Edit with diff approval");
    }
    return QStringLiteral("Read only");
}

QString AgentTaskTemplates::buildGoal(const AgentTaskRequest& request) {
    const AgentTaskTemplate taskTemplate = byId(request.taskType);
    QStringList sections{
        QStringLiteral("TASK TYPE: %1").arg(taskTemplate.displayName),
        QStringLiteral("PRIMARY GOAL:\n%1").arg(request.goal.trimmed()),
        QStringLiteral("WORKFLOW:\n%1").arg(taskTemplate.instruction)
    };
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
    sections.append(QStringLiteral("AUTHORIZED SCOPE: %1")
                        .arg(request.scope.trimmed().isEmpty() ? QStringLiteral("entire project root")
                                                               : request.scope.trimmed()));
    if (request.accessMode != AgentTaskAccessMode::EditWithDiffApproval) {
        sections.append(QStringLiteral("Do not use apply_patch. Return findings and, when useful, a concrete ordered plan in the final response."));
    } else {
        sections.append(QStringLiteral("You may change at most %1 unique file(s), only through individually approved unsaved-buffer diffs. Do not save files to disk.")
                            .arg(request.maxChangedFiles));
    }
    return sections.join(QStringLiteral("\n\n"));
}
