// src/ui/MainWindowAi.cpp
#include "MainWindow.h"
#include "../syntax/ColorScheme.h"
#include "ContextInspectorDock.h"
#include "AiPreferencesDialog.h"
#include "RecursiveSummaryDialog.h"
#include "AgentDock.h"
#include "AgentSessionBrowserDialog.h"
#include "AgentTaskWizard.h"
#include "GitReviewDialog.h"
#include "ProjectPromptResultDialog.h"
#include "PromptEnhancer.h"
#include "SkillSelectionComboBox.h"
#include "../core/ConfigManager.h"
#include "../core/ModelPresets.h"
#include "../core/ProjectManager.h"
#include "../core/SkillRegistry.h"
#include "../editor/EditorTabWidget.h"
#include "../editor/SafeTextEdit.h"
#include "../ai/AiProvider.h"
#include "../ai/AiTaskQueue.h"
#include "../ai/SummaryWorker.h"
#include "../ai/ContextBroker.h"
#include "../agent/AgentSession.h"
#include "../agent/WorkspaceTools.h"
#include "../web/WebSearchManager.h"
#include "../web/WebPageFetcher.h"
#include "../web/WebPromptCoordinator.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QPushButton>
#include <QRadialGradient>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QThreadPool>
#include <QVBoxLayout>

namespace {
bool clampOutputLimitsForContextWindow(AiConnectionConfig& cfg) {
    const int safeMaxCode = qBound(512, cfg.contextWindow / 2, 16384);
    const int safeMaxAgent = qBound(256, cfg.contextWindow / 4, 8192);
    const int safeMaxSummary = qBound(256, cfg.contextWindow / 4, 4096);

    const int nextCode = qMin(cfg.maxOutputCodeTokens, safeMaxCode);
    const int nextAgent = qMin(cfg.maxOutputAgentTokens, safeMaxAgent);
    const int nextSummary = qMin(cfg.maxOutputSummaryTokens, safeMaxSummary);

    const bool changed = (nextCode != cfg.maxOutputCodeTokens) ||
                         (nextAgent != cfg.maxOutputAgentTokens) ||
                         (nextSummary != cfg.maxOutputSummaryTokens);
    cfg.maxOutputCodeTokens = nextCode;
    cfg.maxOutputAgentTokens = nextAgent;
    cfg.maxOutputSummaryTokens = nextSummary;
    return changed;
}

bool isValidProjectRelativePath(const QString& relPath) {
    const QString clean = QDir::cleanPath(relPath.trimmed()).replace('\\', '/');
    if (clean.isEmpty() || clean == QStringLiteral(".") || clean == QStringLiteral("..") ||
        clean.startsWith(QStringLiteral("../")) || clean.startsWith('/') ||
        QDir::isAbsolutePath(relPath)) {
        return false;
    }
    return true;
}

bool hasSubstantiveAgentAnswer(const QString& answer, const QString& status) {
    if (status == QStringLiteral("cancelled")) return false;
    return !answer.trimmed().isEmpty();
}
} // namespace

QIcon MainWindow::createStatusLampIcon(const QColor& fillColor, const QColor& glowColor) {
    QIcon icon;
    for (int sz : {14, 16, 20}) {
        QPixmap px(sz, sz);
        px.fill(Qt::transparent);
        QPainter p(&px);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QPointF center(sz * 0.5, sz * 0.5);
        const double radius = sz * 0.34;

        // Внешнее свечение лампы
        QRadialGradient glow(center, sz * 0.48);
        QColor g0 = glowColor;
        g0.setAlpha(150);
        QColor g1 = glowColor;
        g1.setAlpha(0);
        glow.setColorAt(0.0, g0);
        glow.setColorAt(1.0, g1);
        p.setPen(Qt::NoPen);
        p.setBrush(glow);
        p.drawEllipse(center, sz * 0.48, sz * 0.48);

        // Основной корпус лампы с бликом
        QRadialGradient lampGrad(QPointF(center.x() - radius * 0.3, center.y() - radius * 0.3), radius * 1.3);
        lampGrad.setColorAt(0.0, fillColor.lighter(135));
        lampGrad.setColorAt(0.7, fillColor);
        lampGrad.setColorAt(1.0, fillColor.darker(130));

        p.setPen(QPen(QColor(25, 26, 36, 200), 1.0));
        p.setBrush(lampGrad);
        p.drawEllipse(center, radius, radius);

        icon.addPixmap(px);
    }
    return icon;
}

void MainWindow::setLlmConnectionState(LlmConnectionState state,
                                       const QString& statusText,
                                       const QString& toolTipText) {
    m_llmConnState = state;
    if (!m_llmConnStatusBtn) return;

    const QIcon grayLamp = createStatusLampIcon(ColorScheme::semanticColor(SemanticColor::Muted),
                                                ColorScheme::semanticColor(SemanticColor::Muted));
    const QIcon yellowLamp = createStatusLampIcon(ColorScheme::semanticColor(SemanticColor::Warning),
                                                  ColorScheme::semanticColor(SemanticColor::Warning));
    const QIcon greenLamp = createStatusLampIcon(ColorScheme::semanticColor(SemanticColor::Success),
                                                 ColorScheme::semanticColor(SemanticColor::Success));

    const auto& cfg = ConfigManager::instance().aiConfig();
    if (state == LlmConnectionState::Connected) {
        m_llmConnStatusBtn->setIcon(greenLamp);
        m_llmConnStatusBtn->setStyleSheet("QPushButton { color: palette(link); font-weight: bold; }");
        m_llmConnStatusBtn->setText(statusText.isEmpty() ? "LLM: Connected" : statusText);
        m_llmConnStatusBtn->setToolTip(
            toolTipText.isEmpty()
                ? QString("Connected to LLM (%1 — %2)\nClick to re-test connection.")
                      .arg(cfg.profileName, cfg.endpointUrl)
                : toolTipText);
    } else if (state == LlmConnectionState::Connecting) {
        m_llmConnStatusBtn->setIcon(yellowLamp);
        m_llmConnStatusBtn->setStyleSheet("QPushButton { color: palette(link-visited); font-weight: bold; }");
        m_llmConnStatusBtn->setText(statusText.isEmpty() ? "LLM: Connecting..." : statusText);
        m_llmConnStatusBtn->setToolTip(
            toolTipText.isEmpty()
                ? QString("Testing connection / waiting for LLM port (%1 — %2)...\n"
                          "Task queue is paused until connection turns green.")
                      .arg(cfg.profileName, cfg.endpointUrl)
                : toolTipText);
    } else {
        m_llmConnStatusBtn->setIcon(grayLamp);
        m_llmConnStatusBtn->setStyleSheet("QPushButton { color: palette(placeholder-text); }");
        m_llmConnStatusBtn->setText(statusText.isEmpty() ? "LLM: Disconnected" : statusText);
        m_llmConnStatusBtn->setToolTip(
            toolTipText.isEmpty()
                ? QString("No connection to LLM (%1 — %2).\n"
                          "Task queue is paused. Click to retry Test / Fetch.")
                      .arg(cfg.profileName, cfg.endpointUrl)
                : toolTipText);
    }
}

void MainWindow::refreshProfileSelectors() {
    m_updatingProfileCombos = true;
    const auto profiles = ConfigManager::instance().aiProfiles();
    const QString activeName = ConfigManager::instance().activeAiProfileName();

    auto populateCombo = [&](QComboBox* combo) {
        if (!combo) return;
        combo->blockSignals(true);
        combo->clear();
        int activeIdx = 0;
        for (int i = 0; i < profiles.size(); ++i) {
            combo->addItem(profiles[i].profileName, profiles[i].profileName);
            if (profiles[i].profileName == activeName) {
                activeIdx = i;
            }
        }
        combo->setCurrentIndex(activeIdx);
        combo->blockSignals(false);
    };

    populateCombo(m_toolbarProfileCombo);
    populateCombo(m_statusProfileCombo);
    m_updatingProfileCombos = false;
}

void MainWindow::onQuickProfileSelected(int index) {
    if (m_updatingProfileCombos || index < 0) return;

    auto* senderCombo = qobject_cast<QComboBox*>(sender());
    if (!senderCombo) return;

    const QString selectedProfileName = senderCombo->itemData(index).toString().trimmed();
    if (selectedProfileName.isEmpty()) return;

    auto& cfgMgr = ConfigManager::instance();
    if (cfgMgr.activeAiProfileName() == selectedProfileName) return;

    cfgMgr.setActiveAiProfile(selectedProfileName);
    refreshProfileSelectors();

    // Если включён автозапуск локальной LLM — останавливаем процесс старого профиля и запускаем новый
    if (cfgMgr.aiBehavior().autoStartLocalExecutable) {
        LocalLlmProcessManager::instance().syncWithProfile(cfgMgr.aiConfig(), true);
    }

    // Автоматически запускаем Test / Fetch для нового профиля (очередь ждёт зелёной лампы)
    startLlmConnectionCheck(true);

    m_inspectorDock->refreshDisplay();
    statusBar()->showMessage(QString("Switched AI Profile to '%1' — testing connection...").arg(selectedProfileName), 4000);
}

void MainWindow::startLlmConnectionCheck(bool allowLocalStartupRetries) {
    m_llmConnectRetryTimer.stop();
    m_llmProbeRequestId = 0;

    // Пока соединение не подтверждено, очередь не должна молотить вхолостую
    m_taskQueue->setLlmConnected(false);

    const auto cfg = ConfigManager::instance().aiConfig();
    auto& procMgr = LocalLlmProcessManager::instance();

    const bool hasLocalExec = cfg.useLocalExecutable && !cfg.localExecutablePath.trimmed().isEmpty();
    const bool localStartingOrRunning = hasLocalExec &&
                                        (allowLocalStartupRetries ||
                                         procMgr.isTransitioning() ||
                                         procMgr.isExecutableRunning(cfg.localExecutablePath));

    // Локальная LLM может долго загружать веса в память (до ~90-120 секунд) до открытия HTTP-порта
    m_llmConnectRetriesLeft = localStartingOrRunning ? 60 : 0;

    if (procMgr.transitionState() == LocalLlmProcessManager::TransitionState::Stopping) {
        setLlmConnectionState(LlmConnectionState::Disconnected, "LLM: Stopping...");
        return;
    }

    if (procMgr.transitionState() == LocalLlmProcessManager::TransitionState::Starting ||
        procMgr.transitionState() == LocalLlmProcessManager::TransitionState::Restarting) {
        setLlmConnectionState(LlmConnectionState::Connecting, "LLM: Starting Local Process...");
        m_llmConnectRetryTimer.start(1500);
        return;
    }

    setLlmConnectionState(LlmConnectionState::Connecting, "LLM: Connecting...");
    probeLlmConnectionNow();
}

void MainWindow::probeLlmConnectionNow() {
    m_llmConnectRetryTimer.stop();
    const auto cfg = ConfigManager::instance().aiConfig();

    if (cfg.endpointUrl.trimmed().isEmpty()) {
        setLlmConnectionState(LlmConnectionState::Disconnected, "LLM: Disconnected");
        m_taskQueue->setLlmConnected(false);
        return;
    }

    setLlmConnectionState(LlmConnectionState::Connecting, "LLM: Connecting...");
    m_llmProbeRequestId = m_aiProvider->fetchAvailableModels(cfg);
}

