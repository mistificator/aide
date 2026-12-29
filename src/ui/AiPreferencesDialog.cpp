// src/ui/AiPreferencesDialog.cpp
#include "AiPreferencesDialog.h"
#include "WebSearchSettingsWidget.h"
#include "../web/WebSearchManager.h"
#include "../ai/AiProvider.h"
#include "../core/ModelPresets.h"
#include "../syntax/ColorScheme.h"
#include <QJsonArray>
#include <QTabWidget>
#include <QFormLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QComboBox>
#include <QLineEdit>
#include "../editor/SafeTextEdit.h"
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QPushButton>
#include <QCheckBox>
#include <QProgressBar>
#include <QDialogButtonBox>
#include <QInputDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QMessageBox>
#include <QLabel>
#include <QLocale>
#include <QMap>
#include <QSet>
#include <QCoreApplication>
#include <QRegularExpression>
#include <QThread>
#include <algorithm>
#include <functional>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

namespace {

struct PromptActionMeta {
    const char* key;
    const char* menuLabel;
    const char* hint;
};

constexpr PromptActionMeta kPromptActions[] = {
    {"ExplainCode",         "Code: Explain Code",                       "Triggered by 'AI -> Current File -> Explain Code'. Output is rendered as Markdown in a dialog."},
    {"RefactorCode",        "Code: Refactor & Clean Up",                "Triggered by 'AI -> Current File -> Refactor & Clean Up'. Replaces selected or full code in editor."},
    {"FindBugs",            "Code: Find Bugs & Edge Cases",             "Triggered by 'AI -> Current File -> Find Bugs & Edge Cases'. Replaces selected or full code in editor."},
    {"OptimizePerformance", "Code: Optimize Performance",               "Triggered by 'AI -> Current File -> Optimize Performance'. Replaces selected or full code in editor."},
    {"AddDocumentation",    "Code: Add Documentation / Comments",       "Triggered by 'AI -> Current File -> Add Documentation / Comments'. Replaces selected or full code in editor."},
    {"GenerateUnitTests",   "Code: Generate Unit Tests",                "Triggered by 'AI -> Current File -> Generate Unit Tests'. Replaces or appends unit test code in editor."},
    {"CompleteCode",        "Code: Complete / Continue Code",           "Triggered by 'AI -> Current File -> Complete / Continue Code'. Completes implementation in editor."},
    {"CustomPrompt",        "Code: Custom Prompt... (Editor Instruction)", "Appended after user's custom instruction in 'AI -> Current File -> Custom Prompt...' for a code project."},
    {"ProjectCustomPrompt", "Code: Custom Prompt for Project... (Markdown)", "Appended after user's custom instruction in 'AI -> Project -> Custom Prompt...'. Requests Markdown output."},
    {"FileSummary",         "Code: Rebuild File Summary",               "Used when indexing a source code file into Markdown summary (background or manual)."},
    {"TextFileSummary",     "Code: Rebuild Text File Summary",          "Used when indexing a text or documentation file (e.g. .md, .txt, .rst, README) inside a code project."},
    {"ProjectSummary",      "Code: Rebuild Project Summary",            "Used when synthesizing the global project architecture summary from file summaries."},
    {"AgentExploreProject", "Agent: Explore Project",                   "Workflow inserted into the agent goal for the Explore Project template."},
    {"AgentDiagnoseProblem","Agent: Diagnose Problem",                  "Workflow inserted into the agent goal for the Diagnose Problem template."},
    {"AgentFixBug",         "Agent: Fix Bug",                           "Workflow inserted into the agent goal for the Fix Bug template."},
    {"AgentSmallFeature",   "Agent: Small Feature",                     "Workflow inserted into the agent goal for the Small Feature template."},
    {"AgentRefactorSafely", "Agent: Refactor Safely",                   "Workflow inserted into the agent goal for the Refactor Safely template."},
    {"AgentDocumentation",  "Agent: Documentation",                     "Workflow inserted into the agent goal for the Documentation template."},
    {"AgentDraftTests",     "Agent: Draft Tests",                       "Workflow inserted into the agent goal for the Draft Tests template."},
    {"AgentDocumentEdit",   "Agent: Document Edit",                     "Workflow inserted into the agent goal for the Document Edit template."},
    {"AgentSummaryCrawler", "Agent: Summary Crawler",                   "Workflow inserted into the agent goal for the Summary Crawler template (collects data across scope and creates or patches a single target file)."},
    {"ExplainText",         "Documents: Explain Text",                  "Used instead of Explain Code for document projects. Output is rendered as Markdown in a dialog."},
    {"ImproveWriting",      "Documents: Edit & Improve Text",           "Used instead of Refactor & Clean Up. Replaces the selected text or full document."},
    {"CheckTextConsistency", "Documents: Check Consistency & Gaps",     "Checks and corrects contradictions, continuity, unresolved references, and missing transitions."},
    {"ImproveTextFlow",     "Documents: Improve Clarity & Flow",        "Improves pacing, paragraph structure, and transitions while preserving substance."},
    {"AddEditorialNotes",   "Documents: Add Annotations / Notes",       "Adds explanatory or editorial notes without removing the original text."},
    {"GenerateReviewQuestions", "Documents: Generate Review Questions", "Appends review questions to the complete original document."},
    {"ContinueDocumentChapter", "Documents: Continue Document / Chapter", "Preserves the original document and appends a continuation matching its style."},
    {"DocumentCustomPrompt", "Documents: Custom Prompt... (Document)",  "Appended after the user's custom instruction in a document project."},
    {"DocumentProjectCustomPrompt", "Documents: Collection Custom Prompt...", "Used for collection-level custom prompts and complete Markdown document generation."},
    {"DocumentSummary",     "Documents: Rebuild Document Summary",      "Used when indexing a document into a structured Markdown summary."},
    {"DocumentCollectionSummary", "Documents: Rebuild Collection Summary", "Synthesizes an editorial overview of the document collection or book."}
};

void collectSubtreePostOrder(qint64 pid,
                             const QMap<qint64, QVector<qint64>>& childrenByParent,
                             QSet<qint64>& visited,
                             QVector<qint64>& outPostOrder) {
    if (pid <= 0 || visited.contains(pid)) return;
    visited.insert(pid);
    const auto it = childrenByParent.constFind(pid);
    if (it != childrenByParent.constEnd()) {
        for (qint64 childPid : it.value()) {
            collectSubtreePostOrder(childPid, childrenByParent, visited, outPostOrder);
        }
    }
    outPostOrder.append(pid);
}

#ifndef Q_OS_WIN
qint64 readLinuxParentPid(qint64 pid) {
    QFile statusFile(QStringLiteral("/proc/%1/status").arg(pid));
    if (!statusFile.open(QIODevice::ReadOnly)) return 0;
    while (!statusFile.atEnd()) {
        const QByteArray line = statusFile.readLine();
        if (line.startsWith("PPid:")) {
            return line.mid(5).trimmed().toLongLong();
        }
    }
    return 0;
}
#endif

} // namespace

// ============================================================================
// LocalLlmProcessManager
// ============================================================================

LocalLlmProcessManager& LocalLlmProcessManager::instance() {
    // ВАЖНО: parent должен быть nullptr, чтобы QApplication::~QApplication()
    // не пытался вызвать operator delete для статического объекта!
    static LocalLlmProcessManager inst(nullptr);
    return inst;
}

LocalLlmProcessManager::LocalLlmProcessManager(QObject* parent)
    : QObject(parent),
    m_process(new QProcess(this)),
    m_stopPollTimer(new QTimer(this)) {
    m_process->setProcessChannelMode(QProcess::SeparateChannels);

    m_stopPollTimer->setSingleShot(false);
    m_stopPollTimer->setInterval(150);
    connect(m_stopPollTimer, &QTimer::timeout, this, &LocalLlmProcessManager::onStopPollTick);

    connect(m_process, &QProcess::started, this, [this]() {
        if (!m_process) return;
        const QString exeName = QFileInfo(m_launchedExecPath).fileName();
        const qint64 pid = m_process->processId();
        assignProcessToWinJob(pid);
        emit debugLog("LOCAL_LLM",
                      QString("Process started: %1 (PID: %2)").arg(exeName).arg(pid),
                      QString("Executable: %1\nArguments: %2")
                          .arg(m_launchedExecPath, m_launchedCliArgs.isEmpty() ? "(none)" : m_launchedCliArgs));

        QTimer::singleShot(450, this, [this]() {
            if (m_transitionState == TransitionState::Starting ||
                m_transitionState == TransitionState::Restarting) {
                finishTransitionToIdle();
            }
        });
    });

    connect(m_process, &QProcess::readyReadStandardOutput, this, [this]() {
        if (!m_process) return;
        const QByteArray raw = m_process->readAllStandardOutput();
        if (!raw.isEmpty()) {
            const QString out = QString::fromLocal8Bit(raw);
            const QString exeName = QFileInfo(m_launchedExecPath).fileName();
            emit debugLog("LLM_STDOUT",
                          QString("%1 [stdout] (PID: %2)").arg(exeName).arg(m_process->processId()),
                          out);
        }
    });

    connect(m_process, &QProcess::readyReadStandardError, this, [this]() {
        if (!m_process) return;
        const QByteArray raw = m_process->readAllStandardError();
        if (!raw.isEmpty()) {
            const QString err = QString::fromLocal8Bit(raw);
            const QString exeName = QFileInfo(m_launchedExecPath).fileName();
            emit debugLog("LLM_STDERR",
                          QString("%1 [stderr] (PID: %2)").arg(exeName).arg(m_process->processId()),
                          err);
        }
    });

    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError err) {
        if (!m_process) return;
        if (err == QProcess::Crashed &&
            (m_transitionState == TransitionState::Stopping || m_transitionState == TransitionState::Restarting)) {
            return;
        }
        m_lastError = m_process->errorString();
        emit debugLog("LOCAL_LLM",
                      "Process error: " + m_lastError,
                      m_launchedExecPath);
        if (err == QProcess::FailedToStart) {
            if (m_stopPollTimer) m_stopPollTimer->stop();
            closeWinJob(false);
            finishTransitionToIdle();
            emit processFailure("Failed to start local LLM executable:\n" + m_lastError);
        }
    });

    connect(m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this](int exitCode, QProcess::ExitStatus exitStatus) {
                const QString exeName = QFileInfo(m_launchedExecPath).fileName();
                if (m_process) {
                    const QByteArray remOut = m_process->readAllStandardOutput();
                    if (!remOut.isEmpty()) {
                        emit debugLog("LLM_STDOUT",
                                      QString("%1 [stdout] (PID: %2)").arg(exeName).arg(m_process->processId()),
                                      QString::fromLocal8Bit(remOut));
                    }
                    const QByteArray remErr = m_process->readAllStandardError();
                    if (!remErr.isEmpty()) {
                        emit debugLog("LLM_STDERR",
                                      QString("%1 [stderr] (PID: %2)").arg(exeName).arg(m_process->processId()),
                                      QString::fromLocal8Bit(remErr));
                    }
                }
                emit debugLog("LOCAL_LLM",
                              QString("Process finished: %1 (exit code: %2, status: %3)")
                                  .arg(exeName)
                                  .arg(exitCode)
                                  .arg(exitStatus == QProcess::NormalExit ? "Normal" : "Terminated"),
                              {});

                // Если идёт управляемая остановка или перезапуск — проверку полного
                // завершения дерева дочерних процессов выполняет onStopPollTick().
                if (m_transitionState == TransitionState::Stopping ||
                    m_transitionState == TransitionState::Restarting) {
                    QTimer::singleShot(50, this, &LocalLlmProcessManager::onStopPollTick);
                    return;
                }

                closeWinJob(false);
                QTimer::singleShot(250, this, [this]() {
                    finishTransitionToIdle();
                });
            });

    if (auto* app = QCoreApplication::instance()) {
        connect(app, &QCoreApplication::aboutToQuit, this, &LocalLlmProcessManager::shutdown);
    }
}

LocalLlmProcessManager::~LocalLlmProcessManager() {
    shutdown();
}

void LocalLlmProcessManager::assignProcessToWinJob(qint64 pid) {
#ifdef Q_OS_WIN
    closeWinJob(false);
    if (pid <= 0) return;

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return;

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
    jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
        CloseHandle(job);
        return;
    }

    HANDLE hProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!hProc) {
        CloseHandle(job);
        return;
    }

    if (!AssignProcessToJobObject(job, hProc)) {
        CloseHandle(hProc);
        CloseHandle(job);
        return;
    }

    CloseHandle(hProc);
    m_winJobHandle = job;
#else
    Q_UNUSED(pid)
#endif
}

