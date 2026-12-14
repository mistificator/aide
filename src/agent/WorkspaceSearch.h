// src/agent/WorkspaceSearch.h
#pragma once
#include <QMap>
#include <QString>
#include <QStringList>
#include <atomic>
#include <memory>

struct WorkspaceSearchRequest {
    QString rootPath;
    QString canonicalRoot;
    QString scope; // нормализованный относительный путь ("" = корень, либо подпапка / файл)
    QString query;
    bool caseSensitive = false;
    bool hasExplicitRegex = false;
    bool explicitRegex = false;
    bool filesOnly = false;
    int limit = 80;
    int maxMatchesPerFile = 5; // 0 = без ограничения на файл
    QString fileGlob;          // опционально, через запятую, например "*.cpp,*.h"
    QStringList projectFiles;  // относительные пути из ProjectManager
    QStringList ignoredDirPatterns;
    QString gitExecutablePath;
    QMap<QString, QString> openBuffersByAbsKey;
    QMap<QString, QString> openBuffersByCanonicalKey;
    QStringList openBufferRelPaths;
    std::shared_ptr<std::atomic<bool>> cancelFlag;
    int timeoutMs = 15000;
};

struct WorkspaceSearchResult {
    bool success = false;
    bool cancelled = false;
    QString errorMessage;
    QString engine; // "rg", "git-grep", "builtin"
    QString mode;   // "literal", "regex", "wildcard"
    QStringList formattedLines;
    int totalMatches = 0;
    int matchedFileCount = 0;
    int totalCandidateFiles = 0;
    int scannedFiles = 0;
    int skippedBinaryFiles = 0;
    int skippedOversizedFiles = 0;
    int perFileCapApplied = 0;
    bool truncatedByLimit = false;
    bool truncatedByTimeout = false;
    QString regexParseError;
};

class WorkspaceSearch {
public:
    static WorkspaceSearchResult execute(const WorkspaceSearchRequest& request);

    static bool isLikelyBinaryExtension(const QString& filePathOrName);
    static bool looksLikeRegexQuery(const QString& query);
    static bool looksLikeWildcardQuery(const QString& query);
    static QString wildcardToRegexPattern(const QString& query);
    static QString normalizedAbsKey(const QString& path);
};