void MainWindow::onModelsFetchedForStatus(quint64 requestId, const QStringList& models) {
    if (requestId != m_llmProbeRequestId) return;

    if (!models.isEmpty()) {
        m_llmConnectRetryTimer.stop();
        m_llmConnectRetriesLeft = 0;

        auto cfg = ConfigManager::instance().aiConfig();
        bool configModified = false;

        QString resolvedModel = cfg.modelName.trimmed();
        if (resolvedModel.isEmpty() || !models.contains(resolvedModel)) {
            resolvedModel = models.first().trimmed();
            if (!resolvedModel.isEmpty() && cfg.modelName != resolvedModel) {
                cfg.modelName = resolvedModel;
                configModified = true;
            }
        }

        if (cfg.contextWindowSource != QStringLiteral("manual") && !resolvedModel.isEmpty()) {
            const ModelPreset detected = ModelPresets::forModel(resolvedModel);
            if (cfg.contextWindow != detected.contextWindow ||
                cfg.contextWindowSource != QStringLiteral("name")) {
                cfg.contextWindow = detected.contextWindow;
                cfg.contextWindowSource = QStringLiteral("name");
                configModified = true;
            }
            if (clampOutputLimitsForContextWindow(cfg)) {
                configModified = true;
            }
        }

        if (configModified) {
            ConfigManager::instance().setAiConfig(cfg);
        }

        QString labelModel = resolvedModel;
        if (labelModel.length() > 24) {
            labelModel = labelModel.left(22) + "..";
        }

        setLlmConnectionState(
            LlmConnectionState::Connected,
            QString("LLM: Connected (%1)").arg(labelModel),
            QString("Connected to %1 (%2)\nAvailable models: %3\nActive model: %4\nClick to re-test connection.")
                .arg(cfg.profileName, cfg.endpointUrl)
                .arg(models.size())
                .arg(resolvedModel));

        // Зелёная лампа — разрешаем очереди обрабатывать задачи
        m_taskQueue->setLlmConnected(true);
        return;
    }

    // Если список моделей пуст (порт ещё не отвечает или ошибка соединения):
    // проверяем, не загружается ли сейчас локальный исполняемый файл LLM
    const auto cfg = ConfigManager::instance().aiConfig();
    auto& procMgr = LocalLlmProcessManager::instance();
    const bool localAlive = cfg.useLocalExecutable &&
                            !cfg.localExecutablePath.trimmed().isEmpty() &&
                            (procMgr.isTransitioning() || procMgr.isExecutableRunning(cfg.localExecutablePath));

    if (m_llmConnectRetriesLeft > 0 && localAlive) {
        --m_llmConnectRetriesLeft;
        setLlmConnectionState(
            LlmConnectionState::Connecting,
            "LLM: Waiting for local port...",
            QString("Local LLM process is running, waiting for HTTP server (%1) to become ready...\n"
                    "Remaining automatic retries: %2")
                .arg(cfg.endpointUrl)
                .arg(m_llmConnectRetriesLeft));
        m_llmConnectRetryTimer.start(2000);
        return;
    }

    m_llmConnectRetryTimer.stop();
    m_llmConnectRetriesLeft = 0;
    m_taskQueue->setLlmConnected(false);
    setLlmConnectionState(LlmConnectionState::Disconnected, "LLM: Disconnected");
}

void MainWindow::onModelContextDetected(quint64 requestId, const QString& modelName, int contextWindow) {
    if (requestId != m_llmProbeRequestId) return;
    auto& configManager = ConfigManager::instance();
    AiConnectionConfig cfg = configManager.aiConfig();
    const QString expectedModel = cfg.modelName.trimmed();
    if ((!expectedModel.isEmpty() && modelName != expectedModel) ||
        cfg.contextWindowSource == QStringLiteral("manual")) return;

    const int boundedContext = qBound(1024, contextWindow, 1048576);
    bool configModified = (cfg.contextWindow != boundedContext) ||
                          (cfg.contextWindowSource != QStringLiteral("api"));
    cfg.contextWindow = boundedContext;
    cfg.contextWindowSource = QStringLiteral("api");
    if (clampOutputLimitsForContextWindow(cfg)) {
        configModified = true;
    }
    if (configModified) {
        configManager.setAiConfig(cfg);
    }
}

void MainWindow::onLocalLlmProcessStateChanged() {
    auto& procMgr = LocalLlmProcessManager::instance();
    const auto tState = procMgr.transitionState();
    const auto cfg = ConfigManager::instance().aiConfig();

    if (tState == LocalLlmProcessManager::TransitionState::Starting ||
        tState == LocalLlmProcessManager::TransitionState::Restarting) {
        m_llmConnectRetryTimer.stop();
        m_llmProbeRequestId = 0;
        m_taskQueue->setLlmConnected(false);
        m_llmConnectRetriesLeft = 60;
        setLlmConnectionState(LlmConnectionState::Connecting, "LLM: Starting Local Process...");
        return;
    }

    if (tState == LocalLlmProcessManager::TransitionState::Stopping) {
        m_llmConnectRetryTimer.stop();
        m_llmProbeRequestId = 0;
        m_llmConnectRetriesLeft = 0;
        m_taskQueue->setLlmConnected(false);
        setLlmConnectionState(LlmConnectionState::Disconnected, "LLM: Stopping...");
        return;
    }

    // Переход завершён (Idle): проверяем, запущен ли процесс
    if (cfg.useLocalExecutable && !cfg.localExecutablePath.trimmed().isEmpty()) {
        if (procMgr.isExecutableRunning(cfg.localExecutablePath)) {
            if (m_llmConnState != LlmConnectionState::Connected) {
                startLlmConnectionCheck(true);
            }
        } else {
            m_llmConnectRetryTimer.stop();
            m_llmProbeRequestId = 0;
            m_llmConnectRetriesLeft = 0;
            m_taskQueue->setLlmConnected(false);
            setLlmConnectionState(LlmConnectionState::Disconnected, "LLM: Disconnected");
        }
    }
}

void MainWindow::rebuildSingleFileSummary(const QString& filePath,
                                          bool checkLimits,
                                          int maxTokensOverride,
                                          int ctxWindowOverride) {
    if (filePath.isEmpty()) return;
    QByteArray content;
    if (auto* ed = m_tabWidget->findEditorByPath(filePath)) {
        content = ed->toPlainText().toUtf8();
    } else {
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly)) return;
        content = f.readAll();
    }
    if (content.trimmed().isEmpty()) return;

    const auto& cfg = ConfigManager::instance().aiConfig();
    int maxTokens = maxTokensOverride > 0 ? maxTokensOverride : cfg.maxOutputSummaryTokens;
    int ctxWindow = ctxWindowOverride > 0 ? ctxWindowOverride : cfg.contextWindow;

    Q_UNUSED(checkLimits)
    const QString relPath = m_projectMgr->toRelativePath(filePath);
    const QString ownerSub = m_projectMgr->owningProjectRelPathForFile(relPath);
    const ContextPreparation base = ContextBroker::prepare(
        m_projectMgr->buildInheritedInstructionContext(ownerSub), {},
        ConfigManager::instance().fileSummaryPromptTemplate(filePath, m_projectMgr->projectMode()),
        ctxWindow, maxTokens);
    if (!base.fits) {
        QMessageBox::warning(this, QStringLiteral("Summary Context"), base.error);
        return;
    }

    m_summaryWorker->forceRebuildFileSummary(filePath, content, maxTokens, ctxWindow);
}

int MainWindow::enqueueBatchFilesWithProgress(const QStringList& files,
                                              const QString& titlePrefix,
                                              int* outMaxTokens,
                                              int* outCtxWindow) {
    if (files.isEmpty()) return 0;

    QProgressDialog progress(
        QString("Reading %1 selected file(s)...").arg(files.size()),
        "Cancel",
        0,
        files.size(),
        this);
    progress.setWindowTitle(titlePrefix);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(200);
    progress.setMinimumWidth(420);

    const auto openBuffers = collectOpenEditorBuffers();
    QVector<BatchFileSummaryItem> batchItems;
    batchItems.reserve(files.size());

    QString largestPath;
    QByteArray largestContent;

    for (int i = 0; i < files.size(); ++i) {
        if ((i % 15) == 0 || i + 1 == files.size()) {
            progress.setValue(i);
            progress.setLabelText(
                QString("Reading project files (%1 / %2)...\n%3")
                    .arg(i + 1)
                    .arg(files.size())
                    .arg(m_projectMgr->toRelativePath(files[i])));
            QApplication::processEvents();
            if (progress.wasCanceled()) {
                statusBar()->showMessage("Summary scheduling cancelled.", 3000);
                return 0;
            }
        }

        const QString abs = QFileInfo(files[i]).absoluteFilePath();
        QByteArray raw;
        if (openBuffers.contains(abs)) {
            raw = openBuffers.value(abs).toUtf8();
        } else {
            QFile f(abs);
            if (f.open(QIODevice::ReadOnly)) {
                raw = f.readAll();
            }
        }
        if (raw.trimmed().isEmpty()) continue;

        if (raw.size() > largestContent.size()) {
            largestContent = raw;
            largestPath = abs;
        }
        batchItems.append({abs, std::move(raw)});
    }
    progress.setValue(files.size());

    if (batchItems.isEmpty()) return 0;

    const auto& cfg = ConfigManager::instance().aiConfig();
    int maxTokens = cfg.maxOutputSummaryTokens;
    int ctxWindow = cfg.contextWindow;

    if (!largestPath.isEmpty()) {
        const QString relPath = m_projectMgr->toRelativePath(largestPath);
        const QString ownerSub = m_projectMgr->owningProjectRelPathForFile(relPath);
        const ContextPreparation base = ContextBroker::prepare(
            m_projectMgr->buildInheritedInstructionContext(ownerSub), {},
            ConfigManager::instance().fileSummaryPromptTemplate(largestPath, m_projectMgr->projectMode()),
            ctxWindow, maxTokens);
        if (!base.fits) {
            QMessageBox::warning(this, titlePrefix, base.error);
            return 0;
        }
    }

    if (outMaxTokens) *outMaxTokens = maxTokens;
    if (outCtxWindow) *outCtxWindow = ctxWindow;

    return m_summaryWorker->scheduleFileSummariesBatch(batchItems, maxTokens, ctxWindow);
}

void MainWindow::clearSingleFileSummary(const QString& filePath) {
    if (filePath.isEmpty()) return;
    QString relPath = m_projectMgr->toRelativePath(filePath);
    m_taskQueue->cancelFileSummaryTask(relPath);

    QString sha256;
    if (auto* ed = m_tabWidget->findEditorByPath(filePath)) {
        sha256 = ProjectManager::computeSha256(ed->toPlainText().toUtf8());
    } else {
        QFile f(filePath);
        if (f.open(QIODevice::ReadOnly)) {
            sha256 = ProjectManager::computeSha256(f.readAll());
        }
    }
    m_projectMgr->clearFileSummary(filePath, sha256);
    statusBar()->showMessage("File summary cleared (marked as created & empty).", 3000);
}

void MainWindow::removeSingleFileSummary(const QString& filePath) {
    if (filePath.isEmpty()) return;
    QString relPath = m_projectMgr->toRelativePath(filePath);
    m_taskQueue->cancelFileSummaryTask(relPath);
    m_inspectorDock->resetLiveSummary(relPath, false);
    m_projectMgr->removeFileSummary(filePath);
    statusBar()->showMessage("File summary removed: " + relPath, 3000);
}

void MainWindow::continueSingleFileSummary(const QString& filePath) {
    if (filePath.isEmpty()) return;
    QByteArray content;
    if (auto* ed = m_tabWidget->findEditorByPath(filePath)) {
        content = ed->toPlainText().toUtf8();
    } else {
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly)) return;
        content = f.readAll();
    }
    if (content.trimmed().isEmpty()) return;
    m_summaryWorker->continueFileSummary(filePath, content);
    statusBar()->showMessage("Continuing file summary generation...", 3000);
}

QMap<QString, QString> MainWindow::collectOpenEditorBuffers() const {
    QMap<QString, QString> buffers;
    for (int i = 0; i < m_tabWidget->count(); ++i) {
        if (auto* ed = m_tabWidget->editorAt(i); ed && !ed->filePath().isEmpty()) {
            buffers.insert(QFileInfo(ed->filePath()).absoluteFilePath(), ed->toPlainText());
        }
    }
    return buffers;
}

int MainWindow::roundUpTokenStep(int needed, int maxCap) {
    static constexpr int kSteps[] = {
        1024, 2048, 4096, 8192, 12288, 16384, 24576, 32768,
        49152, 65536, 98304, 131072, 196608, 262144, 524288, 1048576
    };
    for (int step : kSteps) {
        if (step >= needed && step <= maxCap) return step;
    }
    int aligned = ((needed + 4095) / 4096) * 4096;
    return qBound(1024, aligned, maxCap);
}