void LocalLlmProcessManager::closeWinJob(bool terminateAll) {
#ifdef Q_OS_WIN
    if (!m_winJobHandle) return;
    HANDLE job = static_cast<HANDLE>(m_winJobHandle);
    m_winJobHandle = nullptr;
    if (terminateAll) {
        TerminateJobObject(job, 0);
    }
    CloseHandle(job);
#else
    Q_UNUSED(terminateAll)
#endif
}

void LocalLlmProcessManager::shutdown() {
    if (m_stopPollTimer) {
        m_stopPollTimer->stop();
        delete m_stopPollTimer;
        m_stopPollTimer = nullptr;
    }

    const qint64 mPid = isManagedRunning() ? m_process->processId() : 0;
    const QString launchedPath = m_launchedExecPath;

    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->terminate();
            if (!m_process->waitForFinished(450)) {
                closeWinJob(true);
                m_process->kill();
                m_process->waitForFinished(800);
            }
        }
        delete m_process;
        m_process = nullptr;
    }

    closeWinJob(true);

    if (!launchedPath.isEmpty() || mPid > 0) {
        const QStringList paths = launchedPath.isEmpty() ? QStringList{} : QStringList{launchedPath};
        const QVector<qint64> survivors = findAllMatchingPids(paths, mPid);
        if (!survivors.isEmpty()) {
            terminatePidsForcefully(survivors);
        }
    }

    m_stopTargetExecPaths.clear();
    m_pendingExecPath.clear();
    m_pendingCliArgs.clear();
    m_transitionState = TransitionState::Idle;
}

void LocalLlmProcessManager::finishTransitionToIdle() {
    if (m_stopPollTimer) m_stopPollTimer->stop();
    m_stopTargetExecPaths.clear();
    m_transitionState = TransitionState::Idle;
    emit processStateChanged();
}

QString LocalLlmProcessManager::normalizeExecPath(const QString& path) {
    QString trimmed = path.trimmed();
    if (trimmed.startsWith('"') && trimmed.endsWith('"') && trimmed.length() >= 2) {
        trimmed = trimmed.mid(1, trimmed.length() - 2).trimmed();
    }
    if (trimmed.isEmpty()) return {};
    QFileInfo fi(trimmed);
    QString canonical = fi.canonicalFilePath();
    QString resolved = canonical.isEmpty() ? fi.absoluteFilePath() : canonical;
    return QDir::cleanPath(resolved);
}

bool LocalLlmProcessManager::isManagedRunning() const {
    return m_process && (m_process->state() == QProcess::Running || m_process->state() == QProcess::Starting);
}

qint64 LocalLlmProcessManager::managedPid() const {
    return isManagedRunning() ? m_process->processId() : 0;
}

QVector<qint64> LocalLlmProcessManager::findAllMatchingPids(const QStringList& execPaths,
                                                            qint64 managedRootPid,
                                                            qint64 excludePid) {
    QStringList normTargets;
    QStringList targetFileNames;
    for (const QString& rawPath : execPaths) {
        const QString norm = normalizeExecPath(rawPath);
        if (norm.isEmpty()) continue;
        if (!normTargets.contains(norm, Qt::CaseInsensitive)) {
            normTargets.append(norm);
            const QString fn = QFileInfo(norm).fileName();
            if (!fn.isEmpty()) targetFileNames.append(fn);
        }
    }
    if (normTargets.isEmpty() && managedRootPid <= 0) return {};

    QMap<qint64, QVector<qint64>> childrenByParent;
    QSet<qint64> rootMatches;

#ifdef Q_OS_WIN
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return {};

    const qint64 selfPid = static_cast<qint64>(GetCurrentProcessId());
    struct WinProcInfo {
        qint64 pid = 0;
        qint64 ppid = 0;
        QString exeName;
    };
    QVector<WinProcInfo> allProcs;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            const qint64 pid = static_cast<qint64>(pe.th32ProcessID);
            const qint64 ppid = static_cast<qint64>(pe.th32ParentProcessID);
            if (pid <= 0 || pid == selfPid) continue;
            allProcs.append({pid, ppid, QString::fromWCharArray(pe.szExeFile)});
            if (ppid > 0 && ppid != pid) {
                childrenByParent[ppid].append(pid);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    for (const auto& proc : allProcs) {
        if (excludePid > 0 && proc.pid == excludePid) continue;

        if (managedRootPid > 0 && proc.pid == managedRootPid) {
            rootMatches.insert(proc.pid);
            continue;
        }

        if (normTargets.isEmpty()) continue;

        bool nameMatches = false;
        for (const QString& fn : targetFileNames) {
            if (proc.exeName.compare(fn, Qt::CaseInsensitive) == 0) {
                nameMatches = true;
                break;
            }
        }
        if (!nameMatches) continue;

        bool matched = false;
        bool resolvedFullPath = false;
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(proc.pid));
        if (hProc) {
            wchar_t fullPathBuf[MAX_PATH * 4]{};
            DWORD bufLen = static_cast<DWORD>(std::size(fullPathBuf));
            if (QueryFullProcessImageNameW(hProc, 0, fullPathBuf, &bufLen)) {
                resolvedFullPath = true;
                const QString procNorm = normalizeExecPath(QString::fromWCharArray(fullPathBuf, bufLen));
                for (const QString& normTarget : normTargets) {
                    if (procNorm.compare(normTarget, Qt::CaseInsensitive) == 0) {
                        matched = true;
                        break;
                    }
                }
            }
            CloseHandle(hProc);
        }
        if (matched || !resolvedFullPath) {
            rootMatches.insert(proc.pid);
        }
    }
#else
    QDir procDir(QStringLiteral("/proc"));
    const qint64 selfPid = QCoreApplication::applicationPid();
    if (procDir.exists()) {
        const QStringList entries = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString& entry : entries) {
            bool ok = false;
            const qint64 pid = entry.toLongLong(&ok);
            if (!ok || pid <= 0 || pid == selfPid) continue;

            const qint64 ppid = readLinuxParentPid(pid);
            if (ppid > 0 && ppid != pid) {
                childrenByParent[ppid].append(pid);
            }
            if (excludePid > 0 && pid == excludePid) continue;

            if (managedRootPid > 0 && pid == managedRootPid) {
                rootMatches.insert(pid);
                continue;
            }
            if (normTargets.isEmpty()) continue;

            const QString exeLink = QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(pid));
            if (exeLink.isEmpty()) continue;
            const QString procNorm = normalizeExecPath(exeLink);
            for (const QString& normTarget : normTargets) {
                if (procNorm == normTarget) {
                    rootMatches.insert(pid);
                    break;
                }
            }
        }
    } else if (managedRootPid > 0 && managedRootPid != excludePid) {
        if (::kill(static_cast<pid_t>(managedRootPid), 0) == 0) {
            rootMatches.insert(managedRootPid);
        }
    }
#endif

    // Собираем дерево потомков в post-order (дочерние первыми, родитель последним)
    QVector<qint64> ordered;
    QSet<qint64> visited;
    for (qint64 rootPid : rootMatches) {
        collectSubtreePostOrder(rootPid, childrenByParent, visited, ordered);
    }
    if (excludePid > 0) {
        ordered.removeAll(excludePid);
    }
    return ordered;
}

qint64 LocalLlmProcessManager::findExternalProcessPid(const QString& execPath, qint64 excludePid) {
    const QString normTarget = normalizeExecPath(execPath);
    if (normTarget.isEmpty()) return 0;
    const QVector<qint64> pids = findAllMatchingPids({normTarget}, 0, excludePid);
    return pids.isEmpty() ? 0 : pids.last();
}

void LocalLlmProcessManager::terminatePidsGracefully(const QVector<qint64>& pids) {
#ifdef Q_OS_WIN
    Q_UNUSED(pids)
#else
    for (qint64 pid : pids) {
        if (pid > 0) {
            ::kill(static_cast<pid_t>(pid), SIGTERM);
        }
    }
#endif
}

int LocalLlmProcessManager::terminatePidsForcefully(const QVector<qint64>& pids) {
    int terminated = 0;
    for (qint64 pid : pids) {
        if (pid <= 0) continue;
#ifdef Q_OS_WIN
        HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
        if (!hProc) continue;
        if (TerminateProcess(hProc, 0)) {
            WaitForSingleObject(hProc, 300);
            ++terminated;
        }
        CloseHandle(hProc);
#else
        if (::kill(static_cast<pid_t>(pid), SIGKILL) == 0) {
            ++terminated;
        }
#endif
    }
    return terminated;
}

bool LocalLlmProcessManager::terminateExternalProcessPid(qint64 pid) {
    if (pid <= 0) return false;
#ifdef Q_OS_WIN
    const QVector<qint64> tree = findAllMatchingPids({}, pid);
    if (!tree.isEmpty()) {
        return terminatePidsForcefully(tree) > 0;
    }
    HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (!hProc) return false;
    BOOL ok = TerminateProcess(hProc, 0);
    if (ok) {
        WaitForSingleObject(hProc, 1500);
    }
    CloseHandle(hProc);
    return ok != FALSE;
#else
    const QVector<qint64> tree = findAllMatchingPids({}, pid);
    const QVector<qint64> targets = tree.isEmpty() ? QVector<qint64>{pid} : tree;
    terminatePidsGracefully(targets);
    for (int i = 0; i < 10; ++i) {
        bool anyAlive = false;
        for (qint64 p : targets) {
            if (::kill(static_cast<pid_t>(p), 0) == 0) {
                anyAlive = true;
                break;
            }
        }
        if (!anyAlive) return true;
        QThread::msleep(50);
    }
    return terminatePidsForcefully(targets) > 0;
#endif
}

bool LocalLlmProcessManager::isExecutableRunning(const QString& execPath,
                                                 qint64* outPid,
                                                 bool* outIsExternal) const {
    if (outPid) *outPid = 0;
    if (outIsExternal) *outIsExternal = false;

    const QString normTarget = normalizeExecPath(execPath);
    if (normTarget.isEmpty()) return false;

    const bool managedRunning = isManagedRunning();
    if (managedRunning) {
        const QString normLaunched = normalizeExecPath(m_launchedExecPath);
#ifdef Q_OS_WIN
        const bool sameExecutable = normLaunched.compare(normTarget, Qt::CaseInsensitive) == 0;
#else
        const bool sameExecutable = normLaunched == normTarget;
#endif
        if (sameExecutable) {
            if (outPid) *outPid = m_process->processId();
            return true;
        }
    }

    const qint64 extPid = findExternalProcessPid(normTarget, managedRunning ? managedPid() : 0);
    if (extPid > 0) {
        if (outPid) *outPid = extPid;
        if (outIsExternal) *outIsExternal = true;
        return true;
    }
    return false;
}

bool LocalLlmProcessManager::isRunningConfigModified(const QString& currentExecPath,
                                                     const QString& currentCliArgs) const {
    if (!isManagedRunning()) return false;
    const QString normCurrent = normalizeExecPath(currentExecPath);
    const QString normLaunched = normalizeExecPath(m_launchedExecPath);
#ifdef Q_OS_WIN
    const bool execChanged = (normCurrent.compare(normLaunched, Qt::CaseInsensitive) != 0);
#else
    const bool execChanged = (normCurrent != normLaunched);
#endif
    const bool argsChanged = (currentCliArgs.trimmed() != m_launchedCliArgs.trimmed());
    return execChanged || argsChanged;
}

void LocalLlmProcessManager::beginStartInternal(const QString& execPath, const QString& cliArgs) {
    if (!m_process) return;
    const QString normExec = normalizeExecPath(execPath);
    if (normExec.isEmpty() || !QFileInfo::exists(normExec) || !QFileInfo(normExec).isFile()) {
        m_lastError = "Executable file does not exist: " + execPath;
        emit debugLog("LOCAL_LLM", m_lastError, {});
        finishTransitionToIdle();
        emit processFailure(m_lastError);
        return;
    }

    qint64 activePid = 0;
    bool isExt = false;
    if (isExecutableRunning(normExec, &activePid, &isExt)) {
        m_lastError = QString("Executable is already running (PID: %1%2).")
        .arg(activePid)
            .arg(isExt ? ", external OS process" : "");
        emit debugLog("LOCAL_LLM", m_lastError, normExec);
        finishTransitionToIdle();
        return;
    }

    const QStringList argsList = QProcess::splitCommand(cliArgs.trimmed());
    m_launchedExecPath = normExec;
    m_launchedCliArgs = cliArgs.trimmed();
    m_lastError.clear();

    m_process->setWorkingDirectory(QFileInfo(normExec).absolutePath());
    m_process->start(normExec, argsList);
}

