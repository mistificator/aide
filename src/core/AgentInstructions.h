// src/core/AgentInstructions.h
#pragma once
#include <QString>

namespace AgentInstructions {
QString globalFilePath();
QString buildContext(const QString& projectRootPath, const QString& targetPath = {});
}