bool MainWindow::verifyAndAdjustContextLimits(const QString& taskTitle,
                                              const QString& systemPrompt,
                                              const QString& userPrompt,
                                              int minRecommendedOutputTokens,
                                              bool isSummaryTask,
                                              int& inOutMaxOutputTokens,
                                              int& inOutContextWindow) {
    const int promptChars = systemPrompt.length() + userPrompt.length();
    const int effectivePromptTokens = ContextBroker::estimateMessagesTokens(systemPrompt, {}, userPrompt);

    const int maxOutCap = isSummaryTask ? 65536 : 262144;
    const int minOutNeeded = qBound(64, minRecommendedOutputTokens, maxOutCap);
    const bool outputLimitTooSmall = (inOutMaxOutputTokens < minOutNeeded);

    const int activeOutputReserve = qMax(minOutNeeded, inOutMaxOutputTokens);
    const int requiredContextTokens = effectivePromptTokens + activeOutputReserve;
    const bool contextTooSmall = (requiredContextTokens > inOutContextWindow);

    if (!contextTooSmall && !outputLimitTooSmall) {
        return true;
    }

    const int suggestedMaxOut = outputLimitTooSmall
                                    ? roundUpTokenStep(minOutNeeded, maxOutCap)
                                    : inOutMaxOutputTokens;
    const int neededCtxWithSuggestedOut = effectivePromptTokens + qMax(minOutNeeded, suggestedMaxOut);
    const int suggestedCtxWindow = contextTooSmall
                                       ? qMax(inOutContextWindow, roundUpTokenStep(neededCtxWithSuggestedOut, 1048576))
                                       : inOutContextWindow;

    QDialog dlg(this);
    dlg.setWindowTitle("Context Window & Token Limit Check — " + taskTitle);
    dlg.setMinimumWidth(540);
    auto* mainLay = new QVBoxLayout(&dlg);

    QString problemDesc;
    if (contextTooSmall && outputLimitTooSmall) {
        problemDesc = "The estimated prompt and output size exceed both the configured <b>Context Window</b> "
                      "and <b>Max Output Tokens</b>.";
    } else if (contextTooSmall) {
        problemDesc = "The estimated prompt and response reserve exceed the configured <b>Context Window</b> "
                      "(the LLM may truncate the prompt or fail to generate a full response).";
    } else {
        problemDesc = "The configured <b>Max Output Tokens</b> limit is smaller than the recommended output reserve "
                      "for this task (the response may be cut off mid-generation).";
    }

    auto* infoLbl = new QLabel(
        QString("<div style='line-height:1.45;'>"
                "%1<br><br>"
                "• <b>Estimated Input Prompt:</b> ~%2 tokens (%3 chars)<br>"
                "• <b>Recommended Output Reserve:</b> ~%4 tokens<br>"
                "• <b>Estimated Required Context:</b> ~%5 tokens<br>"
                "• <b>Current Context Window:</b> <span style='color:%6; font-weight:bold;'>%7 tokens</span><br>"
                "• <b>Current Max Output Tokens:</b> <span style='color:%8; font-weight:bold;'>%9 tokens</span>"
                "</div>")
            .arg(problemDesc)
            .arg(effectivePromptTokens)
            .arg(promptChars)
            .arg(minOutNeeded)
            .arg(neededCtxWithSuggestedOut)
            .arg(contextTooSmall ? ColorScheme::semanticColor(SemanticColor::Error).name()
                                  : ColorScheme::semanticColor(SemanticColor::Success).name())
            .arg(inOutContextWindow)
            .arg(outputLimitTooSmall ? ColorScheme::semanticColor(SemanticColor::Error).name()
                                  : ColorScheme::semanticColor(SemanticColor::Success).name())
            .arg(inOutMaxOutputTokens),
        &dlg);
    infoLbl->setWordWrap(true);
    mainLay->addWidget(infoLbl);

    auto* adjGroup = new QGroupBox("Adjust Context Window / Output Token Limits", &dlg);
    auto* form = new QFormLayout(adjGroup);

    auto* ctxSpin = new QSpinBox(adjGroup);
    ctxSpin->setRange(1024, 1048576);
    ctxSpin->setSingleStep(4096);
    ctxSpin->setValue(suggestedCtxWindow);

    auto* outSpin = new QSpinBox(adjGroup);
    outSpin->setRange(64, maxOutCap);
    outSpin->setSingleStep(isSummaryTask ? 256 : 1024);
    outSpin->setValue(suggestedMaxOut);

    form->addRow("New Context Window (tokens):", ctxSpin);
    form->addRow(isSummaryTask ? "New Max Summary Tokens:" : "New Max Output Code Tokens:", outSpin);

    const auto activeProfName = ConfigManager::instance().activeAiProfileName();
    auto* saveProfileCheck = new QCheckBox(
        QString("Save updated limits to active AI profile (%1)").arg(activeProfName),
        adjGroup);
    saveProfileCheck->setChecked(true);
    form->addRow("", saveProfileCheck);
    mainLay->addWidget(adjGroup);

    auto* btnRow = new QHBoxLayout();
    auto* increaseBtn = new QPushButton("Increase && Run", &dlg);
    increaseBtn->setDefault(true);
    ColorScheme::applyActionButtonStyle(increaseBtn, SemanticColor::Success, 6, 12);

    auto* continueAsIsBtn = new QPushButton("Continue Without Changes", &dlg);
    continueAsIsBtn->setToolTip("Run the prompt immediately using the current context window and token limits");

    auto* cancelBtn = new QPushButton("Cancel", &dlg);

    btnRow->addWidget(increaseBtn);
    btnRow->addWidget(continueAsIsBtn);
    btnRow->addStretch();
    btnRow->addWidget(cancelBtn);
    mainLay->addLayout(btnRow);

    int userChoice = 0;
    connect(increaseBtn, &QPushButton::clicked, &dlg, [&]() {
        userChoice = 1;
        dlg.accept();
    });
    connect(continueAsIsBtn, &QPushButton::clicked, &dlg, [&]() {
        userChoice = 2;
        dlg.accept();
    });
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted || userChoice == 0) {
        return false;
    }

    if (userChoice == 1) {
        inOutContextWindow = ctxSpin->value();
        inOutMaxOutputTokens = outSpin->value();
        if (saveProfileCheck->isChecked()) {
            AiConnectionConfig updatedCfg = ConfigManager::instance().aiConfig();
            if (updatedCfg.contextWindow != inOutContextWindow) {
                updatedCfg.contextWindow = inOutContextWindow;
                updatedCfg.contextWindowSource = QStringLiteral("manual");
            }
            if (isSummaryTask) {
                updatedCfg.maxOutputSummaryTokens = inOutMaxOutputTokens;
            } else {
                updatedCfg.maxOutputCodeTokens = inOutMaxOutputTokens;
            }
            ConfigManager::instance().setAiConfig(updatedCfg);
        }
    }
    return true;
}

bool MainWindow::prepareContinuationTask(AiTask& task) {
    const int minOut = qBound(64, task.maxOutputTokens, 512);
    const bool allowHistoryDrop = !task.appendToPreviousOutput;
    auto prepared = ContextBroker::prepare(task.systemPrompt,
                                           task.conversationHistory,
                                           task.userPrompt,
                                           task.contextWindow,
                                           task.maxOutputTokens,
                                           minOut,
                                           allowHistoryDrop);
    if (!prepared.fits) {
        QMessageBox::warning(this, "Continuation Context Too Large", prepared.error);
        return false;
    }
    task.systemPrompt = prepared.systemPrompt;
    task.conversationHistory = prepared.history;
    task.userPrompt = prepared.userPrompt;
    task.maxOutputTokens = prepared.maxOutputTokens;
    task.minOutputTokens = qBound(64, prepared.maxOutputTokens, 512);
    task.contextReport = prepared.report;
    if (prepared.droppedHistoryMessages > 0) {
        statusBar()->showMessage(
            QString("Context budget: %1 oldest history message(s) were omitted; recent task state was preserved.")
                .arg(prepared.droppedHistoryMessages),
            6000);
    }
    return true;
}

void MainWindow::onRecursiveProjectSummary(const QString& startDir) {
    if (!m_projectMgr->hasOpenProject()) {
        QMessageBox::information(this, "Recursive Summary", "Please open a project folder first.");
        return;
    }

    QString targetDir = startDir.isEmpty() ? m_projectMgr->projectRootPath() : startDir;
    RecursiveSummaryDialog dlg(m_projectMgr, targetDir, this);
    if (dlg.exec() != QDialog::Accepted) return;

    const QStringList files = dlg.selectedFilePaths();
    if (files.isEmpty()) return;

    const int scheduled = enqueueBatchFilesWithProgress(files, "Recursive Summary");
    if (scheduled > 0) {
        statusBar()->showMessage(
            QString("Queued %1 file(s) for background AI summary generation.").arg(scheduled),
            5000);
    }
}

void MainWindow::onRebuildProjectSummary(const QString& subprojectRel) {
    if (!m_projectMgr->hasOpenProject()) return;

    const QString cleanSubRel = m_projectMgr->toRelativePath(subprojectRel);
    if (!cleanSubRel.isEmpty()) {
        m_projectMgr->ensureSubprojectNode(cleanSubRel);
    }

    const QString targetName = cleanSubRel.isEmpty()
                                   ? QStringLiteral("Root Project")
                                   : QString("Subproject '%1'").arg(cleanSubRel);

    const QStringList unindexedFiles = m_projectMgr->unindexedAllowedFilePaths(cleanSubRel, true);
    const int indexedCount = m_projectMgr->indexedFilesCount(cleanSubRel, true);

    if (!unindexedFiles.isEmpty()) {
        QMessageBox msgBox(this);
        msgBox.setWindowTitle("Rebuild Summary — " + targetName);
        msgBox.setIcon(QMessageBox::Question);

        if (indexedCount == 0) {
            msgBox.setText(
                QString("<b>%1</b> currently has <b>0 indexed files</b>, and <b>%2 eligible file(s)</b> without a summary.<br><br>"
                        "Would you like to generate summaries for those %2 file(s) now and then automatically synthesize the %1 summary (bottom-up across all subfolders)?")
                    .arg(targetName)
                    .arg(unindexedFiles.size()));
        } else {
            msgBox.setText(
                QString("<b>%1</b> currently has only <b>%2 indexed file(s)</b>, while <b>%3 eligible file(s)</b> do not have summaries yet.<br><br>"
                        "If you rebuild now, only the %2 already-indexed file(s) will be included. "
                        "Would you like to index all %3 missing file(s) first and then automatically synthesize the complete summary?")
                    .arg(targetName)
                    .arg(indexedCount)
                    .arg(unindexedFiles.size()));
        }

        QPushButton* indexAndBuildBtn = msgBox.addButton(
            QString("Index Missing (%1) && Rebuild Summary").arg(unindexedFiles.size()),
            QMessageBox::AcceptRole);
        QPushButton* buildExistingOnlyBtn = nullptr;
        if (indexedCount > 0) {
            buildExistingOnlyBtn = msgBox.addButton(
                QString("Use Existing Summaries Only (%1)").arg(indexedCount),
                QMessageBox::ActionRole);
        }
        QPushButton* cancelBtn = msgBox.addButton(QMessageBox::Cancel);
        msgBox.setDefaultButton(indexAndBuildBtn);
        msgBox.exec();

        if (msgBox.clickedButton() == cancelBtn) {
            return;
        }
        if (msgBox.clickedButton() == indexAndBuildBtn) {
            int maxTokens = 0;
            int ctxWindow = 0;
            int scheduled = enqueueBatchFilesWithProgress(
                unindexedFiles,
                "Indexing " + targetName,
                &maxTokens,
                &ctxWindow);
            if (scheduled > 0) {
                m_summaryWorker->forceRebuildProjectSummary(maxTokens, ctxWindow, cleanSubRel);
                statusBar()->showMessage(
                    QString("Queued %1 file(s); %2 summary (and nested virtual subprojects) will be synthesized automatically.")
                        .arg(scheduled)
                        .arg(targetName),
                    5000);
            }
            return;
        }
        (void)buildExistingOnlyBtn;
    }

    QString digest = m_projectMgr->buildAggregatedFilesDigest(cleanSubRel);
    if (digest.trimmed().isEmpty()) {
        m_summaryWorker->forceRebuildProjectSummary(0, 0, cleanSubRel);
        statusBar()->showMessage(
            QString("Scheduled %1 summary (will run as soon as pending file summaries finish).").arg(targetName),
            4000);
        return;
    }

    const auto& cfg = ConfigManager::instance().aiConfig();
    const int maxTokens = cfg.maxOutputSummaryTokens;
    const int ctxWindow = cfg.contextWindow;
    const ContextPreparation base = ContextBroker::prepare(
        m_projectMgr->buildInheritedInstructionContext(cleanSubRel), {},
        ConfigManager::instance().promptTemplate("ProjectSummary", m_projectMgr->projectMode()),
        ctxWindow, maxTokens);
    if (!base.fits) {
        QMessageBox::warning(this, QStringLiteral("Project Summary Context"), base.error);
        return;
    }

    m_summaryWorker->forceRebuildProjectSummary(maxTokens, ctxWindow, cleanSubRel);
    statusBar()->showMessage(QString("Queued %1 summary generation.").arg(targetName), 4000);
}