void LocalLlmProcessManager::beginStopSequence(const QStringList& targetExecPaths, TransitionState targetState) {
    m_stopTargetExecPaths.clear();
    for (const QString& raw : targetExecPaths) {
        const QString norm = normalizeExecPath(raw);
        if (!norm.isEmpty() && !m_stopTargetExecPaths.contains(norm, Qt::CaseInsensitive)) {
            m_stopTargetExecPaths.append(norm);
        }
    }

    m_transitionState = targetState;
    m_stopForceKillIssued = false;
    m_stopSecondKillIssued = false;
    m_stopElapsed.start();
    emit processStateChanged();

    const qint64 mPid = isManagedRunning() ? m_process->processId() : 0;
    const QVector<qint64> alivePids = findAllMatchingPids(m_stopTargetExecPaths, mPid);

    emit debugLog("LOCAL_LLM",
                  QString("%1 local LLM process tree (%2 PID(s))...")
                      .arg(targetState == TransitionState::Restarting ? "Restarting: stopping" : "Stopping")
                      .arg(alivePids.size()),
                  m_stopTargetExecPaths.join("; "));

    if (isManagedRunning()) {
        m_process->terminate();
    }
    terminatePidsGracefully(alivePids);

    if (m_stopPollTimer) {
        m_stopPollTimer->start();
    }
    QTimer::singleShot(80, this, &LocalLlmProcessManager::onStopPollTick);
}

void LocalLlmProcessManager::onStopPollTick() {
    if (m_transitionState != TransitionState::Stopping &&
        m_transitionState != TransitionState::Restarting) {
        if (m_stopPollTimer) m_stopPollTimer->stop();
        return;
    }

    const qint64 mPid = isManagedRunning() ? m_process->processId() : 0;
    const QVector<qint64> alivePids = findAllMatchingPids(m_stopTargetExecPaths, mPid);

    if (!isManagedRunning() && alivePids.isEmpty()) {
        if (m_stopPollTimer) m_stopPollTimer->stop();
        closeWinJob(false);
        m_stopTargetExecPaths.clear();
        emit debugLog("LOCAL_LLM", "All local LLM processes terminated cleanly.", {});

        if (m_transitionState == TransitionState::Restarting) {
            const QString nextExec = m_pendingExecPath;
            const QString nextArgs = m_pendingCliArgs;
            m_pendingExecPath.clear();
            m_pendingCliArgs.clear();
            QTimer::singleShot(250, this, [this, nextExec, nextArgs]() {
                if (m_transitionState == TransitionState::Restarting) {
                    beginStartInternal(nextExec, nextArgs);
                }
            });
            return;
        }

        finishTransitionToIdle();
        return;
    }

    const qint64 elapsed = m_stopElapsed.elapsed();
    // На Windows консольные серверы не обрабатывают WM_CLOSE от QProcess::terminate(),
    // поэтому через 350 мс (или сразу, если процесс внешний) принудительно завершаем всё дерево и Job Object.
    const qint64 forceDelayMs = isManagedRunning() ? 350 : 0;
    if (!m_stopForceKillIssued && elapsed >= forceDelayMs) {
        m_stopForceKillIssued = true;
        emit debugLog("LOCAL_LLM",
                      QString("Force-killing local LLM process tree (%1 PID(s))").arg(alivePids.size()),
                      m_stopTargetExecPaths.join("; "));
        closeWinJob(true);
        if (isManagedRunning()) {
            m_process->kill();
        }
        terminatePidsForcefully(alivePids);
        return;
    }

    if (m_stopForceKillIssued && !m_stopSecondKillIssued && elapsed >= 1400) {
        m_stopSecondKillIssued = true;
        emit debugLog("LOCAL_LLM",
                      QString("Repeating force-kill for remaining child process(es) (%1 PID(s))").arg(alivePids.size()),
                      m_stopTargetExecPaths.join("; "));
        closeWinJob(true);
        if (isManagedRunning()) {
            m_process->kill();
        }
        terminatePidsForcefully(alivePids);
        return;
    }

    if (elapsed >= 4500) {
        if (m_stopPollTimer) m_stopPollTimer->stop();
        closeWinJob(true);
        terminatePidsForcefully(alivePids);
        m_lastError = QString("Could not stop all local LLM processes within timeout (%1 PID(s) still running).")
                          .arg(alivePids.size());
        emit debugLog("LOCAL_LLM", m_lastError, m_stopTargetExecPaths.join("; "));
        m_pendingExecPath.clear();
        m_pendingCliArgs.clear();
        finishTransitionToIdle();
        emit processFailure(m_lastError);
    }
}

void LocalLlmProcessManager::startProcess(const QString& execPath, const QString& cliArgs) {
    if (isTransitioning()) return;
    m_transitionState = TransitionState::Starting;
    emit processStateChanged();

    QTimer::singleShot(120, this, [this, execPath, cliArgs]() {
        beginStartInternal(execPath, cliArgs);
    });
}

void LocalLlmProcessManager::stopProcess(const QString& execPath) {
    if (isTransitioning()) return;

    QStringList targets;
    if (!m_launchedExecPath.isEmpty()) targets.append(m_launchedExecPath);
    if (!execPath.trimmed().isEmpty()) targets.append(execPath.trimmed());

    const qint64 mPid = isManagedRunning() ? m_process->processId() : 0;
    if (!isManagedRunning() && findAllMatchingPids(targets, mPid).isEmpty()) {
        emit processStateChanged();
        return;
    }

    beginStopSequence(targets, TransitionState::Stopping);
}

void LocalLlmProcessManager::restartProcess(const QString& execPath, const QString& cliArgs) {
    if (isTransitioning()) return;

    m_pendingExecPath = execPath;
    m_pendingCliArgs = cliArgs;

    QStringList targets;
    if (!m_launchedExecPath.isEmpty()) targets.append(m_launchedExecPath);
    if (!execPath.trimmed().isEmpty()) targets.append(execPath.trimmed());

    const qint64 mPid = isManagedRunning() ? m_process->processId() : 0;
    if (!isManagedRunning() && findAllMatchingPids(targets, mPid).isEmpty()) {
        m_transitionState = TransitionState::Restarting;
        emit processStateChanged();
        QTimer::singleShot(150, this, [this]() {
            const QString nextExec = m_pendingExecPath;
            const QString nextArgs = m_pendingCliArgs;
            m_pendingExecPath.clear();
            m_pendingCliArgs.clear();
            beginStartInternal(nextExec, nextArgs);
        });
        return;
    }

    beginStopSequence(targets, TransitionState::Restarting);
}

void LocalLlmProcessManager::syncWithProfile(const AiConnectionConfig& cfg, bool autoStartEnabled) {
    if (!autoStartEnabled) return;

    const bool wantsLocal = cfg.useLocalExecutable && !cfg.localExecutablePath.trimmed().isEmpty();
    if (wantsLocal) {
        const QString normExec = normalizeExecPath(cfg.localExecutablePath);
        if (normExec.isEmpty() || !QFileInfo::exists(normExec)) {
            emit debugLog("LOCAL_LLM",
                          QString("Auto-start skipped for profile '%1': executable not found").arg(cfg.profileName),
                          cfg.localExecutablePath);
            return;
        }

        if (isManagedRunning()) {
            if (isRunningConfigModified(cfg.localExecutablePath, cfg.localCommandLineArgs)) {
                emit debugLog("LOCAL_LLM",
                              QString("Profile switched to '%1': restarting local LLM process with new parameters")
                                  .arg(cfg.profileName),
                              normExec);
                restartProcess(cfg.localExecutablePath, cfg.localCommandLineArgs);
            }
        } else {
            qint64 extPid = 0;
            if (!isExecutableRunning(cfg.localExecutablePath, &extPid, nullptr)) {
                emit debugLog("LOCAL_LLM",
                              QString("Auto-starting local LLM executable for profile '%1'").arg(cfg.profileName),
                              normExec);
                startProcess(cfg.localExecutablePath, cfg.localCommandLineArgs);
            }
        }
    } else {
        // Если переключились на профиль без локального исполняемого файла — останавливаем прежний запущенный процесс
        if (isManagedRunning()) {
            emit debugLog("LOCAL_LLM",
                          QString("Profile switched to '%1' (no local executable): stopping previous LLM process")
                              .arg(cfg.profileName),
                          m_launchedExecPath);
            stopProcess();
        }
    }
}

// ============================================================================
// AiPreferencesDialog
// ============================================================================

