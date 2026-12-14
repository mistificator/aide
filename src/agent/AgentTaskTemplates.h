// src/agent/AgentTaskTemplates.h
#pragma once
#include <QString>
#include <QStringList>
#include <QVector>

enum class AgentTaskAccessMode {
    ReadOnly = 0,
    PlanOnly = 1,
    EditWithDiffApproval = 2,
    EditTargetFile = 3
};

struct AgentTaskRequest {
    QString taskType = QStringLiteral("explore");
    QString goal;
    QString expectedResult;
    QString actualResult;
    QString acceptanceCriteria;
    QString constraints;
    QString scope;
    QString targetFile;
    QString activeFileRel;
    QStringList selectedSkills;
    AgentTaskAccessMode accessMode = AgentTaskAccessMode::ReadOnly;
    int maxSteps = 16;
    int maxChangedFiles = 3;
};

struct AgentTaskTemplate {
    QString id;
    QString displayName;
    QString description;
    QString instruction;
    AgentTaskAccessMode defaultMode = AgentTaskAccessMode::ReadOnly;
    int defaultMaxSteps = 16;
    int defaultMaxChangedFiles = 3;
};

class AgentTaskTemplates {
public:
    static QVector<AgentTaskTemplate> all();
    static AgentTaskTemplate byId(const QString& id);
    static QString promptKeyForTaskType(const QString& taskType);
    static QString buildGoal(const AgentTaskRequest& request);
    static QString accessModeName(AgentTaskAccessMode mode);
    static bool isEditMode(AgentTaskAccessMode mode) {
        return mode == AgentTaskAccessMode::EditWithDiffApproval ||
               mode == AgentTaskAccessMode::EditTargetFile;
    }
};