void MainWindow::onContinueProjectSummary(const QString& subprojectRel) {
    m_summaryWorker->continueProjectSummary({}, 0, 0, subprojectRel);
    statusBar()->showMessage("Continuing project / subproject summary generation...", 3000);
}

void MainWindow::refreshAgentSessionUi() {
    if (!m_agentDock || !m_agentSession) return;
    const bool hasProject = m_projectMgr && m_projectMgr->hasOpenProject();
    const bool running = m_agentSession->isRunning();
    const bool diffApprovalRequired =
        ConfigManager::instance().aiBehavior().agentExecutionMode == AgentExecutionMode::ConfirmEachChange;
    m_workspaceTools->setDiffApprovalRequired(diffApprovalRequired);
    m_agentDock->setDiffApprovalRequired(diffApprovalRequired);
    const bool hasResult = hasProject && !running &&
                           hasSubstantiveAgentAnswer(m_agentSession->finalAnswer(), m_agentSession->status());
    m_agentDock->setProjectAvailable(hasProject);
    m_agentDock->setRunning(running);
    m_agentDock->setResumable(hasProject && !running && m_agentSession->hasResumableSession());
    m_agentDock->setResultAvailable(hasResult);
    m_agentDock->setStateText(m_agentSession->displayState());
    m_agentDock->setStepProgress(m_agentSession->currentStep(), m_agentSession->maxSteps());
}

void MainWindow::showAgentResultWindow(const QString& message) {
    if (!m_agentSession || !m_projectMgr || message.trimmed().isEmpty()) return;
    const AgentTaskTemplate taskTemplate = AgentTaskTemplates::byId(m_agentSession->taskType());
    auto* resultWindow = presentProjectPromptResult(
        taskTemplate.displayName,
        QStringLiteral("agent:") + m_agentSession->sessionId(),
        {}, m_agentSession->goal(), false, false, true, m_agentSession->scope());
    QString title = QStringLiteral("AI Agent Result — %1").arg(taskTemplate.displayName);
    if (AgentTaskTemplates::isEditMode(m_agentSession->accessMode()) &&
        m_agentSession->changedFilesCount() == 0 &&
        m_agentSession->status() == QStringLiteral("completed")) {
        title += QStringLiteral(" (No Patches Applied)");
    }
    resultWindow->setWindowTitle(title);
    resultWindow->finalizeResponse(message);
}

void MainWindow::showAgentResultWindowForFile(const QString& sessionFilePath) {
    if (!m_agentSession || !m_projectMgr || sessionFilePath.isEmpty()) return;
    AgentSessionDetails details;
    if (!m_agentSession->readSessionDetails(sessionFilePath, &details) ||
        details.finalAnswer.trimmed().isEmpty()) {
        QMessageBox::information(this, QStringLiteral("AI Agent Result"),
                                 QStringLiteral("No final report is recorded for the selected session."));
        return;
    }

    const AgentTaskTemplate taskTemplate = AgentTaskTemplates::byId(details.summary.taskType);
    auto* resultWindow = presentProjectPromptResult(
        taskTemplate.displayName,
        QStringLiteral("agent:") + details.summary.sessionId,
        {}, details.summary.goal, false, false, true, details.summary.scope);
    QString title = QStringLiteral("AI Agent Result — %1").arg(taskTemplate.displayName);
    if (AgentTaskTemplates::isEditMode(details.summary.accessMode) &&
        details.summary.changedFilesCount == 0 &&
        details.summary.status == QStringLiteral("completed")) {
        title += QStringLiteral(" (No Patches Applied)");
    }
    resultWindow->setWindowTitle(title);
    resultWindow->finalizeResponse(details.finalAnswer);
}

void MainWindow::onAgentOpenResult() {
    if (!m_agentSession || m_agentSession->isRunning()) return;
    if (!hasSubstantiveAgentAnswer(m_agentSession->finalAnswer(), m_agentSession->status())) return;
    showAgentResultWindow(m_agentSession->finalAnswer());
}