AiPreferencesDialog::AiPreferencesDialog(AiProvider* provider, QWidget* parent, WebSearchManager* webSearchManager)
    : QDialog(parent), m_provider(provider) {
    setWindowTitle("AI Preferences");
    resize(680, 790);

    auto& cfgMgr = ConfigManager::instance();
    m_profiles = cfgMgr.aiProfiles();
    if (m_profiles.isEmpty()) m_profiles = ConfigManager::defaultAiProfiles();
    m_promptTemplates = cfgMgr.promptTemplates();
    auto behCfg = cfgMgr.aiBehavior();

    auto* mainLay = new QVBoxLayout(this);
    auto* tabs = new QTabWidget(this);

    // =========================================================================
    // Вкладка 1: Connection & Profiles
    // =========================================================================
    auto* connPage = new QWidget(tabs);
    auto* connLay = new QVBoxLayout(connPage);

    auto* profileGroup = new QGroupBox("Connection Profile", connPage);
    auto* profileRow = new QHBoxLayout(profileGroup);
    m_profileCombo = new QComboBox(profileGroup);
    m_newProfileBtn = new QPushButton("New...", profileGroup);
    m_deleteProfileBtn = new QPushButton("Delete", profileGroup);
    m_resetProfilesBtn = new QPushButton("Reset Presets", profileGroup);
    profileRow->addWidget(new QLabel("Profile:", profileGroup));
    profileRow->addWidget(m_profileCombo, 1);
    profileRow->addWidget(m_newProfileBtn);
    profileRow->addWidget(m_deleteProfileBtn);
    profileRow->addWidget(m_resetProfilesBtn);
    connLay->addWidget(profileGroup);

    // Чекбокс использования локального исполняемого файла для текущего профиля
    m_useLocalExecCheck = new QCheckBox("Use / Launch Local LLM Executable for This Profile", connPage);
    m_useLocalExecCheck->setStyleSheet("font-weight: bold;");
    connLay->addWidget(m_useLocalExecCheck);

    // Секция под чекбоксом
    m_localExecGroup = new QGroupBox("Local LLM Executable && Command Line", connPage);
    auto* localExecLay = new QVBoxLayout(m_localExecGroup);
    localExecLay->setSpacing(6);

    // Общий чекбокс автозапуска для всех оффлайн-профилей с указанным исполняемым файлом
    m_autoStartLocalExecCheck = new QCheckBox(
        "Auto-start local executable on AIDE launch and switch process when changing profiles",
        m_localExecGroup);
    m_autoStartLocalExecCheck->setToolTip(
        "Shared option across offline profiles: automatically launches the configured executable when AIDE starts, "
        "and stops the previous process / starts the new one when switching profiles.");
    m_autoStartLocalExecCheck->setChecked(behCfg.autoStartLocalExecutable);
    localExecLay->addWidget(m_autoStartLocalExecCheck);

    auto* localForm = new QFormLayout();
    auto* execPathRow = new QHBoxLayout();
    m_localExecPathEdit = new QLineEdit(m_localExecGroup);
    m_localExecPathEdit->setPlaceholderText("Path to local LLM server binary (e.g. llama-server.exe, koboldcpp.exe)...");
    m_browseLocalExecBtn = new QPushButton("Browse...", m_localExecGroup);
    m_browseLocalExecBtn->setToolTip("Select local LLM executable file from filesystem");
    execPathRow->addWidget(m_localExecPathEdit, 1);
    execPathRow->addWidget(m_browseLocalExecBtn);

    auto* execArgsRow = new QHBoxLayout();
    m_localExecArgsEdit = new QLineEdit(m_localExecGroup);
    m_localExecArgsEdit->setPlaceholderText("e.g. -m \"model.gguf\" --port 5001 -c 16384 --ngl 99 (supports {model})");
    m_browseLocalModelBtn = new QPushButton("Browse Model...", m_localExecGroup);
    m_browseLocalModelBtn->setToolTip("Select a model file from filesystem and insert/replace its path in Command Line Args");
    execArgsRow->addWidget(m_localExecArgsEdit, 1);
    execArgsRow->addWidget(m_browseLocalModelBtn);

    localForm->addRow("Executable File:", execPathRow);
    localForm->addRow("Command Line Args:", execArgsRow);
    localExecLay->addLayout(localForm);

    auto* procCtrlRow = new QHBoxLayout();
    m_startLocalExecBtn = new QPushButton("Start", m_localExecGroup);
    ColorScheme::applyActionButtonStyle(m_startLocalExecBtn, SemanticColor::Success, 4, 12);

    m_stopLocalExecBtn = new QPushButton("Stop", m_localExecGroup);
    ColorScheme::applyActionButtonStyle(m_stopLocalExecBtn, SemanticColor::Error, 4, 12);

    m_restartLocalExecBtn = new QPushButton("Restart", m_localExecGroup);
    m_restartLocalExecBtn->setToolTip("Restart local executable (use when command-line parameters or executable path changed)");
    ColorScheme::applyActionButtonStyle(m_restartLocalExecBtn, SemanticColor::Warning, 4, 12);

    m_localExecStatusLabel = new QLabel("Status: Not running", m_localExecGroup);
    m_localExecStatusLabel->setWordWrap(true);

    procCtrlRow->addWidget(m_startLocalExecBtn);
    procCtrlRow->addWidget(m_stopLocalExecBtn);
    procCtrlRow->addWidget(m_restartLocalExecBtn);
    procCtrlRow->addWidget(m_localExecStatusLabel, 1);
    localExecLay->addLayout(procCtrlRow);

    // Прогресс-бар с диапазоном (0, 0) для индикации запуска, остановки и перезапуска
    m_localExecProgressBar = new QProgressBar(m_localExecGroup);
    m_localExecProgressBar->setMinimumHeight(14);
    m_localExecProgressBar->setMaximumHeight(14);
    m_localExecProgressBar->setRange(0, 0);
    m_localExecProgressBar->setTextVisible(false);
    m_localExecProgressBar->setStyleSheet(
        "QProgressBar { border: 1px solid palette(mid); border-radius: 4px; background: palette(base); }"
        "QProgressBar::chunk { background-color: palette(highlight); border-radius: 3px; }");
    m_localExecProgressBar->hide();
    localExecLay->addWidget(m_localExecProgressBar);

    connLay->addWidget(m_localExecGroup);

    auto* form = new QFormLayout();

    m_backendCombo = new QComboBox(connPage);
    m_backendCombo->addItems({"Ollama (Native API)", "KoboldCpp (Native / SSE)", "OpenAI-Compatible (/v1/chat/completions)"});

    m_endpointEdit = new QLineEdit(connPage);
    m_apiKeyEdit = new QLineEdit(connPage);
    m_apiKeyEdit->setEchoMode(QLineEdit::Password);
    m_apiKeyEdit->setPlaceholderText("Optional Bearer API Key (e.g. for ollama.com)");

    auto* modelRow = new QHBoxLayout();
    m_modelCombo = new QComboBox(connPage);
    m_modelCombo->setEditable(true);
    m_fetchBtn = new QPushButton("Test / Fetch Models", connPage);
    modelRow->addWidget(m_modelCombo, 1);
    modelRow->addWidget(m_fetchBtn);

    auto* presetRow = new QHBoxLayout();
    m_modelPresetCombo = new QComboBox(connPage);
    for (const auto& preset : ModelPresets::all()) {
        m_modelPresetCombo->addItem(preset.displayName, preset.id);
    }
    m_applyModelPresetBtn = new QPushButton("Apply Model Preset", connPage);
    m_applyModelPresetBtn->setToolTip(
        "Apply conservative generation, context and output defaults. Fetch models afterwards to replace the context fallback when the provider exposes metadata.");
    presetRow->addWidget(m_modelPresetCombo, 1);
    presetRow->addWidget(m_applyModelPresetBtn);

    m_reasoningEffortCombo = new QComboBox(connPage);
    m_reasoningEffortCombo->setObjectName(QStringLiteral("reasoningEffortCombo"));
    m_reasoningEffortLabel = new QLabel(QStringLiteral("Thinking:"), connPage);

    m_statusLabel = new QLabel(connPage);
    m_statusLabel->setWordWrap(true);
    m_contextSourceLabel = new QLabel(connPage);
    m_contextSourceLabel->setWordWrap(true);

    m_tempSpin = new QDoubleSpinBox(connPage);
    m_tempSpin->setRange(0.0, 2.0);
    m_tempSpin->setSingleStep(0.05);

    m_topPSpin = new QDoubleSpinBox(connPage);
    m_topPSpin->setRange(0.0, 1.0);
    m_topPSpin->setSingleStep(0.05);

    m_maxCodeTokensSpin = new QSpinBox(connPage);
    m_maxCodeTokensSpin->setRange(64, 262144);
    m_maxCodeTokensSpin->setSingleStep(1024);
    m_maxCodeTokensSpin->setValue(65536);

    m_maxAgentTokensSpin = new QSpinBox(connPage);
    m_maxAgentTokensSpin->setRange(256, 262144);
    m_maxAgentTokensSpin->setSingleStep(1024);
    m_maxAgentTokensSpin->setValue(8192);
    m_maxAgentTokensSpin->setToolTip(
        QStringLiteral("Maximum generated tokens per agent step. The actual reserve is reduced when necessary to fit the context window."));

    m_maxSummaryTokensSpin = new QSpinBox(connPage);
    m_maxSummaryTokensSpin->setRange(64, 65536);
    m_maxSummaryTokensSpin->setSingleStep(64);
    m_maxSummaryTokensSpin->setValue(1024);

    m_ctxWindowSpin = new QSpinBox(connPage);
    m_ctxWindowSpin->setRange(1024, 1048576);
    m_ctxWindowSpin->setSingleStep(4096);
    m_ctxWindowSpin->setValue(131072);

    m_timeoutSpin = new QSpinBox(connPage);
    m_timeoutSpin->setRange(10, 99999);
    m_timeoutSpin->setSuffix(" sec");

    m_summaryIntervalSpin = new QSpinBox(connPage);
    m_summaryIntervalSpin->setRange(1, 999);
    m_summaryIntervalSpin->setSuffix(" min");

    form->addRow("Provider:", m_backendCombo);
    form->addRow("Endpoint URL:", m_endpointEdit);
    form->addRow("API Key:", m_apiKeyEdit);
    form->addRow("Model Name:", modelRow);
    form->addRow("Model Preset:", presetRow);
    form->addRow(m_reasoningEffortLabel, m_reasoningEffortCombo);
    form->addRow("", m_statusLabel);
    form->addRow("Temperature:", m_tempSpin);
    form->addRow("Top-P:", m_topPSpin);
    form->addRow("Max Output Code Tokens:", m_maxCodeTokensSpin);
    form->addRow("Max Output Agent Tokens:", m_maxAgentTokensSpin);
    form->addRow("Max Output Summary Tokens:", m_maxSummaryTokensSpin);
    form->addRow("Context Window:", m_ctxWindowSpin);
    form->addRow("Context Source:", m_contextSourceLabel);
    form->addRow("Request Timeout:", m_timeoutSpin);
    form->addRow("Project Summary Rebuild:", m_summaryIntervalSpin);
    connLay->addLayout(form);
    connLay->addStretch();

    tabs->addTab(connPage, "Connection && Profiles");

    // =========================================================================
    // Вкладка 2: Behavior & Summary Rules
    // =========================================================================
    auto* behPage = new QWidget(tabs);
    auto* behLay = new QVBoxLayout(behPage);

    auto* agentGroup = new QGroupBox("Agent Execution", behPage);
    auto* agentLay = new QVBoxLayout(agentGroup);
    auto* agentModeRow = new QHBoxLayout();
    agentModeRow->addWidget(new QLabel("Change Handling:", agentGroup));
    m_agentExecutionModeCombo = new QComboBox(agentGroup);
    m_agentExecutionModeCombo->setObjectName(QStringLiteral("agentExecutionModeCombo"));
    m_agentExecutionModeCombo->addItem(
        "Review each change with a diff before applying it",
        static_cast<int>(AgentExecutionMode::ConfirmEachChange));
    m_agentExecutionModeCombo->addItem(
        "Run to completion and open all changed documents",
        static_cast<int>(AgentExecutionMode::RunToCompletion));
    m_agentExecutionModeCombo->setCurrentIndex(
        qBound(0, static_cast<int>(behCfg.agentExecutionMode), 1));
    agentModeRow->addWidget(m_agentExecutionModeCombo, 1);
    agentLay->addLayout(agentModeRow);
    auto* agentModeHint = new QLabel(
        "Run to Completion skips per-change diff prompts. Patches and new files are applied to unsaved editor buffers only; all changed documents open in the main editor and must be reviewed and saved manually.",
        agentGroup);
    agentModeHint->setWordWrap(true);
    agentLay->addWidget(agentModeHint);
    behLay->addWidget(agentGroup);

    auto* localeGroup = new QGroupBox("Localization (Markdown && Code Comments Language)", behPage);
    auto* localeLay = new QHBoxLayout(localeGroup);
    localeLay->addWidget(new QLabel("Output Language:", localeGroup));
    m_localeCombo = new QComboBox(localeGroup);
    m_localeCombo->addItem("Default (No language instruction)", QStringLiteral("default"));

    struct LanguageEntry {
        QLocale::Language language = QLocale::AnyLanguage;
        QString code;
        QString langName;
        QString label;
    };
    QVector<LanguageEntry> langEntries;
    QSet<QLocale::Language> seenLanguages;

    const QList<QLocale> sysLocales = QLocale::matchingLocales(
        QLocale::AnyLanguage, QLocale::AnyScript, QLocale::AnyTerritory);
    for (const QLocale& loc : sysLocales) {
        const QLocale::Language lang = loc.language();
        if (lang == QLocale::C || lang == QLocale::AnyLanguage || seenLanguages.contains(lang)) {
            continue;
        }
        const QString langStr = QLocale::languageToString(lang).trimmed();
        const QString langCode = QLocale::languageToCode(lang).trimmed();
        if (langStr.isEmpty() || langCode.isEmpty()) {
            continue;
        }
        seenLanguages.insert(lang);

        QString nativeLang = QLocale(lang).nativeLanguageName().trimmed();
        if (nativeLang.isEmpty()) {
            nativeLang = loc.nativeLanguageName().trimmed();
        }
        QString disp = langStr;
        if (!nativeLang.isEmpty() && nativeLang.compare(langStr, Qt::CaseInsensitive) != 0) {
            disp += QString(" [%1]").arg(nativeLang);
        }
        langEntries.append({lang, langCode, langStr, disp});
    }

    std::sort(langEntries.begin(), langEntries.end(), [](const LanguageEntry& a, const LanguageEntry& b) {
        return a.langName.compare(b.langName, Qt::CaseInsensitive) < 0;
    });

    int selectedLocaleIdx = 0;
    const QString targetLocale = behCfg.responseLocale.trimmed().isEmpty()
                                     ? QStringLiteral("default")
                                     : behCfg.responseLocale.trimmed();
    const QLocale::Language targetLangEnum =
        (targetLocale.compare(QLatin1String("default"), Qt::CaseInsensitive) == 0)
            ? QLocale::AnyLanguage
            : QLocale(targetLocale).language();

    for (int i = 0; i < langEntries.size(); ++i) {
        m_localeCombo->addItem(langEntries[i].label, langEntries[i].code);
        if (langEntries[i].code.compare(targetLocale, Qt::CaseInsensitive) == 0 ||
            langEntries[i].langName.compare(targetLocale, Qt::CaseInsensitive) == 0 ||
            (targetLangEnum != QLocale::AnyLanguage &&
             targetLangEnum != QLocale::C &&
             langEntries[i].language == targetLangEnum)) {
            selectedLocaleIdx = i + 1;
        }
    }
    m_localeCombo->setCurrentIndex(selectedLocaleIdx);
    localeLay->addWidget(m_localeCombo, 1);
    behLay->addWidget(localeGroup);

    auto* gitGroup = new QGroupBox("Git Integration (Read Only)", behPage);
    auto* gitLayout = new QHBoxLayout(gitGroup);
    gitLayout->addWidget(new QLabel("Git Executable:", gitGroup));
    m_gitExecutablePathEdit = new QLineEdit(behCfg.gitExecutablePath, gitGroup);
    m_gitExecutablePathEdit->setPlaceholderText("Auto-detect git from PATH");
    m_gitExecutablePathEdit->setClearButtonEnabled(true);
    auto* browseGitButton = new QPushButton("Browse...", gitGroup);
    gitLayout->addWidget(m_gitExecutablePathEdit, 1);
    gitLayout->addWidget(browseGitButton);
    behLay->addWidget(gitGroup);

    auto* promptGroup = new QGroupBox("System Prompt Composition && Reasoning Control", behPage);
    auto* promptLay = new QVBoxLayout(promptGroup);
    m_useDocSummaryCheck = new QCheckBox("Include Document AI Summary in system prompt", promptGroup);
    m_useDocSummaryCheck->setChecked(behCfg.includeDocumentSummaryInPrompt);
    m_useProjSummaryCheck = new QCheckBox("Include Project Architecture Summary in system prompt", promptGroup);
    m_useProjSummaryCheck->setChecked(behCfg.includeProjectSummaryInPrompt);
    m_forceNoThinkCheck = new QCheckBox(
        "Disable model reasoning (No Think)",
        promptGroup);
    m_forceNoThinkCheck->setObjectName(QStringLiteral("forceNoThinkCheckBox"));
    m_forceNoThinkCheck->setToolTip(
        "Overrides Reasoning Effort for all AI requests: sends false for boolean thinking controls or 'none' for named effort levels. "
        "Also appends '/no_think' to the system prompt for models that use this directive. Enabled by default.");
    m_forceNoThinkCheck->setChecked(behCfg.forceNoThinkInSystemPrompt);
    m_autoReviewCheck = new QCheckBox("Auto-review responses before showing or applying them", promptGroup);
    m_autoReviewCheck->setObjectName(QStringLiteral("autoReviewCheckBox"));
    m_autoReviewCheck->setToolTip(
        "Buffers each direct user response or agent JSON action, then sends it back to the same model with the original request for one review pass. "
        "The draft is hidden until review completes; agent actions are reviewed before parsing or executing tools. "
        "Continuations and background summaries are excluded. If review fails or returns an empty response, the original response is used.");
    m_autoReviewCheck->setChecked(behCfg.autoReviewResponses);
    promptLay->addWidget(m_useDocSummaryCheck);
    promptLay->addWidget(m_useProjSummaryCheck);
    promptLay->addWidget(m_forceNoThinkCheck);
    promptLay->addWidget(m_autoReviewCheck);
    behLay->addWidget(promptGroup);

    auto* projPromptCtxGroup = new QGroupBox("Custom Prompt for Project — Context Source", behPage);
    auto* projPromptCtxLay = new QHBoxLayout(projPromptCtxGroup);
    projPromptCtxLay->addWidget(new QLabel("Context Provided to LLM:", projPromptCtxGroup));
    m_projCustomPromptCtxCombo = new QComboBox(projPromptCtxGroup);
    m_projCustomPromptCtxCombo->addItem(
        "1. Project Summary Only",
        static_cast<int>(ProjectCustomPromptContextMode::ProjectSummaryOnly));
    m_projCustomPromptCtxCombo->addItem(
        "2. Selected Project Files (Concatenated Internal Markdown)",
        static_cast<int>(ProjectCustomPromptContextMode::IndexedSourcesMarkdownOnly));
    m_projCustomPromptCtxCombo->addItem(
        "3. Both Project Summary and Selected Files Markdown",
        static_cast<int>(ProjectCustomPromptContextMode::BothSummaryAndSourcesMarkdown));
    m_projCustomPromptCtxCombo->setCurrentIndex(
        qBound(0, static_cast<int>(behCfg.projectCustomPromptContextMode), 2));
    projPromptCtxLay->addWidget(m_projCustomPromptCtxCombo, 1);
    behLay->addWidget(projPromptCtxGroup);

    auto* filterGroup = new QGroupBox("Automatic && Recursive File Summary Generation Rules", behPage);
    auto* filterLay = new QVBoxLayout(filterGroup);

    auto* autoModeRow = new QHBoxLayout();
    autoModeRow->addWidget(new QLabel("Automatic Summary Creation:", filterGroup));
    m_autoSummaryModeCombo = new QComboBox(filterGroup);
    m_autoSummaryModeCombo->addItem("Do not auto-create summaries", static_cast<int>(AutoSummaryMode::None));
    m_autoSummaryModeCombo->addItem("Create file summaries only", static_cast<int>(AutoSummaryMode::FilesOnly));
    m_autoSummaryModeCombo->addItem("Create file and project summaries", static_cast<int>(AutoSummaryMode::FilesAndProject));
    m_autoSummaryModeCombo->setCurrentIndex(qBound(0, static_cast<int>(behCfg.autoSummaryMode), 2));
    autoModeRow->addWidget(m_autoSummaryModeCombo, 1);
    filterLay->addLayout(autoModeRow);

    m_useSyntaxExtensionsCheck = new QCheckBox(
        "Automatically include extensions from downloaded syntax highlighting definitions", filterGroup);
    m_useSyntaxExtensionsCheck->setChecked(behCfg.summaryUseSyntaxExtensions);
    filterLay->addWidget(m_useSyntaxExtensionsCheck);

    filterLay->addWidget(new QLabel(
        "Exact File Names / Wildcards for Summary (e.g. CMakeLists.txt is indexed, while readme.txt is skipped):",
        filterGroup));
    m_allowedFilenamesEdit = new QLineEdit(behCfg.summaryAllowedFilenames.join(", "), filterGroup);
    m_allowedFilenamesEdit->setPlaceholderText("CMakeLists.txt, Makefile, Dockerfile...");
    filterLay->addWidget(m_allowedFilenamesEdit);

    auto* extHeaderRow = new QHBoxLayout();
    extHeaderRow->addWidget(new QLabel("Allowed File Extensions for Summary (comma-separated):", filterGroup));
    extHeaderRow->addStretch();
    auto* syncSyntaxExtBtn = new QPushButton("Add Extensions from Loaded Syntaxes", filterGroup);
    extHeaderRow->addWidget(syncSyntaxExtBtn);
    filterLay->addLayout(extHeaderRow);

    m_allowedExtensionsEdit = new SafePlainTextEdit(behCfg.summaryAllowedExtensions.join(", "), filterGroup);
    m_allowedExtensionsEdit->setPlaceholderText("cpp, h, c, py, sh, sql, js, ts...");
    m_allowedExtensionsEdit->setMaximumHeight(85);
    filterLay->addWidget(m_allowedExtensionsEdit);

    filterLay->addWidget(new QLabel(
        "Ignored Folders for Recursive Summary (comma-separated names or wildcards, e.g. .*, build, node_modules):",
        filterGroup));
    m_ignoredDirsEdit = new SafePlainTextEdit(behCfg.summaryIgnoredDirs.join(", "), filterGroup);
    m_ignoredDirsEdit->setPlaceholderText(".*, build, build-*, cmake-build-*, out, dist, bin, obj, node_modules, __pycache__, venv...");
    m_ignoredDirsEdit->setMaximumHeight(75);
    filterLay->addWidget(m_ignoredDirsEdit);

    behLay->addWidget(filterGroup);
    behLay->addStretch();

    tabs->addTab(behPage, "Behavior && Summary Rules");

    // =========================================================================
    // Вкладка 3: Prompts
    // =========================================================================
    auto* promptsPage = new QWidget(tabs);
    auto* promptsLay = new QVBoxLayout(promptsPage);

    auto* promptsGroup = new QGroupBox("AI Menu, Agent && Summary Prompt Templates", promptsPage);
    auto* promptsGroupLay = new QVBoxLayout(promptsGroup);

    auto* actionRow = new QHBoxLayout();
    actionRow->addWidget(new QLabel("Prompt / Agent Workflow:", promptsGroup));
    m_promptActionCombo = new QComboBox(promptsGroup);
    for (const auto& meta : kPromptActions) {
        m_promptActionCombo->addItem(QString::fromLatin1(meta.menuLabel), QString::fromLatin1(meta.key));
    }
    actionRow->addWidget(m_promptActionCombo, 1);
    promptsGroupLay->addLayout(actionRow);

    m_promptHintLabel = new QLabel(promptsGroup);
    m_promptHintLabel->setStyleSheet("color: palette(placeholder-text); font-size: 11px;");
    m_promptHintLabel->setWordWrap(true);
    promptsGroupLay->addWidget(m_promptHintLabel);

    promptsGroupLay->addWidget(new QLabel("Prompt instruction or agent workflow sent to the LLM:", promptsGroup));
    m_promptEdit = new SafePlainTextEdit(promptsGroup);
    m_promptEdit->setPlaceholderText("Enter prompt template for the selected AI action...");
    promptsGroupLay->addWidget(m_promptEdit, 1);

    auto* promptBtnRow = new QHBoxLayout();
    m_resetCurrentPromptBtn = new QPushButton("Reset Selected to Default", promptsGroup);
    m_resetAllPromptsBtn = new QPushButton("Reset All Prompts to Defaults", promptsGroup);
    promptBtnRow->addWidget(m_resetCurrentPromptBtn);
    promptBtnRow->addStretch();
    promptBtnRow->addWidget(m_resetAllPromptsBtn);
    promptsGroupLay->addLayout(promptBtnRow);

    auto* historyGroup = new QGroupBox("Global Custom Prompt History", promptsPage);
    auto* historyLay = new QHBoxLayout(historyGroup);
    historyLay->addWidget(new QLabel("Maximum Prompts Stored in History:", historyGroup));
    m_promptHistoryLimitSpin = new QSpinBox(historyGroup);
    m_promptHistoryLimitSpin->setRange(5, 1000);
    m_promptHistoryLimitSpin->setSingleStep(10);
    m_promptHistoryLimitSpin->setValue(behCfg.promptHistoryLimit);
    historyLay->addWidget(m_promptHistoryLimitSpin);
    historyLay->addStretch();
    promptsLay->addWidget(historyGroup);

    promptsLay->addWidget(promptsGroup, 1);
    tabs->addTab(promptsPage, "Prompts");

    m_webSearchSettings = new WebSearchSettingsWidget(webSearchManager, tabs);
    m_webSearchSettings->setConfig(webSearchManager ? webSearchManager->config() : cfgMgr.webSearchConfig());
    tabs->addTab(m_webSearchSettings, "Web Search");

    mainLay->addWidget(tabs, 1);

    auto* btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    mainLay->addWidget(btns);

    m_updatingProfileUi = true;
    QString activeName = cfgMgr.activeAiProfileName();
    int activeIdx = 0;
    for (int i = 0; i < m_profiles.size(); ++i) {
        m_profileCombo->addItem(m_profiles[i].profileName);
        if (m_profiles[i].profileName == activeName) activeIdx = i;
    }
    m_profileCombo->setCurrentIndex(activeIdx);
    m_currentProfileIndex = activeIdx;
    loadProfileIntoUi(m_profiles[activeIdx]);
    m_deleteProfileBtn->setEnabled(m_profiles.size() > 1);
    m_updatingProfileUi = false;

    m_currentPromptIndex = 0;
    m_promptActionCombo->setCurrentIndex(0);
    loadPromptIntoUi(0);

    m_autoFetchRetryTimer.setSingleShot(true);
    connect(&m_autoFetchRetryTimer, &QTimer::timeout, this, [this]() {
        triggerFetchModels(true);
    });

    connect(m_profileCombo, &QComboBox::currentIndexChanged, this, &AiPreferencesDialog::onProfileSelectionChanged);
    connect(m_newProfileBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onNewProfileClicked);
    connect(m_deleteProfileBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onDeleteProfileClicked);
    connect(m_resetProfilesBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onResetDefaultProfilesClicked);
    connect(m_backendCombo, &QComboBox::currentIndexChanged, this, &AiPreferencesDialog::onBackendChanged);
    connect(m_fetchBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onFetchModelsClicked);
    connect(m_applyModelPresetBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onApplyModelPresetClicked);
    connect(m_modelCombo, &QComboBox::currentTextChanged, this, &AiPreferencesDialog::onModelNameChanged);
    connect(m_forceNoThinkCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_reasoningEffortCombo->setEnabled(
            !checked && m_reasoningEffortCombo->count() > 1 &&
            m_reasoningEffortCombo->currentData().toString() != QStringLiteral("default"));
    });
    connect(m_ctxWindowSpin, &QSpinBox::valueChanged, this, [this](int) {
        if (m_updatingProfileUi) return;
        m_contextWindowSource = QStringLiteral("manual");
        AiConnectionConfig cfg = resultConfig();
        m_contextSourceLabel->setText(ModelPresets::contextSourceLabel(cfg));
    });
    connect(syncSyntaxExtBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onSyncSyntaxExtensionsClicked);

    connect(m_useLocalExecCheck, &QCheckBox::toggled, this, &AiPreferencesDialog::onUseLocalExecToggled);
    connect(m_browseLocalExecBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onBrowseLocalExecClicked);
    connect(m_browseLocalModelBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onBrowseLocalModelClicked);
    connect(browseGitButton, &QPushButton::clicked, this, &AiPreferencesDialog::onBrowseGitExecutableClicked);
    connect(m_startLocalExecBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onStartLocalExecClicked);
    connect(m_stopLocalExecBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onStopLocalExecClicked);
    connect(m_restartLocalExecBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onRestartLocalExecClicked);
    connect(m_localExecPathEdit, &QLineEdit::textChanged, this, [this](const QString&) {
        updateLocalExecProcessUi();
    });
    connect(m_localExecArgsEdit, &QLineEdit::textChanged, this, [this](const QString&) {
        updateLocalExecProcessUi();
    });

    auto& procMgr = LocalLlmProcessManager::instance();
    connect(&procMgr, &LocalLlmProcessManager::processStateChanged,
            this, &AiPreferencesDialog::onLocalProcessStateChanged);
    connect(&procMgr, &LocalLlmProcessManager::processFailure, this, [this](const QString& errText) {
        cancelAutoFetchModels();
        updateLocalExecProcessUi();
        if (isVisible()) {
            QMessageBox::warning(this, "Local LLM Process Error", errText);
        }
    });

    m_processPollTimer.setInterval(1200);
    connect(&m_processPollTimer, &QTimer::timeout, this, &AiPreferencesDialog::updateLocalExecProcessUi);
    m_processPollTimer.start();

    connect(m_promptActionCombo, &QComboBox::currentIndexChanged, this, &AiPreferencesDialog::onPromptSelectionChanged);
    connect(m_resetCurrentPromptBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onResetCurrentPromptClicked);
    connect(m_resetAllPromptsBtn, &QPushButton::clicked, this, &AiPreferencesDialog::onResetAllPromptsClicked);

    connect(btns, &QDialogButtonBox::accepted, this, [this]() {
        cancelAutoFetchModels();
        saveUiIntoCurrentProfile();
        saveUiIntoCurrentPrompt();
        accept();
    });
    connect(btns, &QDialogButtonBox::rejected, this, [this]() {
        cancelAutoFetchModels();
        reject();
    });

    connect(m_provider, &AiProvider::modelsFetched, this, [this](quint64 requestId, const QStringList& models) {
        if (requestId != m_modelsRequestId) return;
        m_fetchBtn->setEnabled(true);
        if (models.isEmpty()) {
            auto& procMgr = LocalLlmProcessManager::instance();
            const QString execPath = m_localExecPathEdit->text().trimmed();
            const bool localAlive = m_useLocalExecCheck->isChecked() && !execPath.isEmpty() &&
                                    (procMgr.isTransitioning() || procMgr.isExecutableRunning(execPath));
            if (localAlive) {
                if (m_autoFetchRetriesLeft > 0) {
                    --m_autoFetchRetriesLeft;
                    m_statusLabel->setStyleSheet("color: palette(link-visited);");
                    m_statusLabel->setText(
                        QString("Local process is running — waiting for HTTP port to become ready (retries left: %1)...")
                            .arg(m_autoFetchRetriesLeft));
                    m_autoFetchRetryTimer.start(2000);
                    return;
                }
                m_statusLabel->setStyleSheet("color: palette(link-visited);");
                m_statusLabel->setText("Local process is running, but HTTP port did not respond yet. Click 'Test / Fetch Models' to retry.");
                return;
            }
            m_autoFetchRetriesLeft = 0;
            m_statusLabel->setStyleSheet("color: palette(bright-text);");
            m_statusLabel->setText("No models returned or connection failed.");
            return;
        }

        m_autoFetchRetryTimer.stop();
        m_autoFetchRetriesLeft = 0;

        const QString prevModel = m_modelCombo->currentText().trimmed();
        m_updatingProfileUi = true;
        m_modelCombo->clear();
        m_modelCombo->addItems(models);
        if (!prevModel.isEmpty() && models.contains(prevModel)) {
            m_modelCombo->setCurrentText(prevModel);
        } else {
            m_modelCombo->setCurrentIndex(0);
        }
        const QString selectedModel = m_modelCombo->currentText().trimmed();
        if (!selectedModel.isEmpty()) {
            const ModelPreset preset = ModelPresets::forModel(selectedModel);
            const int presetIndex = m_modelPresetCombo->findData(preset.id);
            if (presetIndex >= 0) m_modelPresetCombo->setCurrentIndex(presetIndex);
            updateReasoningEffortOptions(
                selectedModel,
                prevModel == selectedModel ? m_thinkingCapabilities : QJsonObject{},
                m_reasoningEffortCombo->currentData().toString());
            if (m_contextWindowSource != QStringLiteral("manual")) {
                m_ctxWindowSpin->setValue(preset.contextWindow);
                m_contextWindowSource = QStringLiteral("name");
            }
        }
        m_updatingProfileUi = false;

        m_contextSourceLabel->setText(ModelPresets::contextSourceLabel(resultConfig()));
        saveUiIntoCurrentProfile();

        m_statusLabel->setStyleSheet("color: palette(link);");
        m_statusLabel->setText(QString("Connected! Found %1 model(s). Active model: %2")
                                   .arg(models.size())
                                   .arg(selectedModel.isEmpty() ? QStringLiteral("(none)") : selectedModel));
    });

    connect(m_provider, &AiProvider::modelContextDetected, this,
            [this](quint64 requestId, const QString& modelName, int contextWindow) {
                if (requestId != m_modelsRequestId || m_contextWindowSource == QStringLiteral("manual") ||
                    modelName != m_modelCombo->currentText().trimmed()) {
                    return;
                }
                m_updatingProfileUi = true;
                m_ctxWindowSpin->setValue(qBound(1024, contextWindow, 1048576));
                m_updatingProfileUi = false;
                m_contextWindowSource = QStringLiteral("api");
                const AiConnectionConfig cfg = resultConfig();
                m_contextSourceLabel->setText(ModelPresets::contextSourceLabel(cfg));
                saveUiIntoCurrentProfile();
                m_statusLabel->setStyleSheet("color: palette(link);");
                m_statusLabel->setText(QStringLiteral("Connected! Model: %1 | Context window detected via API: %2 tokens.")
                                           .arg(modelName)
                                           .arg(m_ctxWindowSpin->value()));
            });

    connect(m_provider, &AiProvider::modelThinkingDetected, this,
            [this](quint64 requestId, const QString& modelName, const QJsonObject& thinking) {
                if (requestId != m_modelsRequestId || modelName != m_modelCombo->currentText().trimmed()) return;
                updateReasoningEffortOptions(
                    modelName, thinking, m_reasoningEffortCombo->currentData().toString());
                saveUiIntoCurrentProfile();
            });

    updateLocalExecProcessUi();
}