void MainWindow::onAgentBrowseSessions() {
    if (!m_projectMgr || !m_projectMgr->hasOpenProject() || !m_agentSession) {
        QMessageBox::information(this, QStringLiteral("Project Agent Sessions"),
                                 QStringLiteral("Please open a project folder first."));
        return;
    }

    if (auto* existing = findChild<AgentSessionBrowserDialog*>(
            QStringLiteral("AgentSessionBrowserDialog"), Qt::FindDirectChildrenOnly)) {
        existing->refresh();
        existing->showModeless();
        return;
    }

    auto* dlg = new AgentSessionBrowserDialog(m_agentSession, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    connect(dlg, &AgentSessionBrowserDialog::openResultRequested,
            this, &MainWindow::showAgentResultWindowForFile);
    connect(dlg, &AgentSessionBrowserDialog::newTaskFromResultRequested,
            this, [this](const QString& sessionFilePath) {
                AgentSessionDetails details;
                if (!m_agentSession->readSessionDetails(sessionFilePath, &details) ||
                    details.finalAnswer.trimmed().isEmpty()) {
                    return;
                }
                const QString answer = details.finalAnswer;
                const QString scope = details.summary.scope;
                QTimer::singleShot(0, this, [this, answer, scope]() {
                    onAgentStart(answer, {}, {}, scope, {});
                });
            });
    connect(dlg, &AgentSessionBrowserDialog::loadInDockRequested,
            this, [this](const QString& sessionFilePath) {
                if (m_agentSession->isRunning()) return;
                if (m_agentSession->loadSessionForInspection(sessionFilePath)) {
                    m_agentDock->show();
                    m_agentDock->raise();
                    m_agentDock->showStateTab();
                    refreshAgentSessionUi();
                    statusBar()->showMessage(
                        QStringLiteral("Loaded agent session %1 in AI Agent dock.")
                            .arg(m_agentSession->sessionId()),
                        4000);
                }
            });
    connect(dlg, &AgentSessionBrowserDialog::resumeSessionRequested,
            this, [this](const QString& sessionFilePath) {
                QTimer::singleShot(0, this, [this, sessionFilePath]() {
                    resumeAgentSessionFile(sessionFilePath);
                });
            });
    connect(dlg, &QDialog::finished, this, [this](int) {
        refreshAgentSessionUi();
    });

    dlg->showModeless();
}

void MainWindow::onAgentFinished(bool success, const QString& message) {
    if (!m_agentDock || !m_agentSession) return;
    m_agentDock->showStateTab();
    m_agentDock->setCompletionStatus(success, message);
    m_agentDock->setResumable(m_agentSession->hasResumableSession());
    const bool hasResult = hasSubstantiveAgentAnswer(message, m_agentSession->status());
    m_agentDock->setResultAvailable(hasResult);

    const bool runToCompletion =
        ConfigManager::instance().aiBehavior().agentExecutionMode == AgentExecutionMode::RunToCompletion;
    if (runToCompletion && AgentTaskTemplates::isEditMode(m_agentSession->accessMode())) {
        for (const QString& relativePath : m_agentSession->changedFilePaths()) {
            m_tabWidget->openFile(m_projectMgr->toAbsolutePath(relativePath));
        }
        if (m_agentSession->changedFilesCount() > 0) updateCentralViewState();
    }

    const bool shouldAutoOpenResult =
        success && hasResult &&
        (!AgentTaskTemplates::isEditMode(m_agentSession->accessMode()) ||
         m_agentSession->changedFilesCount() == 0);
    if (shouldAutoOpenResult) {
        showAgentResultWindow(message);
    }

    statusBar()->showMessage((success ? QStringLiteral("Agent session completed: ")
                                      : QStringLiteral("Agent session stopped: ")) + message.left(240),
                             8000);
}

void MainWindow::onAgentStart(const QString& goal,
                              const QStringList& selectedSkills,
                              const PromptHistoryAdvancedFields& advanced,
                              const QString& initialScope,
                              const QString& initialTargetFile) {
    if (!m_projectMgr->hasOpenProject() || m_agentSession->isRunning()) return;
    m_skillRegistry->refresh();
    m_agentDock->show();
    m_agentDock->raise();

    QString activeFileRel;
    if (auto* editor = m_tabWidget->currentEditor(); editor && !editor->filePath().isEmpty()) {
        const QString candidateRel = m_projectMgr->toRelativePath(editor->filePath());
        if (isValidProjectRelativePath(candidateRel)) {
            activeFileRel = candidateRel;
        }
    }

    AgentTaskWizard wizard(goal, activeFileRel, selectedSkills, m_skillRegistry->skills(), this);
    wizard.setProjectRootPath(m_projectMgr->projectRootPath());
    wizard.setPromptEnhancer(m_promptEnhancer);
    wizard.setProjectFiles(m_projectMgr->allProjectFileRelPaths());

    AgentTaskRequest initialReq;
    initialReq.goal = goal;
    initialReq.expectedResult = advanced.expectedResult;
    initialReq.actualResult = advanced.actualResult;
    initialReq.acceptanceCriteria = advanced.acceptanceCriteria;
    initialReq.constraints = advanced.constraints;
    initialReq.scope = initialScope;
    initialReq.targetFile = initialTargetFile;
    initialReq.selectedSkills = selectedSkills;
    wizard.setInitialRequest(initialReq, false);

    if (wizard.exec() != QDialog::Accepted) return;
    AgentTaskRequest request = wizard.request();
    if (!request.scope.isEmpty()) {
        if (!isValidProjectRelativePath(request.scope)) {
            QMessageBox::warning(this, QStringLiteral("Agent Task Wizard"),
                                 QStringLiteral("The authorized scope must stay inside the project: %1").arg(request.scope));
            return;
        }
        const QFileInfo scopeInfo(m_projectMgr->toAbsolutePath(request.scope));
        if (!scopeInfo.exists()) {
            QMessageBox::warning(this, QStringLiteral("Agent Task Wizard"),
                                 QStringLiteral("The authorized scope does not exist: %1").arg(request.scope));
            return;
        }
    }
    if (request.accessMode == AgentTaskAccessMode::EditTargetFile) {
        if (!isValidProjectRelativePath(request.targetFile)) {
            QMessageBox::warning(this, QStringLiteral("Agent Task Wizard"),
                                 QStringLiteral("Target file must be a project-relative file path: %1").arg(request.targetFile));
            return;
        }
    }

    const bool overwriteSkillsWhenEmpty = wizard.missingSkillNames().isEmpty();
    ConfigManager::instance().setLastCustomPrompt(wizard.goalText());
    ConfigManager::instance().addPromptToHistory(
        wizard.goalText(),
        wizard.advancedFields(),
        request.selectedSkills,
        true,
        overwriteSkillsWhenEmpty);
    m_agentDock->clearSessionView();
    m_agentSession->start(request, m_skillRegistry->buildContext(request.selectedSkills));

    if (!m_taskQueue->isLlmConnected()) {
        if (m_llmConnState == LlmConnectionState::Disconnected) {
            startLlmConnectionCheck(true);
        }
        m_agentDock->appendTrace(QStringLiteral(
            "LLM is not connected yet. Testing connection; Step 1 will start automatically once the LLM status turns green."));
        statusBar()->showMessage(QStringLiteral("Agent queued — waiting for LLM connection..."), 5000);
    }
}

void MainWindow::resumeAgentSessionFile(const QString& filePath) {
    if (!m_projectMgr->hasOpenProject() || m_agentSession->isRunning()) return;
    m_agentDock->show();
    m_agentDock->raise();
    m_agentDock->clearSessionView();

    const bool resumed = filePath.isEmpty()
                             ? m_agentSession->resumeLatest()
                             : m_agentSession->resumeSession(filePath);
    if (!resumed) {
        QMessageBox::information(this, QStringLiteral("Resume Agent Session"),
                                 filePath.isEmpty()
                                     ? QStringLiteral("No valid unfinished session was found for this project.")
                                     : QStringLiteral("Could not resume the selected session. It may already be completed or its target file may no longer exist."));
        refreshAgentSessionUi();
        return;
    }
    if (!m_taskQueue->isLlmConnected()) {
        if (m_llmConnState == LlmConnectionState::Disconnected) {
            startLlmConnectionCheck(true);
        }
        m_agentDock->appendTrace(QStringLiteral(
            "LLM is not connected yet. Testing connection; resumed step will start automatically once the LLM status turns green."));
        statusBar()->showMessage(QStringLiteral("Agent resumed — waiting for LLM connection..."), 5000);
    }
}

void MainWindow::onAgentResume() {
    resumeAgentSessionFile({});
}

void MainWindow::refreshGitAvailability() {
    const quint64 generation = ++m_gitAvailabilityGeneration;
    m_gitRepositoryAvailable = false;
    updateAiActionsState();
    if (!m_projectMgr || !m_projectMgr->hasOpenProject()) return;
    const QString rootPath = m_projectMgr->projectRootPath();
    const QString gitPath = ConfigManager::instance().aiBehavior().gitExecutablePath;
    if (m_actGitReview) m_actGitReview->setToolTip(QStringLiteral("Checking Git repositories in the background..."));

    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, generation, rootPath, gitPath]() {
        GitRepository repository(rootPath, gitPath);
        QString error;
        const bool rootAvailable = repository.discover(&error);
        int nestedCount = 0;
        if (!rootAvailable) nestedCount = static_cast<int>(GitRepository::findNestedRepositories(rootPath).size());
        const bool available = rootAvailable || nestedCount > 0;
        const QString repositoryRoot = repository.repositoryRootPath();
        const QString executable = repository.gitExecutablePath();
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, generation, rootPath, available, nestedCount,
                                         repositoryRoot, executable, error]() {
            if (!self || generation != self->m_gitAvailabilityGeneration
                || !self->m_projectMgr->hasOpenProject()
                || self->m_projectMgr->projectRootPath() != rootPath) {
                return;
            }
            self->m_gitRepositoryAvailable = available;
            if (self->m_actGitReview) {
                QString tooltip;
                if (!repositoryRoot.isEmpty()) {
                    tooltip = QStringLiteral("Read-only AI review | Repository: %1 | Git: %2")
                                  .arg(QDir::toNativeSeparators(repositoryRoot),
                                       QDir::toNativeSeparators(executable));
                } else if (available) {
                    tooltip = QStringLiteral(
                        "Read-only AI review | %1 Git repositories found in project subfolders (including submodules)")
                        .arg(nestedCount);
                } else {
                    tooltip = QStringLiteral(
                        "Available only for code projects inside a Git repository or containing Git repositories in subfolders. %1")
                        .arg(error);
                }
                self->m_actGitReview->setToolTip(tooltip);
            }
            self->updateAiActionsState();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::onGitReview() {
    if (!m_projectMgr->hasOpenProject() || m_projectMgr->projectMode() != ProjectMode::Code) return;
    GitReviewDialog dialog(m_projectMgr->projectRootPath(),
                           ConfigManager::instance().aiBehavior().gitExecutablePath, this);
    if (dialog.exec() != QDialog::Accepted) return;
    const GitDiffResult review = dialog.reviewDiff();
    if (!review.success) {
        QMessageBox::information(this, QStringLiteral("Git Review"), review.error);
        return;
    }

    QString systemPrompt = m_projectMgr->buildInheritedInstructionContext();
    const QString reviewInstructions = QStringLiteral(
        "You are performing a read-only code review of a Git diff. Return concise Markdown. "
        "Prioritize concrete correctness regressions, data loss, security issues, concurrency problems, API/compatibility breaks and missing critical edge-case handling. "
        "Order findings by severity and cite paths exactly as shown in the diff plus line numbers whenever visible. "
        "Do not invent line numbers or issues, do not give a generic patch summary instead of findings, and do not claim builds or tests were run. "
        "If no findings are justified, say so and list residual risks or useful validation steps. "
        "If the input is marked truncated, explicitly limit your conclusions to the visible changes and state that coverage is incomplete.");
    if (!systemPrompt.trimmed().isEmpty()) systemPrompt += QStringLiteral("\n\n");
    systemPrompt += reviewInstructions;

    const auto cfg = ConfigManager::instance().aiConfig();
    const int requestedOutput = qBound(256, qMin(cfg.maxOutputCodeTokens, 4096), 4096);
    const int preferredMinOutput = qBound(256, requestedOutput / 2, 1024);
    const QString promptHeader = QStringLiteral(
                                     "Review the following Git changes.\nRange: %1\nRepository root: %2\n\n")
                                     .arg(review.description,
                                          QDir::toNativeSeparators(dialog.repositoryRootPath()));
    QString boundedDiff = review.diff;
    ContextPreparation prepared;
    bool contextLimited = false;
    for (int attempt = 0; attempt < 9; ++attempt) {
        const QString coverageNote = (review.truncated || contextLimited)
        ? QStringLiteral("\n\n[INCOMPLETE DIFF: review only the visible changes and explicitly report incomplete coverage.]\n")
        : QString();
        const int minOut = (attempt < 7) ? preferredMinOutput : 256;
        prepared = ContextBroker::prepare(systemPrompt, {}, promptHeader + boundedDiff + coverageNote,
                                          cfg.contextWindow, requestedOutput, minOut, false);
        if (prepared.fits) break;
        const int maxChars = qMax(3000, boundedDiff.size() / 2);
        int cut = boundedDiff.lastIndexOf(QStringLiteral("\ndiff --git "), maxChars);
        if (cut < maxChars / 3) cut = boundedDiff.lastIndexOf('\n', maxChars);
        if (cut < 1000) cut = maxChars;
        boundedDiff = boundedDiff.left(cut);
        contextLimited = true;
    }
    if (!prepared.fits) {
        QMessageBox::warning(this, QStringLiteral("Git Review Context"),
                             QStringLiteral("The review instructions do not fit the configured context. Reduce project instructions or increase the model context preset.\n\n%1")
                                 .arg(prepared.error));
        return;
    }

    AiTask task;
    task.priority = TaskPriority::High_UserAction;
    task.targetType = TaskTargetType::ProjectCustomPrompt;
    task.filePath = QStringLiteral("[Git Review: %1]").arg(review.description);
    task.llmModel = cfg.llmIdentifier();
    task.maxOutputTokens = prepared.maxOutputTokens;
    task.minOutputTokens = qBound(64, prepared.maxOutputTokens, 512);
    task.contextWindow = cfg.contextWindow;
    task.systemPrompt = systemPrompt;
    task.userPrompt = prepared.userPrompt;
    task.stream = true;
    const QString taskId = m_taskQueue->enqueueTask(task);
    auto* resultWindow = presentProjectPromptResult(QStringLiteral("Git Code Review: ") + review.description,
                                                    taskId, systemPrompt, task.userPrompt, false);
    resultWindow->setWindowTitle(QStringLiteral("AI Git Code Review"));
    statusBar()->showMessage((review.truncated || contextLimited)
                                 ? QStringLiteral("Git review queued with explicitly incomplete diff coverage.")
                                 : QStringLiteral("Git review queued."), 5000);
}

void MainWindow::onProjectCustomPrompt(const QString& initialPromptText,
                                       const QStringList& initialSelectedSkills) {
    if (!m_projectMgr->hasOpenProject()) {
        QMessageBox::information(this, "Custom Prompt for Project",
                                 "Please open a project folder first (File -> Open Folder / Project...).");
        return;
    }

    m_skillRegistry->refresh();
    const bool documentMode = (m_projectMgr->projectMode() == ProjectMode::Documents);
    QDialog dlg(this);
    dlg.setWindowTitle(documentMode ? "AI Custom Prompt for Document Collection" : "AI Custom Prompt for Project");
    dlg.resize(840, 680);
    auto* lay = new QVBoxLayout(&dlg);

    int indexedCount = m_projectMgr->indexedFilesCount();
    int subprojectsCount = m_projectMgr->subprojectRelPaths().size();
    bool hasSummary = !m_projectMgr->projectSummary().trimmed().isEmpty() || (indexedCount > 0);
    auto* statusLbl = new QLabel(
        QString("<b>Project:</b> %1<br>"
                "<span>Project Summary Ready: <b>%2</b> | Indexed Project Files: <b>%3</b> | Indexed Subprojects: <b>%4</b></span>")
            .arg(QDir::toNativeSeparators(m_projectMgr->projectRootPath()),
                 hasSummary ? "Yes" : "No (Empty)",
                 QString::number(indexedCount),
                 QString::number(subprojectsCount)),
        &dlg);
    statusLbl->setWordWrap(true);
    lay->addWidget(statusLbl);

    auto* ctxRow = new QHBoxLayout();
    ctxRow->addWidget(new QLabel(documentMode ? "Document Context Option:" : "Project Context Option:", &dlg));
    auto* ctxCombo = new QComboBox(&dlg);
    ctxCombo->addItem(documentMode ? "1. Collection Overview Only" : "1. Project Summary Only",
                      static_cast<int>(ProjectCustomPromptContextMode::ProjectSummaryOnly));
    ctxCombo->addItem(documentMode ? "2. Selected Documents (Concatenated Internal Markdown)"
                                   : "2. Selected Project Files (Concatenated Internal Markdown)",
                      static_cast<int>(ProjectCustomPromptContextMode::IndexedSourcesMarkdownOnly));
    ctxCombo->addItem(documentMode ? "3. Both Collection Overview and Selected Documents Markdown"
                                   : "3. Both Project Summary and Selected Files Markdown",
                      static_cast<int>(ProjectCustomPromptContextMode::BothSummaryAndSourcesMarkdown));

    auto beh = ConfigManager::instance().aiBehavior();
    ctxCombo->setCurrentIndex(qBound(0, static_cast<int>(beh.projectCustomPromptContextMode), 2));
    ctxRow->addWidget(ctxCombo, 1);
    lay->addLayout(ctxRow);

    auto* webEnrichCheck = new QCheckBox(QStringLiteral("Search the web and add compact sources to this request"), &dlg);
    webEnrichCheck->setObjectName(QStringLiteral("projectPromptWebEnrichCheckBox"));
    webEnrichCheck->setEnabled(m_webSearchManager->isConfigured());
    webEnrichCheck->setChecked(webEnrichCheck->isEnabled() && m_webSearchManager->config().enrichProjectPrompts);
    webEnrichCheck->setToolTip(webEnrichCheck->isEnabled()
                                   ? QStringLiteral("Only the instruction text is sent to the selected search provider; project source files are not included in the search query.")
                                   : QStringLiteral("Enable and configure Web Search in AI Preferences first."));
    lay->addWidget(webEnrichCheck);

    auto* skillsRow = new QHBoxLayout();
    skillsRow->addWidget(new QLabel("Skills (optional):", &dlg));
    auto* skillCombo = new SkillSelectionComboBox(&dlg);
    skillCombo->setObjectName(QStringLiteral("projectCustomPromptSkillCombo"));
    skillCombo->setSkills(m_skillRegistry->skills());
    if (!initialSelectedSkills.isEmpty()) {
        skillCombo->setSelectedSkillNames(initialSelectedSkills);
    }
    skillsRow->addWidget(skillCombo, 1);
    lay->addLayout(skillsRow);

    const QStringList missingSkills = skillCombo->missingSkillNames();
    if (!missingSkills.isEmpty()) {
        auto* warningLabel = new QLabel(SkillRegistry::formatMissingSkillsWarning(missingSkills), &dlg);
        warningLabel->setObjectName(QStringLiteral("missingSkillsWarningLabel"));
        warningLabel->setWordWrap(true);
        warningLabel->setStyleSheet(
            QStringLiteral("QLabel { color: palette(link-visited); background-color: rgba(255, 184, 108, 28); "
                           "border: 1px solid palette(link-visited); border-radius: 4px; padding: 4px 8px; font-weight: bold; }"));
        lay->addWidget(warningLabel);
    }

    auto* split = new QSplitter(Qt::Vertical, &dlg);
    split->setChildrenCollapsible(false);

    auto* filesBox = new QGroupBox(
        documentMode
            ? "Documents to Include in Prompt Context (Documents with summaries are pre-selected):"
            : "Project Files to Include in Prompt Context (Indexed files are pre-selected):",
        split);
    auto* filesLay = new QVBoxLayout(filesBox);
    auto* fileSelector = new ProjectFileSelectorWidget(
        m_projectMgr,
        m_projectMgr->projectRootPath(),
        FileSelectorPreset::IndexedFilesDefault,
        filesBox);
    auto* selectedCountLbl = new QLabel(filesBox);
    selectedCountLbl->setStyleSheet("font-weight: bold; color: palette(link);");
    filesLay->addWidget(fileSelector, 1);
    filesLay->addWidget(selectedCountLbl);

    auto* promptBox = new QWidget(split);
    auto* promptLay = new QVBoxLayout(promptBox);
    promptLay->setContentsMargins(0, 4, 0, 0);
    promptLay->addWidget(new QLabel(
        "Enter instructions for the LLM (response will be generated as a Markdown document in a separate window):",
        promptBox));
    auto* promptEdit = new SafePlainTextEdit(promptBox);
    promptEdit->setPlaceholderText(
        documentMode
            ? "e.g. Analyze the manuscript structure, check continuity, edit selected chapters, or draft new documents..."
            : "e.g. Analyze the project architecture, propose new classes/files, or generate implementation files...");
    QString seedText = initialPromptText.isEmpty() ? ConfigManager::instance().lastCustomPrompt() : initialPromptText;
    promptEdit->setPlainText(seedText);
    promptLay->addWidget(promptEdit, 1);

    split->addWidget(filesBox);
    split->addWidget(promptBox);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    split->setSizes({340, 220});
    lay->addWidget(split, 1);

    auto* estimateLbl = new QLabel(&dlg);
    estimateLbl->setWordWrap(true);
    lay->addWidget(estimateLbl);

    auto* btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    auto* runPromptBtn = btns->button(QDialogButtonBox::Ok);
    if (runPromptBtn) {
        runPromptBtn->setText("Run Project Prompt");
    }
    auto* enhanceButton = m_promptEnhancer->createButton(
        &dlg, promptEdit, runPromptBtn,
        [this, ctxCombo, fileSelector, skillCombo]() {
            PromptEnhancementRequest request;
            if (m_tabWidget && m_tabWidget->currentEditor()) {
                request.activeFilePath = m_tabWidget->currentEditor()->filePath();
            }
            if (static_cast<ProjectCustomPromptContextMode>(ctxCombo->currentData().toInt()) !=
                ProjectCustomPromptContextMode::ProjectSummaryOnly) {
                request.selectedFiles = fileSelector->selectedFilePaths();
            }
            request.selectedSkills = skillCombo->selectedSkillNames();
            return request;
        });
    auto* promptButtonRow = new QHBoxLayout();
    promptButtonRow->addWidget(enhanceButton);
    promptButtonRow->addStretch();
    promptButtonRow->addWidget(btns);
    lay->addLayout(promptButtonRow);

    const auto openBuffers = collectOpenEditorBuffers();
    const QString baseSysPrompt = m_projectMgr->buildInheritedInstructionContext();
    QString sysPrompt;
    auto updateSystemPrompt = [&]() {
        sysPrompt = baseSysPrompt;
        const QString skillsContext = m_skillRegistry->buildContext(skillCombo->selectedSkillNames());
        if (!skillsContext.isEmpty()) {
            if (!sysPrompt.isEmpty()) sysPrompt += "\n\n";
            sysPrompt += skillsContext;
        }
    };
    updateSystemPrompt();
    const QString mdSuffix = ConfigManager::instance().promptTemplate("ProjectCustomPrompt", m_projectMgr->projectMode());
    const int projSummaryTokens = ContextBroker::estimateTextTokens(m_projectMgr->projectSummary());

    auto updateLiveContextEstimate = [&]() {
        auto mode = static_cast<ProjectCustomPromptContextMode>(ctxCombo->currentData().toInt());
        bool usesFiles = (mode != ProjectCustomPromptContextMode::ProjectSummaryOnly);
        bool usesProjSum = (mode != ProjectCustomPromptContextMode::IndexedSourcesMarkdownOnly);

        filesBox->setEnabled(usesFiles);

        int selCount = fileSelector->selectedFilesCount();
        qint64 selBytes = fileSelector->selectedFilesTotalBytes();
        if (usesFiles) {
            selectedCountLbl->setText(
                fileSelector->isLoading()
                    ? QStringLiteral("Loading project tree...")
                    : QString("Selected for prompt context: %1 file(s) (~%2 KB)")
                          .arg(selCount)
                          .arg(selBytes / 1024));
        } else {
            selectedCountLbl->setText(documentMode
                                          ? "Document selection is inactive in '1. Collection Overview Only' mode."
                                          : "File selection is inactive in '1. Project Summary Only' mode.");
        }

        int estProjCtxTokens = 0;
        if (usesProjSum) estProjCtxTokens += projSummaryTokens;
        if (usesFiles) estProjCtxTokens += static_cast<int>((selBytes + (selCount * 96) + 2) / 3);

        const QString customInst = promptEdit->toPlainText().trimmed();
        const int promptTok = ContextBroker::estimateTextTokens(sysPrompt) +
                              ContextBroker::estimateTextTokens(customInst) +
                              ContextBroker::estimateTextTokens(mdSuffix) +
                              estProjCtxTokens + 64;
        const int recOutTok = qMax(2048, qMin(16384, promptTok / 3));
        const int reqCtxTok = promptTok + recOutTok;

        const auto& aiCfg = ConfigManager::instance().aiConfig();
        bool exceedsCtx = (reqCtxTok > aiCfg.contextWindow);
        bool exceedsOut = (recOutTok > aiCfg.maxOutputCodeTokens);

        if (exceedsCtx || exceedsOut) {
            estimateLbl->setStyleSheet("color: palette(link-visited); font-weight: bold;");
            estimateLbl->setText(
                QString("Estimated Context: ~%1 tok (Prompt: ~%2 tok + Output reserve: ~%3 tok) | "
                        "Configured Context Window: %4 tok, Max Output: %5 tok — Adjust limits on run if needed.")
                    .arg(reqCtxTok)
                    .arg(promptTok)
                    .arg(recOutTok)
                    .arg(aiCfg.contextWindow)
                    .arg(aiCfg.maxOutputCodeTokens));
        } else {
            estimateLbl->setStyleSheet("color: palette(link);");
            estimateLbl->setText(
                QString("Estimated Context: ~%1 tok (Prompt: ~%2 tok + Output reserve: ~%3 tok) | "
                        "Fits within Context Window (%4 tok)")
                    .arg(reqCtxTok)
                    .arg(promptTok)
                    .arg(recOutTok)
                    .arg(aiCfg.contextWindow));
        }
    };

    connect(ctxCombo, &QComboBox::currentIndexChanged, &dlg, [&](int) { updateLiveContextEstimate(); });
    connect(fileSelector, &ProjectFileSelectorWidget::selectionChanged, &dlg, [&](int) { updateLiveContextEstimate(); });
    connect(skillCombo, &SkillSelectionComboBox::selectionChanged, &dlg, [&]() {
        updateSystemPrompt();
        updateLiveContextEstimate();
    });
    connect(promptEdit, &QPlainTextEdit::textChanged, &dlg, updateLiveContextEstimate);
    updateLiveContextEstimate();

    QString finalCustomInst;
    QString finalFullUserPrompt;
    QStringList finalSelectedSkills;
    int finalMaxOutputTokens = ConfigManager::instance().aiConfig().maxOutputCodeTokens;
    int finalContextWindow = ConfigManager::instance().aiConfig().contextWindow;
    bool finalUseWeb = false;

    connect(btns, &QDialogButtonBox::accepted, &dlg, [&]() {
        QString customInst = promptEdit->toPlainText().trimmed();
        if (customInst.isEmpty()) {
            QMessageBox::warning(&dlg, "Empty Prompt", "Please enter instructions for the LLM.");
            return;
        }

        auto selectedMode = static_cast<ProjectCustomPromptContextMode>(ctxCombo->currentData().toInt());
        QStringList selectedFiles = fileSelector->selectedFilePaths();

        const bool isEmptyProject = (fileSelector->totalFilesCount() == 0) &&
                                    (m_projectMgr->indexedFilesCount() == 0) &&
                                    m_projectMgr->projectSummary().trimmed().isEmpty();

        bool userConfirmedEmptySelection = false;
        if (!isEmptyProject &&
            selectedMode != ProjectCustomPromptContextMode::ProjectSummaryOnly &&
            selectedFiles.isEmpty()) {
            auto ans = QMessageBox::question(
                &dlg,
                "No Project Files Selected",
                "No files are checked in the project tree.\n"
                "Do you want to continue without source files in the context?",
                QMessageBox::Yes | QMessageBox::No);
            if (ans == QMessageBox::No) return;
            userConfirmedEmptySelection = true;
        }

        int includedFiles = 0;
        QString projectContext = m_projectMgr->buildProjectCustomPromptContext(
            selectedMode, selectedFiles, openBuffers, &includedFiles);

        if (!isEmptyProject && !userConfirmedEmptySelection && projectContext.trimmed().isEmpty()) {
            auto ans = QMessageBox::question(
                &dlg,
                "Empty Project Context",
                "The selected project context is currently empty (no selected files or project summary found).\n"
                "Do you want to send the prompt anyway?",
                QMessageBox::Yes | QMessageBox::No);
            if (ans == QMessageBox::No) return;
        }

        updateSystemPrompt();

        QString fullUserPrompt = customInst;
        if (!mdSuffix.trimmed().isEmpty()) {
            fullUserPrompt += "\n\n" + mdSuffix.trimmed();
        }
        if (!projectContext.trimmed().isEmpty()) {
            fullUserPrompt += "\n\n" + projectContext;
        }

        const auto& cfg = ConfigManager::instance().aiConfig();
        int maxTokens = cfg.maxOutputCodeTokens;
        int ctxWindow = cfg.contextWindow;
        int promptTokens = ContextBroker::estimateMessagesTokens(sysPrompt, {}, fullUserPrompt);
        int minRecOutput = qMax(2048, qMin(16384, promptTokens / 3));

        if (!verifyAndAdjustContextLimits("Custom Prompt for Project",
                                          sysPrompt,
                                          fullUserPrompt,
                                          minRecOutput,
                                          false,
                                          maxTokens,
                                          ctxWindow)) {
            updateLiveContextEstimate();
            return;
        }

        if (beh.projectCustomPromptContextMode != selectedMode) {
            beh.projectCustomPromptContextMode = selectedMode;
            ConfigManager::instance().setAiBehavior(beh);
        }

        finalUseWeb = webEnrichCheck->isEnabled() && webEnrichCheck->isChecked();
        if (webEnrichCheck->isEnabled()) {
            WebSearchConfig webConfig = m_webSearchManager->config();
            webConfig.enrichProjectPrompts = webEnrichCheck->isChecked();
            m_webSearchManager->setConfig(webConfig);
            ConfigManager::instance().setWebSearchConfig(webConfig);
        }

        finalCustomInst = customInst;
        finalFullUserPrompt = fullUserPrompt;
        finalSelectedSkills = skillCombo->selectedSkillNames();
        finalMaxOutputTokens = maxTokens;
        finalContextWindow = ctxWindow;
        dlg.accept();
    });

    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted) return;

    const bool overwriteSkillsWhenEmpty = missingSkills.isEmpty();
    ConfigManager::instance().setLastCustomPrompt(finalCustomInst);
    ConfigManager::instance().addPromptToHistoryWithSkills(
        finalCustomInst, finalSelectedSkills, overwriteSkillsWhenEmpty);

    const auto& cfg = ConfigManager::instance().aiConfig();

    AiTask task;
    task.priority = TaskPriority::High_UserAction;
    task.targetType = TaskTargetType::ProjectCustomPrompt;
    task.filePath = documentMode ? "[Document Collection Custom Prompt]" : "[Project Custom Prompt]";
    task.llmModel = cfg.llmIdentifier();
    task.maxOutputTokens = finalMaxOutputTokens;
    task.contextWindow = finalContextWindow;
    task.systemPrompt = sysPrompt;
    task.userPrompt = finalFullUserPrompt;
    task.stream = true;

    if (finalUseWeb) {
        const QString requestId = m_webPromptCoordinator->enrich(task, finalCustomInst);
        m_pendingWebPrompts.insert(requestId, qMakePair(finalCustomInst, documentMode));
        statusBar()->showMessage(QStringLiteral("Searching the web before sending the custom prompt..."), 10000);
        return;
    }

    QString taskId = m_taskQueue->enqueueTask(task);

    auto* resWin = presentProjectPromptResult(finalCustomInst, taskId, sysPrompt, finalFullUserPrompt, true);
    if (documentMode) resWin->setWindowTitle("AI Document Collection Custom Prompt Result");
}

void MainWindow::onWebPromptEnriched(const QString& requestId, const AiTask& task, const QString& webContext) {
    if (!m_pendingWebPrompts.contains(requestId)) return;
    const auto metadata = m_pendingWebPrompts.take(requestId);

    AiTask enrichedTask = task;
    int maxTokens = enrichedTask.maxOutputTokens;
    int contextWindow = enrichedTask.contextWindow;
    const int promptTokens = ContextBroker::estimateMessagesTokens(
        enrichedTask.systemPrompt, enrichedTask.conversationHistory, enrichedTask.userPrompt);
    const int minRecommendedOutput = qMax(2048, qMin(16384, promptTokens / 3));
    if (!verifyAndAdjustContextLimits(QStringLiteral("Custom Prompt for Project with Web Context"),
                                      enrichedTask.systemPrompt,
                                      enrichedTask.userPrompt,
                                      minRecommendedOutput,
                                      false,
                                      maxTokens,
                                      contextWindow)) {
        statusBar()->showMessage(QStringLiteral("Web-enriched prompt was not sent."), 7000);
        return;
    }
    enrichedTask.maxOutputTokens = maxTokens;
    enrichedTask.contextWindow = contextWindow;

    const QString taskId = m_taskQueue->enqueueTask(enrichedTask);
    auto* resultWindow = presentProjectPromptResult(metadata.first, taskId, enrichedTask.systemPrompt,
                                                    enrichedTask.userPrompt, true);
    resultWindow->setWebSourcesMarkdown(QStringLiteral("## Web search context\n\n") + webContext);
    if (metadata.second) resultWindow->setWindowTitle(QStringLiteral("AI Document Collection Custom Prompt Result"));
    statusBar()->showMessage(QStringLiteral("Web sources added to the custom prompt."), 7000);
}

void MainWindow::onWebPromptEnrichmentFailed(const QString& requestId, const QString& error) {
    if (!m_pendingWebPrompts.contains(requestId)) return;
    m_pendingWebPrompts.remove(requestId);
    statusBar()->showMessage(QStringLiteral("Web search failed; custom prompt was not sent."), 7000);
    QMessageBox::warning(this, QStringLiteral("Web Search"),
                         QStringLiteral("The custom prompt was not sent because web search failed:\n%1").arg(error));
}

ProjectPromptResultDialog* MainWindow::presentProjectPromptResult(const QString& promptTitle,
                                                                  const QString& taskId,
                                                                  const QString& systemPrompt,
                                                                  const QString& userPrompt,
                                                                  bool appendProjectPromptTemplate,
                                                                  bool allowFollowUp,
                                                                  bool allowAgentFollowUp,
                                                                  const QString& agentScope,
                                                                  const QString& continueTaskLabel) {
    auto* resWin = new ProjectPromptResultDialog(
        promptTitle, m_projectMgr->projectRootPath(), taskId, systemPrompt, userPrompt, this, allowFollowUp,
        m_promptEnhancer);
    resWin->setAgentFollowUpEnabled(allowAgentFollowUp && m_projectMgr && m_projectMgr->hasOpenProject());
    if (allowFollowUp) m_projectPromptWindows.insert(taskId, resWin);

    connect(resWin, &ProjectPromptResultDialog::cancelTaskRequested, m_taskQueue, &AiTaskQueue::cancelTaskById);
    connect(resWin, &ProjectPromptResultDialog::startAgentTaskRequested, this,
            [this, agentScope](const QString& rawMarkdown) {
                if (!m_projectMgr || !m_projectMgr->hasOpenProject()) {
                    QMessageBox::information(this, QStringLiteral("AI Agent"),
                                             QStringLiteral("Please open a project folder first to start an agent task."));
                    return;
                }
                if (m_agentSession && m_agentSession->isRunning()) {
                    QMessageBox::information(this, QStringLiteral("AI Agent"),
                                             QStringLiteral("An agent session is already running. Wait for it to finish or cancel it before starting a new task."));
                    return;
                }
                raise();
                activateWindow();
                onAgentStart(rawMarkdown, {}, {}, agentScope, {});
            });
    connect(resWin, &ProjectPromptResultDialog::continueRequestTriggered, this,
            [this, appendProjectPromptTemplate, continueTaskLabel](ProjectPromptResultDialog* dlgPtr,
                                                                   const QString& sysP,
                                                                   const QVector<AiChatMessage>& history,
                                                                   const QString& followUpUserPrompt,
                                                                   bool seamlessAppend) {
                if (!dlgPtr) return;
                const auto& aiCfg = ConfigManager::instance().aiConfig();
                const QString mdSuffix = appendProjectPromptTemplate
                                             ? ConfigManager::instance().promptTemplate("ProjectCustomPrompt", m_projectMgr->projectMode())
                                             : QString();
                const QString effectiveUser = (!seamlessAppend && !mdSuffix.trimmed().isEmpty())
                                                  ? (followUpUserPrompt + "\n\n" + mdSuffix.trimmed())
                                                  : followUpUserPrompt;

                AiTask contTask;
                contTask.priority = TaskPriority::High_UserAction;
                contTask.targetType = TaskTargetType::ProjectCustomPrompt;
                contTask.filePath = !continueTaskLabel.isEmpty()
                                        ? continueTaskLabel
                                        : (appendProjectPromptTemplate
                                               ? (m_projectMgr->projectMode() == ProjectMode::Documents
                                                      ? QStringLiteral("[Document Collection Custom Prompt — Continue]")
                                                      : QStringLiteral("[Project Custom Prompt — Continue]"))
                                               : QStringLiteral("[Git Review — Continue]"));
                contTask.llmModel = aiCfg.llmIdentifier();
                contTask.maxOutputTokens = aiCfg.maxOutputCodeTokens;
                contTask.contextWindow = aiCfg.contextWindow;
                contTask.systemPrompt = sysP;
                contTask.conversationHistory = history;
                contTask.userPrompt = effectiveUser;
                contTask.isContinuation = true;
                contTask.appendToPreviousOutput = seamlessAppend;
                contTask.stream = true;
                if (!prepareContinuationTask(contTask)) return;

                const QString newId = m_taskQueue->enqueueTask(contTask);
                m_projectPromptWindows.insert(newId, dlgPtr);
                dlgPtr->beginFollowUpStream(newId, followUpUserPrompt, seamlessAppend);
            });
    connect(resWin, &ProjectPromptResultDialog::openContentInEditorRequested, this,
            [this](const QString& suggestedPath, const QString& code, const QString& langId) {
                CodeEditor* ed = m_tabWidget->newDocument();
                if (!ed) return;
                ed->setPlainText(code);
                if (!langId.isEmpty()) {
                    ed->setSyntaxLanguage(langId);
                } else if (!suggestedPath.isEmpty()) {
                    ed->setSyntaxLanguage(ConfigManager::instance().languageIdForFile(suggestedPath));
                }
                m_tabWidget->refreshEditorModeBar(ed);
                updateCentralViewState();
                raise();
                activateWindow();
                ed->setFocus();
            });
    connect(resWin, &ProjectPromptResultDialog::replaceFileInEditorRequested, this,
            [this](const QString& existingFilePath, const QString& newCode, const QString& langId) {
                if (existingFilePath.isEmpty()) return;
                if (auto* ed = m_tabWidget->openFile(existingFilePath)) {
                    ed->replaceContentUnsaved(newCode);
                    if (!langId.isEmpty()) ed->setSyntaxLanguage(langId);
                    updateCentralViewState();
                    raise();
                    activateWindow();
                    ed->setFocus();
                    statusBar()->showMessage(
                        "Replaced content in editor (unsaved): " + QDir::toNativeSeparators(existingFilePath) +
                            " — press Ctrl+S to save or Ctrl+Z to undo.",
                        5000);
                }
            });
    connect(resWin, &ProjectPromptResultDialog::filesAboutToBeSaved,
            m_tabWidget, &EditorTabWidget::confirmExternalSave);
    connect(resWin, &ProjectPromptResultDialog::fileSavedToDisk, this, [this](const QString& savedPath) {
        if (auto* ed = m_tabWidget->findEditorByPath(savedPath);
            ed && !ed->document()->isModified()) {
            ed->loadFile(savedPath);
        }
        if (m_projectMgr && m_projectMgr->hasOpenProject()) {
            m_projectMgr->reconcileProjectStructure();
        }
        statusBar()->showMessage("Saved: " + QDir::toNativeSeparators(savedPath), 4000);
    });

    resWin->show();
    resWin->raise();
    resWin->activateWindow();
    return resWin;
}

QString MainWindow::actionKeyForEnum(AiEditAction action) {
    return aiEditActionKey(action);
}

void MainWindow::onEditorAiAction(CodeEditor* editor,
                                  AiEditAction action,
                                  const QString& selectedText,
                                  const QString& customInstruction,
                                  const QStringList& selectedSkillNames) {
    if (!editor) return;
    QString sysCtx = m_projectMgr->buildEffectiveSystemContext(editor->filePath());
    const QString skillsContext = m_skillRegistry->buildContext(selectedSkillNames);
    if (!skillsContext.isEmpty()) {
        if (!sysCtx.isEmpty()) sysCtx += "\n\n";
        sysCtx += skillsContext;
    }

    if (action == AiEditAction::CustomPromptToWindow) {
        const QString mdSuffix = ConfigManager::instance().promptTemplate(
            QStringLiteral("ProjectCustomPrompt"), m_projectMgr->projectMode());
        const bool hasSelection = editor->textCursor().hasSelection();
        const QString docLabel = (!editor->filePath().isEmpty() && m_projectMgr->hasOpenProject())
                                     ? m_projectMgr->toRelativePath(editor->filePath())
                                     : editor->displayName();

        QString fullUserPrompt = customInstruction;
        if (!mdSuffix.trimmed().isEmpty()) {
            fullUserPrompt += QStringLiteral("\n\n") + mdSuffix.trimmed();
        }
        if (!selectedText.trimmed().isEmpty()) {
            const QString scopeLabel = hasSelection
                                           ? QStringLiteral("Selected fragment from %1:").arg(docLabel)
                                           : QStringLiteral("Document (%1):").arg(docLabel);
            fullUserPrompt += QStringLiteral("\n\n%1\n\n%2").arg(scopeLabel, selectedText);
        }

        const auto& cfg = ConfigManager::instance().aiConfig();
        int maxTokens = cfg.maxOutputCodeTokens;
        int ctxWindow = cfg.contextWindow;
        const int promptTokens = ContextBroker::estimateMessagesTokens(sysCtx, {}, fullUserPrompt);
        const int minRecOutput = qMax(2048, qMin(8192, promptTokens / 3));

        if (!verifyAndAdjustContextLimits(QStringLiteral("Document Custom Prompt (Window)"),
                                          sysCtx,
                                          fullUserPrompt,
                                          minRecOutput,
                                          false,
                                          maxTokens,
                                          ctxWindow)) {
            return;
        }

        AiTask task;
        task.priority = TaskPriority::High_UserAction;
        task.targetType = TaskTargetType::ProjectCustomPrompt;
        task.filePath = QStringLiteral("[Document Custom Prompt: %1]").arg(docLabel);
        task.llmModel = cfg.llmIdentifier();
        task.maxOutputTokens = maxTokens;
        task.contextWindow = ctxWindow;
        task.systemPrompt = sysCtx;
        task.userPrompt = fullUserPrompt;
        task.stream = true;

        const QString taskId = m_taskQueue->enqueueTask(task);
        const QString continueLabel = QStringLiteral("[Document Custom Prompt: %1 — Continue]").arg(docLabel);
        auto* resWin = presentProjectPromptResult(
            customInstruction,
            taskId,
            sysCtx,
            fullUserPrompt,
            true,
            true,
            false,
            {},
            continueLabel);
        QString shortPrompt = customInstruction.simplified().left(70);
        if (customInstruction.simplified().length() > 70) shortPrompt += QStringLiteral("...");
        resWin->setWindowTitle(QStringLiteral("AI Document Custom Prompt (%1) — %2").arg(docLabel, shortPrompt));
        return;
    }

    QString customSuffix = ConfigManager::instance().promptTemplate("CustomPrompt", m_projectMgr->projectMode());
    QString instruction = (action == AiEditAction::CustomPrompt)
                              ? (customSuffix.isEmpty() ? customInstruction : (customInstruction + "\n" + customSuffix))
                              : ConfigManager::instance().promptTemplate(actionKeyForEnum(action), m_projectMgr->projectMode());

    QString fullUserPrompt = instruction + "\n\n" + selectedText;

    const auto& cfg = ConfigManager::instance().aiConfig();
    int maxTokens = cfg.maxOutputCodeTokens;
    int ctxWindow = cfg.contextWindow;

    int targetCodeTokens = ContextBroker::estimateTextTokens(selectedText);
    int minRecOutput = (action == AiEditAction::ExplainCode)
                           ? 2048
                           : qMax(1024, targetCodeTokens + 512);

    if (!verifyAndAdjustContextLimits("Editor AI Action (" + actionKeyForEnum(action) + ")",
                                      sysCtx,
                                      fullUserPrompt,
                                      minRecOutput,
                                      false,
                                      maxTokens,
                                      ctxWindow)) {
        return;
    }

    AiTask task;
    task.priority = TaskPriority::High_UserAction;
    task.targetType = (action == AiEditAction::ExplainCode)
                          ? TaskTargetType::ExplainToDialog
                          : TaskTargetType::ModifyEditorCode;
    task.targetEditor = editor;
    QTextCursor targetCursor = editor->textCursor();
    if (!targetCursor.hasSelection()) targetCursor.select(QTextCursor::Document);
    task.editorSelectionStart = targetCursor.selectionStart();
    task.editorSelectionEnd = targetCursor.selectionEnd();
    task.editorDocumentRevision = editor->document()->revision();
    task.filePath = editor->filePath();
    task.llmModel = cfg.llmIdentifier();
    task.maxOutputTokens = maxTokens;
    task.contextWindow = ctxWindow;
    task.systemPrompt = sysCtx;
    task.userPrompt = fullUserPrompt;
    task.stream = true;

    m_taskQueue->enqueueTask(task);
}

void MainWindow::onEditorAiContinue(CodeEditor* editor, const QString& followUpInstruction, bool seamlessAppend) {
    if (!editor || !editor->hasLastAiContext()) return;

    const auto& cfg = ConfigManager::instance().aiConfig();
    const bool documentMode = (m_projectMgr->projectMode() == ProjectMode::Documents);
    QString customSuffix = ConfigManager::instance().promptTemplate("CustomPrompt", m_projectMgr->projectMode());

    QString userPrompt;
    if (seamlessAppend) {
        userPrompt = documentMode
                         ? QStringLiteral(
                               "Continue outputting ONLY the remaining document text from the exact point where you stopped, "
                               "without repeating already generated passages or adding commentary. Preserve the document's formatting:")
                         : QStringLiteral(
                               "Continue outputting ONLY the remaining raw code from the exact point where you stopped, "
                               "without repeating any already generated lines and without markdown fences:");
    } else {
        QTextCursor c = editor->textCursor();
        QString currentText = c.hasSelection() ? c.selectedText().replace(QChar(0x2029), '\n') : editor->toPlainText();
        userPrompt = followUpInstruction
                     + (customSuffix.isEmpty() ? QString() : ("\n" + customSuffix))
                     + (documentMode ? "\n\nCurrent document text:\n" : "\n\nCurrent code state:\n")
                     + currentText;
    }

    AiTask task;
    task.priority = TaskPriority::High_UserAction;
    task.targetType = (editor->lastAiAction() == AiEditAction::ExplainCode)
                          ? TaskTargetType::ExplainToDialog
                          : TaskTargetType::ModifyEditorCode;
    task.targetEditor = editor;
    QTextCursor targetCursor = editor->textCursor();
    if (!targetCursor.hasSelection()) targetCursor.select(QTextCursor::Document);
    task.editorSelectionStart = targetCursor.selectionStart();
    task.editorSelectionEnd = targetCursor.selectionEnd();
    task.editorDocumentRevision = editor->document()->revision();
    task.filePath = editor->filePath();
    task.llmModel = cfg.llmIdentifier();
    task.maxOutputTokens = cfg.maxOutputCodeTokens;
    task.contextWindow = cfg.contextWindow;
    task.systemPrompt = editor->lastAiSystemPrompt();
    task.conversationHistory = editor->lastAiHistory();
    task.userPrompt = userPrompt;
    task.isContinuation = true;
    task.appendToPreviousOutput = seamlessAppend;
    task.stream = true;
    if (!prepareContinuationTask(task)) return;

    m_taskQueue->enqueueTask(task);
}

void MainWindow::onTaskStreamChunk(const AiTask& task, const QString& chunk) {
    if (task.targetType == TaskTargetType::ProjectCustomPrompt) {
        if (auto win = m_projectPromptWindows.value(task.taskId)) {
            win->appendStreamChunk(chunk);
        }
    }
}

void MainWindow::onAutoReviewStarted(const AiTask& task) {
    if (task.targetType == TaskTargetType::ProjectCustomPrompt) {
        if (auto win = m_projectPromptWindows.value(task.taskId)) {
            win->showAutoReviewProgress();
        }
    }
    statusBar()->showMessage(QStringLiteral("Auto-reviewing the buffered draft response..."), 5000);
}

void MainWindow::onTaskCompleted(const AiTask& task, const QString& resultText) {
    if (task.targetEditor) {
        QVector<AiChatMessage> updatedHistory = task.conversationHistory;
        updatedHistory.append({"user", task.userPrompt});
        updatedHistory.append({"assistant", resultText});
        task.targetEditor->setLastAiConversationContext(
            task.systemPrompt,
            updatedHistory,
            task.targetType == TaskTargetType::ExplainToDialog ? AiEditAction::ExplainCode : AiEditAction::CustomPrompt);
        updateAiActionsState();
    }

    if (task.targetType == TaskTargetType::ProjectCustomPrompt) {
        if (auto win = m_projectPromptWindows.take(task.taskId)) {
            win->finalizeResponse(resultText, task.wasAutoReviewed);
        }
        return;
    }

    if (task.targetType != TaskTargetType::ExplainToDialog) return;

    const bool documentMode = (m_projectMgr->projectMode() == ProjectMode::Documents);
    auto* resWin = new ProjectPromptResultDialog(
        QString(documentMode ? "Explain Text: " : "Explain Code: ") +
            (task.filePath.isEmpty() ? QStringLiteral("Selection") : QFileInfo(task.filePath).fileName()),
        m_projectMgr->projectRootPath(),
        task.taskId,
        task.systemPrompt,
        task.userPrompt,
        this,
        true,
        m_promptEnhancer);
    resWin->setWindowTitle(documentMode ? "AI Text Explanation" : "AI Code Explanation");
    resWin->finalizeResponse(resultText, task.wasAutoReviewed);

    connect(resWin, &ProjectPromptResultDialog::cancelTaskRequested, m_taskQueue, &AiTaskQueue::cancelTaskById);
    connect(resWin, &ProjectPromptResultDialog::continueRequestTriggered, this,
            [this](ProjectPromptResultDialog* dlgPtr,
                   const QString& sysP,
                   const QVector<AiChatMessage>& history,
                   const QString& followUpUserPrompt,
                   bool seamlessAppend) {
                if (!dlgPtr) return;
                const auto& aiCfg = ConfigManager::instance().aiConfig();
                AiTask contTask;
                contTask.priority = TaskPriority::High_UserAction;
                contTask.targetType = TaskTargetType::ProjectCustomPrompt;
                contTask.filePath = m_projectMgr->projectMode() == ProjectMode::Documents
                                        ? "[Explain Text — Continue]"
                                        : "[Explain Code — Continue]";
                contTask.llmModel = aiCfg.llmIdentifier();
                contTask.maxOutputTokens = aiCfg.maxOutputCodeTokens;
                contTask.contextWindow = aiCfg.contextWindow;
                contTask.systemPrompt = sysP;
                contTask.conversationHistory = history;
                contTask.userPrompt = followUpUserPrompt;
                contTask.isContinuation = true;
                contTask.appendToPreviousOutput = seamlessAppend;
                contTask.stream = true;
                if (!prepareContinuationTask(contTask)) return;

                QString newId = m_taskQueue->enqueueTask(contTask);
                m_projectPromptWindows.insert(newId, dlgPtr);
                dlgPtr->beginFollowUpStream(newId, followUpUserPrompt, seamlessAppend);
            });

    resWin->show();
}

void MainWindow::onTaskFailed(const AiTask& task, const QString& errorText) {
    if (task.targetType == TaskTargetType::PromptEnhancement) {
        statusBar()->showMessage("Prompt enhancement failed: " + errorText, 6000);
        return;
    }
    if (task.targetType == TaskTargetType::ProjectCustomPrompt) {
        if (auto win = m_projectPromptWindows.take(task.taskId)) {
            win->markFailedOrCancelled("AI Request Error: " + errorText);
        }
    }
    statusBar()->showMessage("AI Request Error: " + errorText, 6000);
    if (task.priority == TaskPriority::High_UserAction)
        QMessageBox::warning(this, "AI Request Failed", "Error communicating with LLM endpoint:\n" + errorText);
}

void MainWindow::onTaskCancelled(const AiTask& task) {
    if (task.targetType == TaskTargetType::ProjectCustomPrompt) {
        if (auto win = m_projectPromptWindows.take(task.taskId)) {
            win->markFailedOrCancelled("Generation cancelled by user.");
        }
    }
}

void MainWindow::onAiPreferences() {
    const AiConnectionConfig prevCfg = ConfigManager::instance().aiConfig();
    AiPreferencesDialog dlg(m_aiProvider, this, m_webSearchManager);
    if (dlg.exec() == QDialog::Accepted) {
        auto& cfgMgr = ConfigManager::instance();
        cfgMgr.setAiProfiles(dlg.resultProfiles(), dlg.resultActiveProfileName());
        cfgMgr.setAiConfig(dlg.resultConfig());
        cfgMgr.setAiBehavior(dlg.resultBehavior());
        cfgMgr.setPromptTemplates(dlg.resultPrompts());
        QString webSecretError;
        if (!m_webSearchManager->persistConfig(dlg.resultWebSearchConfig(), &webSecretError)) {
            QMessageBox::warning(this, QStringLiteral("Web Search API Key"), webSecretError);
        }
        cfgMgr.setWebSearchConfig(m_webSearchManager->config());
        m_webPageFetcher->setConfig(m_webSearchManager->config().timeoutSec,
                                    m_webSearchManager->config().maxPageChars);

        refreshProfileSelectors();
        refreshGitAvailability();

        if (cfgMgr.aiBehavior().autoStartLocalExecutable) {
            LocalLlmProcessManager::instance().syncWithProfile(cfgMgr.aiConfig(), true);
        }

        // Если изменился профиль, URL, ключ, модель, бэкенд, локальный процесс или мы ещё не подключены — запускаем Test/Fetch
        const AiConnectionConfig newCfg = cfgMgr.aiConfig();
        if (m_llmConnState != LlmConnectionState::Connected ||
            prevCfg.profileName != newCfg.profileName ||
            prevCfg.backend != newCfg.backend ||
            prevCfg.endpointUrl != newCfg.endpointUrl ||
            prevCfg.apiKey != newCfg.apiKey ||
            prevCfg.modelName != newCfg.modelName ||
            prevCfg.useLocalExecutable != newCfg.useLocalExecutable ||
            prevCfg.localExecutablePath != newCfg.localExecutablePath ||
            prevCfg.localCommandLineArgs != newCfg.localCommandLineArgs) {
            startLlmConnectionCheck(true);
        }

        m_projectMgr->saveProjectFile();
        m_inspectorDock->refreshDisplay();
        m_projectTree->viewport()->update();
        if (cfgMgr.aiBehavior().autoSummaryMode != AutoSummaryMode::None) {
            for (int i = 0; i < m_tabWidget->count(); ++i) {
                if (auto* ed = m_tabWidget->editorAt(i); ed && !ed->filePath().isEmpty()) {
                    m_summaryWorker->checkAndScheduleFileSummary(ed->filePath(), ed->toPlainText().toUtf8());
                }
            }
        }
    } else {
        if (m_llmConnState != LlmConnectionState::Connected) {
            startLlmConnectionCheck(true);
        }
    }
}