void AiPreferencesDialog::cancelAutoFetchModels() {
    m_autoFetchRetryTimer.stop();
    m_autoFetchRetriesLeft = 0;
    m_waitingForLocalStartFetch = false;
}

void AiPreferencesDialog::triggerFetchModels(bool allowLocalRetries) {
    m_autoFetchRetryTimer.stop();
    const AiConnectionConfig cfg = resultConfig();
    if (cfg.endpointUrl.trimmed().isEmpty()) {
        m_fetchBtn->setEnabled(true);
        m_statusLabel->setStyleSheet("color: palette(bright-text);");
        m_statusLabel->setText("Endpoint URL is empty.");
        return;
    }

    auto& procMgr = LocalLlmProcessManager::instance();
    const QString execPath = m_localExecPathEdit->text().trimmed();
    const bool localAlive = m_useLocalExecCheck->isChecked() && !execPath.isEmpty() &&
                            (procMgr.isTransitioning() || procMgr.isExecutableRunning(execPath));
    if (allowLocalRetries && localAlive && m_autoFetchRetriesLeft <= 0) {
        m_autoFetchRetriesLeft = 60;
    } else if (!allowLocalRetries) {
        m_autoFetchRetriesLeft = 0;
    }

    m_fetchBtn->setEnabled(false);
    m_statusLabel->setStyleSheet("color: palette(link-visited);");
    m_statusLabel->setText(localAlive ? "Connecting to local LLM endpoint..." : "Connecting to endpoint...");
    m_modelsRequestId = m_provider->fetchAvailableModels(cfg);
}

void AiPreferencesDialog::loadProfileIntoUi(const AiConnectionConfig& cfg) {
    cancelAutoFetchModels();
    m_modelsRequestId = 0;
    m_fetchBtn->setEnabled(true);
    m_updatingProfileUi = true;
    m_backendCombo->setCurrentIndex(static_cast<int>(cfg.backend));
    m_endpointEdit->setText(cfg.endpointUrl);
    m_apiKeyEdit->setText(cfg.apiKey);
    m_modelCombo->setCurrentText(cfg.modelName);
    m_contextWindowSource = cfg.contextWindowSource;
    const ModelPreset detectedPreset = ModelPresets::forModel(cfg.modelName);
    const int presetIndex = m_modelPresetCombo->findData(detectedPreset.id);
    if (presetIndex >= 0) m_modelPresetCombo->setCurrentIndex(presetIndex);
    updateReasoningEffortOptions(cfg.modelName, cfg.thinkingCapabilities, cfg.reasoningEffort);
    m_contextSourceLabel->setText(ModelPresets::contextSourceLabel(cfg));
    m_tempSpin->setValue(cfg.temperature);
    m_topPSpin->setValue(cfg.topP);
    m_maxCodeTokensSpin->setValue(cfg.maxOutputCodeTokens);
    m_maxAgentTokensSpin->setValue(cfg.maxOutputAgentTokens);
    m_maxSummaryTokensSpin->setValue(cfg.maxOutputSummaryTokens);
    m_ctxWindowSpin->setValue(cfg.contextWindow);
    m_timeoutSpin->setValue(cfg.timeoutSec);
    m_summaryIntervalSpin->setValue(cfg.projectSummaryIntervalMin);

    m_useLocalExecCheck->setChecked(cfg.useLocalExecutable);
    m_localExecGroup->setVisible(cfg.useLocalExecutable);
    m_localExecPathEdit->setText(cfg.localExecutablePath);
    m_localExecArgsEdit->setText(cfg.localCommandLineArgs);

    m_statusLabel->clear();
    m_updatingProfileUi = false;
    updateLocalExecProcessUi();
}

void AiPreferencesDialog::updateReasoningEffortOptions(const QString& modelName,
                                                       const QJsonObject& thinkingCapabilities,
                                                       const QString& selectedEffort) {
    m_thinkingCapabilities = ModelPresets::thinkingCapabilities(modelName, thinkingCapabilities);
    const QString normalized = ModelPresets::normalizeReasoningEffort(
        m_thinkingCapabilities, selectedEffort);
    const QStringList levels = ModelPresets::thinkingLevels(m_thinkingCapabilities);

    m_reasoningEffortCombo->clear();
    for (const QString& level : levels) {
        QString label = level;
        label[0] = label[0].toUpper();
        if (level == QStringLiteral("xhigh")) label = QStringLiteral("Extra High (xhigh)");
        if (level == QStringLiteral("none")) label = QStringLiteral("None (no thinking)");
        m_reasoningEffortCombo->addItem(label, level);
    }

    bool supportsEnabled = false;
    bool supportsDisabled = false;
    for (const auto& value : m_thinkingCapabilities.value(QStringLiteral("values")).toArray()) {
        if (!value.isBool()) continue;
        supportsEnabled = supportsEnabled || value.toBool();
        supportsDisabled = supportsDisabled || !value.toBool();
    }

    if (!levels.isEmpty()) {
        if (m_reasoningEffortCombo->findData(QStringLiteral("none")) < 0) {
            m_reasoningEffortCombo->addItem(QStringLiteral("None (no thinking)"), QStringLiteral("none"));
        }
        m_reasoningEffortLabel->setText(QStringLiteral("Reasoning Effort:"));
        m_reasoningEffortCombo->setToolTip(
            QStringLiteral("Select the reasoning level saved for this model profile. None sends false when the model accepts boolean thinking, otherwise 'none'. "
                           "The global No Think option overrides this selection for every request."));
    } else if (supportsEnabled || supportsDisabled) {
        if (supportsEnabled) m_reasoningEffortCombo->addItem(QStringLiteral("Enabled"), QStringLiteral("true"));
        if (supportsDisabled) m_reasoningEffortCombo->addItem(QStringLiteral("Disabled (no thinking)"), QStringLiteral("false"));
        m_reasoningEffortLabel->setText(QStringLiteral("Thinking:"));
        m_reasoningEffortCombo->setToolTip(
            QStringLiteral("This model has a boolean thinking control: Enabled sends true and Disabled sends false. "
                           "Named effort levels are unavailable for this model. The global No Think option forces false."));
    } else {
        m_reasoningEffortLabel->setText(QStringLiteral("Thinking:"));
        m_reasoningEffortCombo->setToolTip(
            QStringLiteral("No thinking capabilities are known for this model. Fetch models to refresh Ollama metadata or select a model preset."));
    }

    if (m_reasoningEffortCombo->count() == 0) {
        m_reasoningEffortCombo->addItem(QStringLiteral("Model Default"), QStringLiteral("default"));
    }
    const int selectedIndex = m_reasoningEffortCombo->findData(normalized);
    m_reasoningEffortCombo->setCurrentIndex(qMax(0, selectedIndex));
    m_reasoningEffortCombo->setEnabled(
        m_reasoningEffortCombo->count() > 1 && normalized != QStringLiteral("default") &&
        (!m_forceNoThinkCheck || !m_forceNoThinkCheck->isChecked()));
}

void AiPreferencesDialog::saveUiIntoCurrentProfile() {
    if (m_currentProfileIndex < 0 || m_currentProfileIndex >= m_profiles.size()) return;
    AiConnectionConfig& dst = m_profiles[m_currentProfileIndex];
    dst.backend = static_cast<AiBackendType>(m_backendCombo->currentIndex());
    dst.endpointUrl = m_endpointEdit->text().trimmed();
    dst.apiKey = m_apiKeyEdit->text().trimmed();
    dst.modelName = m_modelCombo->currentText().trimmed();
    dst.temperature = m_tempSpin->value();
    dst.topP = m_topPSpin->value();
    dst.maxOutputCodeTokens = m_maxCodeTokensSpin->value();
    dst.maxOutputAgentTokens = m_maxAgentTokensSpin->value();
    dst.maxOutputSummaryTokens = m_maxSummaryTokensSpin->value();
    dst.contextWindow = m_ctxWindowSpin->value();
    dst.contextWindowSource = m_contextWindowSource;
    dst.timeoutSec = m_timeoutSpin->value();
    dst.projectSummaryIntervalMin = m_summaryIntervalSpin->value();

    dst.useLocalExecutable = m_useLocalExecCheck->isChecked();
    dst.localExecutablePath = m_localExecPathEdit->text().trimmed();
    dst.localCommandLineArgs = m_localExecArgsEdit->text().trimmed();
    dst.thinkingCapabilities = m_thinkingCapabilities;
    dst.reasoningEffort = m_reasoningEffortCombo->currentData().toString();
}

void AiPreferencesDialog::onUseLocalExecToggled(bool checked) {
    m_localExecGroup->setVisible(checked);
    if (!checked) cancelAutoFetchModels();
    updateLocalExecProcessUi();
}

void AiPreferencesDialog::onBrowseLocalExecClicked() {
    QString currentExec = m_localExecPathEdit->text().trimmed();
    QString startDir = ConfigManager::instance().resolveInitialDialogDir(currentExec);
#ifdef Q_OS_WIN
    QString filter = "Executables (*.exe *.bat *.cmd);;All Files (*)";
#else
    QString filter = "All Files (*)";
#endif
    QString path = QFileDialog::getOpenFileName(this, "Select Local LLM Executable", startDir, filter);
    if (path.isEmpty()) return;
    ConfigManager::instance().setLastDialogDir(path);
    m_localExecPathEdit->setText(QDir::toNativeSeparators(path));
}

QString AiPreferencesDialog::substituteModelIntoArgs(const QString& currentArgs,
                                                     const QString& modelFilePath,
                                                     const QString& execPath) {
    const QString nativeModel = QDir::toNativeSeparators(modelFilePath.trimmed());
    const QString quotedModel = nativeModel.contains(' ')
                                    ? QString("\"%1\"").arg(nativeModel)
                                    : nativeModel;
    QString args = currentArgs.trimmed();

    static const QRegularExpression rxPlaceholder(R"(\{model\})", QRegularExpression::CaseInsensitiveOption);
    if (rxPlaceholder.match(args).hasMatch()) {
        args.replace(rxPlaceholder, quotedModel);
        return args;
    }

    static const QRegularExpression rxExistingFlag(
        R"(((?:^|\s)(?:-m|--model)(?:\s+|=))(?:"[^"]*"|'[^']*'|[^\s]+))");
    auto m = rxExistingFlag.match(args);
    if (m.hasMatch()) {
        QString replacement = m.captured(1) + quotedModel;
        args.replace(m.capturedStart(), m.capturedLength(), replacement);
        return args;
    }

    if (args.endsWith("-m") || args.endsWith("--model")) {
        return args + " " + quotedModel;
    }

    const QString exeName = QFileInfo(execPath).fileName().toLower();
    const QString flag = exeName.contains("kobold") ? QStringLiteral("--model") : QStringLiteral("-m");
    if (args.isEmpty()) {
        return QString("%1 %2").arg(flag, quotedModel);
    }

    return QString("%1 %2 %3").arg(args, flag, quotedModel);
}

void AiPreferencesDialog::onBrowseLocalModelClicked() {
    QString startDir = ConfigManager::instance().resolveInitialDialogDir(m_localExecPathEdit->text().trimmed());
    QString filter = "LLM Model Files (*.gguf *.bin *.safetensors *.ggml *.pt *.pth *.onnx *.kobold);;All Files (*)";
    QString modelPath = QFileDialog::getOpenFileName(
        this, "Select Local Model File to Substitute into Command Line", startDir, filter);
    if (modelPath.isEmpty()) return;

    ConfigManager::instance().setLastDialogDir(modelPath);
    QString updatedArgs = substituteModelIntoArgs(
        m_localExecArgsEdit->text(), modelPath, m_localExecPathEdit->text());
    m_localExecArgsEdit->setText(updatedArgs);
}

void AiPreferencesDialog::onBrowseGitExecutableClicked() {
    const QString current = m_gitExecutablePathEdit->text().trimmed();
    const QString startDir = ConfigManager::instance().resolveInitialDialogDir(current);
#ifdef Q_OS_WIN
    const QString filter = QStringLiteral("Git Executable (git.exe);;Executables (*.exe);;All Files (*)");
#else
    const QString filter = QStringLiteral("All Files (*)");
#endif
    const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Select Git Executable"), startDir, filter);
    if (!path.isEmpty()) m_gitExecutablePathEdit->setText(QDir::toNativeSeparators(path));
}

void AiPreferencesDialog::onStartLocalExecClicked() {
    const QString execPath = m_localExecPathEdit->text().trimmed();
    const QString cliArgs = m_localExecArgsEdit->text().trimmed();
    if (execPath.isEmpty()) {
        QMessageBox::warning(this, "Local LLM Executable", "Please select a local executable file first.");
        return;
    }

    auto& procMgr = LocalLlmProcessManager::instance();
    qint64 activePid = 0;
    bool isExt = false;
    if (procMgr.isExecutableRunning(execPath, &activePid, &isExt)) {
        QMessageBox::information(
            this,
            "Already Running",
            QString("The local executable is already running (PID: %1%2).\n"
                    "Use 'Restart' if you want to relaunch it with new command-line parameters.")
                .arg(activePid)
                .arg(isExt ? ", launched externally in OS" : ""));
        updateLocalExecProcessUi();
        return;
    }

    saveUiIntoCurrentProfile();
    m_autoFetchRetryTimer.stop();
    m_autoFetchRetriesLeft = 60;
    m_waitingForLocalStartFetch = true;
    m_statusLabel->setStyleSheet("color: palette(link-visited);");
    m_statusLabel->setText("Starting local LLM process — will automatically fetch models once port opens...");
    procMgr.startProcess(execPath, cliArgs);
}

void AiPreferencesDialog::onStopLocalExecClicked() {
    cancelAutoFetchModels();
    m_modelsRequestId = 0;
    m_fetchBtn->setEnabled(true);
    m_statusLabel->clear();
    const QString execPath = m_localExecPathEdit->text().trimmed();
    LocalLlmProcessManager::instance().stopProcess(execPath);
}

void AiPreferencesDialog::onRestartLocalExecClicked() {
    const QString execPath = m_localExecPathEdit->text().trimmed();
    const QString cliArgs = m_localExecArgsEdit->text().trimmed();
    if (execPath.isEmpty()) {
        QMessageBox::warning(this, "Local LLM Executable", "Please select a local executable file first.");
        return;
    }
    saveUiIntoCurrentProfile();
    m_autoFetchRetryTimer.stop();
    m_autoFetchRetriesLeft = 60;
    m_waitingForLocalStartFetch = true;
    m_statusLabel->setStyleSheet("color: palette(link-visited);");
    m_statusLabel->setText("Restarting local LLM process — will automatically fetch models once port opens...");
    LocalLlmProcessManager::instance().restartProcess(execPath, cliArgs);
}

void AiPreferencesDialog::onLocalProcessStateChanged() {
    updateLocalExecProcessUi();

    auto& procMgr = LocalLlmProcessManager::instance();
    if (procMgr.isTransitioning()) return;

    const QString execPath = m_localExecPathEdit->text().trimmed();
    const bool running = m_useLocalExecCheck->isChecked() && !execPath.isEmpty() &&
                         procMgr.isExecutableRunning(execPath);

    if (m_waitingForLocalStartFetch) {
        m_waitingForLocalStartFetch = false;
        if (running) {
            m_autoFetchRetriesLeft = 60;
            m_statusLabel->setStyleSheet("color: palette(link-visited);");
            m_statusLabel->setText("Local process started — waiting for HTTP port to fetch models...");
            m_autoFetchRetryTimer.start(700);
        } else {
            cancelAutoFetchModels();
        }
    } else if (!running && (m_autoFetchRetryTimer.isActive() || m_autoFetchRetriesLeft > 0)) {
        cancelAutoFetchModels();
    }
}

void AiPreferencesDialog::updateLocalExecProcessUi() {
    if (!m_localExecGroup) return;

    auto& procMgr = LocalLlmProcessManager::instance();
    const auto tState = procMgr.transitionState();

    // Во время запуска/остановки/перезапуска показываем бегущий прогресс-бар (0, 0)
    if (tState != LocalLlmProcessManager::TransitionState::Idle) {
        m_localExecProgressBar->show();
        m_startLocalExecBtn->setEnabled(false);
        m_stopLocalExecBtn->setEnabled(false);
        m_restartLocalExecBtn->setEnabled(false);
        m_localExecStatusLabel->setStyleSheet("color: palette(link); font-weight: bold;");

        if (tState == LocalLlmProcessManager::TransitionState::Starting) {
            m_localExecStatusLabel->setText("Starting local LLM executable...");
        } else if (tState == LocalLlmProcessManager::TransitionState::Stopping) {
            m_localExecStatusLabel->setText("Stopping local LLM executable...");
        } else {
            m_localExecStatusLabel->setText("Restarting local LLM executable...");
        }
        return;
    }

    m_localExecProgressBar->hide();

    const QString execPath = m_localExecPathEdit->text().trimmed();
    const QString cliArgs = m_localExecArgsEdit->text().trimmed();
    const QString normExec = LocalLlmProcessManager::normalizeExecPath(execPath);
    const bool execExists = !normExec.isEmpty() && QFileInfo::exists(normExec) && QFileInfo(normExec).isFile();

    qint64 pid = 0;
    bool isExternal = false;
    const bool running = procMgr.isExecutableRunning(execPath, &pid, &isExternal);
    const bool managedRunning = procMgr.isManagedRunning();
    const bool otherManagedRunning = managedRunning && (!running || isExternal);
    const bool configChanged = procMgr.isRunningConfigModified(execPath, cliArgs);

    m_startLocalExecBtn->setEnabled(!running && !managedRunning && execExists);
    m_stopLocalExecBtn->setEnabled(running || managedRunning);
    m_restartLocalExecBtn->setEnabled((running || managedRunning) && execExists);

    if (otherManagedRunning) {
        m_restartLocalExecBtn->setText("Restart (Switch Executable)");
        m_localExecStatusLabel->setStyleSheet("color: palette(link-visited); font-weight: bold;");
        m_localExecStatusLabel->setText(
            QString("Another local LLM process is running (PID: %1): %2\n"
                    "Click 'Stop' to stop it or 'Restart' to switch to the selected executable.")
                .arg(procMgr.managedPid())
                .arg(QDir::toNativeSeparators(procMgr.launchedExecutablePath())));
    } else if (running) {
        if (configChanged) {
            m_restartLocalExecBtn->setText("Restart (Apply Changes)");
            m_localExecStatusLabel->setStyleSheet("color: palette(link-visited); font-weight: bold;");
            m_localExecStatusLabel->setText(
                QString("Running (PID: %1) — Executable or CLI args modified. Click 'Restart' to apply.")
                    .arg(pid));
        } else if (isExternal) {
            m_restartLocalExecBtn->setText("Restart");
            m_localExecStatusLabel->setStyleSheet("color: palette(link); font-weight: bold;");
            m_localExecStatusLabel->setText(
                QString("Already running in OS (PID: %1). Click 'Restart' to relaunch with current CLI args.")
                    .arg(pid));
        } else {
            m_restartLocalExecBtn->setText("Restart");
            m_localExecStatusLabel->setStyleSheet("color: palette(link); font-weight: bold;");
            m_localExecStatusLabel->setText(QString("Running (PID: %1)").arg(pid));
        }
    } else {
        m_restartLocalExecBtn->setText("Restart");
        if (execPath.isEmpty()) {
            m_localExecStatusLabel->setStyleSheet("color: palette(placeholder-text);");
            m_localExecStatusLabel->setText("Status: Stopped (select an executable file)");
        } else if (!execExists) {
            m_localExecStatusLabel->setStyleSheet("color: palette(bright-text); font-weight: bold;");
            m_localExecStatusLabel->setText("Status: Executable file not found on disk");
        } else {
            m_localExecStatusLabel->setStyleSheet("color: palette(placeholder-text);");
            m_localExecStatusLabel->setText("Status: Stopped (Ready to start)");
        }
    }
}

void AiPreferencesDialog::loadPromptIntoUi(int index) {
    if (index < 0 || index >= m_promptActionCombo->count()) return;
    m_updatingPromptUi = true;
    QString key = m_promptActionCombo->itemData(index).toString();
    QString text = m_promptTemplates[key].toString();
    if (text.isEmpty()) text = ConfigManager::defaultPromptTemplate(key);
    m_promptEdit->setPlainText(text);
    if (index < static_cast<int>(std::size(kPromptActions))) {
        m_promptHintLabel->setText(QString::fromLatin1(kPromptActions[index].hint));
    }
    m_updatingPromptUi = false;
}

void AiPreferencesDialog::saveUiIntoCurrentPrompt() {
    if (m_currentPromptIndex < 0 || m_currentPromptIndex >= m_promptActionCombo->count()) return;
    QString key = m_promptActionCombo->itemData(m_currentPromptIndex).toString();
    QString text = m_promptEdit->toPlainText().trimmed();
    m_promptTemplates[key] = text.isEmpty() ? ConfigManager::defaultPromptTemplate(key) : text;
}

void AiPreferencesDialog::onPromptSelectionChanged(int index) {
    if (m_updatingPromptUi || index < 0) return;
    saveUiIntoCurrentPrompt();
    m_currentPromptIndex = index;
    loadPromptIntoUi(index);
}

void AiPreferencesDialog::onResetCurrentPromptClicked() {
    if (m_currentPromptIndex < 0 || m_currentPromptIndex >= m_promptActionCombo->count()) return;
    QString key = m_promptActionCombo->itemData(m_currentPromptIndex).toString();
    QString def = ConfigManager::defaultPromptTemplate(key);
    m_promptTemplates[key] = def;
    m_updatingPromptUi = true;
    m_promptEdit->setPlainText(def);
    m_updatingPromptUi = false;
}

void AiPreferencesDialog::onResetAllPromptsClicked() {
    m_promptTemplates = ConfigManager::defaultPromptTemplates();
    loadPromptIntoUi(m_currentPromptIndex);
}

void AiPreferencesDialog::onProfileSelectionChanged(int index) {
    if (m_updatingProfileUi || index < 0 || index >= m_profiles.size()) return;
    saveUiIntoCurrentProfile();
    m_currentProfileIndex = index;
    loadProfileIntoUi(m_profiles[index]);
}

void AiPreferencesDialog::onNewProfileClicked() {
    saveUiIntoCurrentProfile();
    bool ok = false;
    QString name = QInputDialog::getText(this, "New AI Profile", "Profile name:", QLineEdit::Normal, "", &ok).trimmed();
    if (!ok || name.isEmpty()) return;

    for (const auto& p : m_profiles) {
        if (p.profileName.compare(name, Qt::CaseInsensitive) == 0) {
            QMessageBox::warning(this, "Duplicate Profile", "A profile with this name already exists.");
            return;
        }
    }

    AiConnectionConfig newProf = resultConfig();
    newProf.profileName = name;
    m_profiles.append(newProf);

    m_updatingProfileUi = true;
    m_profileCombo->addItem(name);
    int newIdx = m_profiles.size() - 1;
    m_profileCombo->setCurrentIndex(newIdx);
    m_currentProfileIndex = newIdx;
    m_deleteProfileBtn->setEnabled(m_profiles.size() > 1);
    m_updatingProfileUi = false;
}

void AiPreferencesDialog::onDeleteProfileClicked() {
    if (m_profiles.size() <= 1 || m_currentProfileIndex < 0) return;
    m_updatingProfileUi = true;
    m_profiles.removeAt(m_currentProfileIndex);
    m_profileCombo->removeItem(m_currentProfileIndex);
    m_currentProfileIndex = qBound(0, m_currentProfileIndex, static_cast<int>(m_profiles.size()) - 1);
    m_profileCombo->setCurrentIndex(m_currentProfileIndex);
    loadProfileIntoUi(m_profiles[m_currentProfileIndex]);
    m_deleteProfileBtn->setEnabled(m_profiles.size() > 1);
    m_updatingProfileUi = false;
}

void AiPreferencesDialog::onResetDefaultProfilesClicked() {
    m_updatingProfileUi = true;
    m_profiles = ConfigManager::defaultAiProfiles();
    m_profileCombo->clear();
    for (const auto& p : m_profiles) m_profileCombo->addItem(p.profileName);
    m_currentProfileIndex = 0;
    m_profileCombo->setCurrentIndex(0);
    loadProfileIntoUi(m_profiles[0]);
    m_deleteProfileBtn->setEnabled(m_profiles.size() > 1);
    m_updatingProfileUi = false;
}

void AiPreferencesDialog::onBackendChanged(int index) {
    if (m_updatingProfileUi) return;
    auto b = static_cast<AiBackendType>(index);
    QString url = m_endpointEdit->text().trimmed();
    if (b == AiBackendType::Ollama && (url.isEmpty() || url.contains(":5001")))
        m_endpointEdit->setText("http://127.0.0.1:11434");
    else if (b == AiBackendType::KoboldCpp && (url.isEmpty() || url.contains(":11434")))
        m_endpointEdit->setText("http://localhost:5001");
    else if (b == AiBackendType::OpenAiCompatible && (url.isEmpty() || url.contains(":11434") || url == "http://127.0.0.1:5001" || url == "http://localhost:5001"))
        m_endpointEdit->setText("http://localhost:5001/v1/");
}

void AiPreferencesDialog::onFetchModelsClicked() {
    m_autoFetchRetriesLeft = 60;
    triggerFetchModels(true);
}

void AiPreferencesDialog::onApplyModelPresetClicked() {
    ModelPreset preset = ModelPresets::byId(m_modelPresetCombo->currentData().toString());
    const ModelPreset modelSpecificPreset = ModelPresets::forModel(m_modelCombo->currentText());
    if (modelSpecificPreset.id == preset.id) preset = modelSpecificPreset;
    AiConnectionConfig cfg = resultConfig();
    ModelPresets::apply(cfg, preset);
    m_updatingProfileUi = true;
    m_tempSpin->setValue(cfg.temperature);
    m_topPSpin->setValue(cfg.topP);
    m_maxCodeTokensSpin->setValue(cfg.maxOutputCodeTokens);
    m_maxAgentTokensSpin->setValue(cfg.maxOutputAgentTokens);
    m_maxSummaryTokensSpin->setValue(cfg.maxOutputSummaryTokens);
    m_ctxWindowSpin->setValue(cfg.contextWindow);
    updateReasoningEffortOptions(m_modelCombo->currentText(), m_thinkingCapabilities, cfg.reasoningEffort);
    m_updatingProfileUi = false;
    m_contextWindowSource = cfg.contextWindowSource;
    m_contextSourceLabel->setText(ModelPresets::contextSourceLabel(cfg));
    m_statusLabel->setStyleSheet("color: palette(link);");
    m_statusLabel->setText(QStringLiteral("Applied %1. Use Test / Fetch Models to query context metadata.")
                               .arg(preset.displayName));
}

void AiPreferencesDialog::onModelNameChanged(const QString& modelName) {
    if (m_updatingProfileUi || modelName.trimmed().isEmpty()) return;
    m_thinkingCapabilities = {};
    const ModelPreset preset = ModelPresets::forModel(modelName);
    const int index = m_modelPresetCombo->findData(preset.id);
    if (index >= 0) m_modelPresetCombo->setCurrentIndex(index);
    onApplyModelPresetClicked();
}

void AiPreferencesDialog::onSyncSyntaxExtensionsClicked() {
    QStringList current = splitCommaSeparated(m_allowedExtensionsEdit->toPlainText());
    for (QString& e : current) {
        if (e.startsWith('.')) e.remove(0, 1);
        e = e.toLower();
    }
    const QStringList synExts = ConfigManager::instance().extensionsFromLoadedSyntaxes();
    for (const QString& ext : synExts) {
        if (!current.contains(ext, Qt::CaseInsensitive)) {
            current.append(ext);
        }
    }
    m_allowedExtensionsEdit->setPlainText(current.join(", "));
}

QStringList AiPreferencesDialog::splitCommaSeparated(const QString& text) {
    QString normalized = text;
    normalized.replace(';', ',');
    normalized.replace('\n', ',');
    QStringList out;
    for (QString part : normalized.split(',', Qt::SkipEmptyParts)) {
        part = part.trimmed();
        if (!part.isEmpty() && !out.contains(part, Qt::CaseInsensitive)) {
            out.append(part);
        }
    }
    return out;
}

QString AiPreferencesDialog::resultActiveProfileName() const {
    return m_profileCombo->currentText().trimmed();
}

AiConnectionConfig AiPreferencesDialog::resultConfig() const {
    return {
        m_profileCombo->currentText().trimmed(),
        static_cast<AiBackendType>(m_backendCombo->currentIndex()),
        m_endpointEdit->text().trimmed(),
        m_apiKeyEdit->text().trimmed(),
        m_modelCombo->currentText().trimmed(),
        m_tempSpin->value(),
        m_topPSpin->value(),
        m_maxCodeTokensSpin->value(),
        m_maxSummaryTokensSpin->value(),
        m_maxAgentTokensSpin->value(),
        m_ctxWindowSpin->value(),
        m_contextWindowSource,
        m_timeoutSpin->value(),
        m_summaryIntervalSpin->value(),
        m_useLocalExecCheck->isChecked(),
        m_localExecPathEdit->text().trimmed(),
        m_localExecArgsEdit->text().trimmed(),
        m_thinkingCapabilities,
        m_reasoningEffortCombo->currentData().toString()
    };
}

WebSearchConfig AiPreferencesDialog::resultWebSearchConfig() const {
    return m_webSearchSettings ? m_webSearchSettings->config() : WebSearchConfig{};
}

AiBehaviorConfig AiPreferencesDialog::resultBehavior() const {
    AiBehaviorConfig b;
    b.agentExecutionMode = static_cast<AgentExecutionMode>(
        m_agentExecutionModeCombo
            ? m_agentExecutionModeCombo->currentData().toInt()
            : static_cast<int>(AgentExecutionMode::ConfirmEachChange));
    b.responseLocale = m_localeCombo ? m_localeCombo->currentData().toString().trimmed() : QStringLiteral("default");
    if (b.responseLocale.isEmpty()) b.responseLocale = QStringLiteral("default");
    b.autoSummaryMode = static_cast<AutoSummaryMode>(m_autoSummaryModeCombo->currentData().toInt());
    b.includeDocumentSummaryInPrompt = m_useDocSummaryCheck->isChecked();
    b.includeProjectSummaryInPrompt = m_useProjSummaryCheck->isChecked();
    b.forceNoThinkInSystemPrompt = !m_forceNoThinkCheck || m_forceNoThinkCheck->isChecked();
    b.autoReviewResponses = m_autoReviewCheck && m_autoReviewCheck->isChecked();
    b.summaryUseSyntaxExtensions = m_useSyntaxExtensionsCheck->isChecked();
    b.summaryAllowedFilenames = splitCommaSeparated(m_allowedFilenamesEdit->text());
    for (QString ext : splitCommaSeparated(m_allowedExtensionsEdit->toPlainText())) {
        if (ext.startsWith("*.")) ext = ext.mid(2);
        else if (ext.startsWith('.')) ext = ext.mid(1);
        ext = ext.toLower().trimmed();
        if (!ext.isEmpty() && !b.summaryAllowedExtensions.contains(ext))
            b.summaryAllowedExtensions.append(ext);
    }
    b.summaryIgnoredDirs = splitCommaSeparated(m_ignoredDirsEdit->toPlainText());
    b.gitExecutablePath = m_gitExecutablePathEdit->text().trimmed();
    b.promptHistoryLimit = m_promptHistoryLimitSpin ? m_promptHistoryLimitSpin->value() : 50;
    b.projectCustomPromptContextMode = static_cast<ProjectCustomPromptContextMode>(
        m_projCustomPromptCtxCombo
            ? m_projCustomPromptCtxCombo->currentData().toInt()
            : static_cast<int>(ProjectCustomPromptContextMode::ProjectSummaryOnly));
    b.autoStartLocalExecutable = m_autoStartLocalExecCheck && m_autoStartLocalExecCheck->isChecked();
    return b;
}
