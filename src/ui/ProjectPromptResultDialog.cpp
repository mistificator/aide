// src/ui/ProjectPromptResultDialog.cpp
#include "ProjectPromptResultDialog.h"
#include "DiffViewerDialog.h"
#include "MarkdownRenderer.h"
#include "PromptEnhancer.h"
#include "../syntax/LexicalHighlighter.h"
#include "../syntax/ColorScheme.h"
#include "../core/ConfigManager.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QSplitter>
#include <QTextBrowser>
#include <QTextEdit>
#include <QToolButton>
#include "../editor/SafeTextEdit.h"
#include <QTreeWidget>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QClipboard>
#include <QApplication>
#include <QScreen>
#include <QFileDialog>
#include <QFile>
#include <QSaveFile>
#include <QFileInfo>
#include <QDir>
#include <QMessageBox>
#include <QMenu>
#include <QScrollBar>
#include <QFontDatabase>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSizePolicy>
#include <QPalette>

ProjectPromptResultDialog::ProjectPromptResultDialog(const QString& promptTitle,
                                                     const QString& projectRootPath,
                                                     const QString& taskId,
                                                     const QString& systemPrompt,
                                                     const QString& initialUserPrompt,
                                                     QWidget* parent,
                                                     bool allowFollowUp,
                                                     PromptEnhancer* promptEnhancer)
    : QWidget(parent, Qt::Window | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint),
    m_viewerMode(MarkdownViewerMode::ProjectPromptResult),
    m_subMode(MarkdownDisplaySubMode::ExtendedCodeView),
    m_projectRootPath(projectRootPath),
    m_taskId(taskId),
    m_systemPrompt(systemPrompt),
    m_currentTurnUserPrompt(initialUserPrompt),
    m_allowFollowUp(allowFollowUp),
    m_promptEnhancer(promptEnhancer),
    m_isStreaming(true) {
    setAttribute(Qt::WA_DeleteOnClose);
    refreshProjectFilesIndex();
    buildUi(promptTitle);
}

ProjectPromptResultDialog::ProjectPromptResultDialog(const QString& projectRootPath,
                                                     QWidget* parent)
    : QWidget(parent, Qt::Widget),
    m_viewerMode(MarkdownViewerMode::MarkdownDocumentViewer),
    m_subMode(MarkdownDisplaySubMode::ExtendedCodeView),
    m_projectRootPath(projectRootPath),
    m_isStreaming(false) {
    refreshProjectFilesIndex();
    buildUi({});
    if (m_topBarWidget) m_topBarWidget->hide();
    if (m_followUpBox) m_followUpBox->hide();
}

void ProjectPromptResultDialog::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateStatusElision();
}

void ProjectPromptResultDialog::setStatusText(const QString& text) {
    m_statusText = text;
    if (!m_statusLabel) return;
    m_statusLabel->setToolTip(text);
    m_statusLabel->setAccessibleName(text);
    updateStatusElision();
}

void ProjectPromptResultDialog::updateStatusElision() {
    if (!m_statusLabel) return;
    const int availableWidth = m_statusLabel->width() > 20 ? m_statusLabel->width() : 360;
    m_statusLabel->setText(m_statusLabel->fontMetrics().elidedText(
        m_statusText, Qt::ElideMiddle, availableWidth));
}

void ProjectPromptResultDialog::buildUi(const QString& promptTitle) {
    if (m_viewerMode == MarkdownViewerMode::ProjectPromptResult) {
        QString shortPrompt = promptTitle.simplified().left(70);
        if (promptTitle.simplified().length() > 70) shortPrompt += "...";
        setWindowTitle("AI Project Custom Prompt Result — " + shortPrompt);

        QRect avail = QApplication::primaryScreen()
                          ? QApplication::primaryScreen()->availableGeometry()
                          : QRect(0, 0, 1440, 900);
        if (parentWidget() && parentWidget()->screen()) {
            avail = parentWidget()->screen()->availableGeometry();
        }
        int w = qMin(1260, qMax(800, avail.width() - 80));
        int h = qMin(820, qMax(560, avail.height() - 80));
        resize(w, h);
        int x = avail.x() + (avail.width() - w) / 2;
        int y = qMax(avail.y() + 32, avail.y() + (avail.height() - h) / 2);
        move(x, y);
    }

    auto* mainLay = new QVBoxLayout(this);
    mainLay->setContentsMargins(8, 8, 8, 8);
    mainLay->setSpacing(6);

    m_topBarWidget = new QWidget(this);
    auto* topBar = new QVBoxLayout(m_topBarWidget);
    topBar->setContentsMargins(0, 0, 0, 0);
    topBar->setSpacing(4);
    auto* statusRow = new QHBoxLayout();
    auto* actionRow = new QHBoxLayout();
    statusRow->setSpacing(6);
    actionRow->setSpacing(6);

    m_statusLabel = new QLabel("AI: Generating Markdown response...", m_topBarWidget);
    m_statusLabel->setObjectName(QStringLiteral("resultStatusLabel"));
    m_statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_statusLabel->setMinimumWidth(0);
    m_statusLabel->setStyleSheet("color: palette(link); font-weight: bold;");
    setStatusText(m_statusLabel->text());

    m_cancelBtn = new QPushButton("Cancel Generation", m_topBarWidget);
    ColorScheme::applyActionButtonStyle(m_cancelBtn, SemanticColor::Error);

    m_continueGenBtn = new QPushButton("Continue Generation", m_topBarWidget);
    m_continueGenBtn->setToolTip("Continue generating from where the response stopped, preserving previous context");
    ColorScheme::applyActionButtonStyle(m_continueGenBtn, SemanticColor::Success);
    m_continueGenBtn->hide();

    m_newAgentTaskBtn = new QPushButton("New Agent Task...", m_topBarWidget);
    m_newAgentTaskBtn->setObjectName(QStringLiteral("newAgentTaskButton"));
    m_newAgentTaskBtn->setToolTip("Open Agent Task Wizard with this result prefilled as the agent's goal");
    ColorScheme::applyActionButtonStyle(m_newAgentTaskBtn, SemanticColor::Success);
    m_newAgentTaskBtn->hide();

    const QString modeBtnStyle =
        "QPushButton { background-color: palette(button); color: palette(button-text); border: 1px solid palette(mid); "
        "border-radius: 4px; padding: 4px 8px; font-size: 11px; font-weight: bold; }"
        "QPushButton:hover { background-color: palette(midlight); }"
        "QPushButton:checked { background-color: palette(highlight); color: palette(highlighted-text); border-color: palette(highlight); }";

    m_rawModeBtn = new QPushButton("Raw Markdown", m_topBarWidget);
    m_rawModeBtn->setToolTip("View and edit raw Markdown source");
    m_rawModeBtn->setCheckable(true);
    m_rawModeBtn->setStyleSheet(modeBtnStyle);

    m_renderedModeBtn = new QPushButton("Rendered", m_topBarWidget);
    m_renderedModeBtn->setToolTip("View rendered Markdown");
    m_renderedModeBtn->setCheckable(true);
    m_renderedModeBtn->setStyleSheet(modeBtnStyle);

    m_extendedModeBtn = new QPushButton("Files & Code", m_topBarWidget);
    m_extendedModeBtn->setToolTip("Inspect extracted files and code fragments");
    m_extendedModeBtn->setCheckable(true);
    m_extendedModeBtn->setChecked(true);
    m_extendedModeBtn->setStyleSheet(modeBtnStyle);

    m_copyMdBtn = new QPushButton("Copy Markdown", m_topBarWidget);
    m_saveMdBtn = new QPushButton("Save .md...", m_topBarWidget);
    ColorScheme::applyActionButtonStyle(m_saveMdBtn, SemanticColor::Accent);
    m_openMdInTabBtn = new QPushButton("Open in Editor", m_topBarWidget);

    statusRow->addWidget(m_statusLabel, 1);
    statusRow->addWidget(m_cancelBtn);
    statusRow->addWidget(m_continueGenBtn);
    statusRow->addWidget(m_newAgentTaskBtn);
    actionRow->addWidget(m_rawModeBtn);
    actionRow->addWidget(m_renderedModeBtn);
    actionRow->addWidget(m_extendedModeBtn);
    actionRow->addStretch();
    actionRow->addWidget(m_copyMdBtn);
    actionRow->addWidget(m_openMdInTabBtn);
    actionRow->addWidget(m_saveMdBtn);
    topBar->addLayout(statusRow);
    topBar->addLayout(actionRow);
    mainLay->addWidget(m_topBarWidget);

    auto* mainSplitter = new QSplitter(Qt::Horizontal, this);
    mainSplitter->setChildrenCollapsible(true);

    // Левая панель: Markdown-документ (Rendered / Raw)
    m_leftStack = new QStackedWidget(mainSplitter);
    m_renderedView = new QTextBrowser(m_leftStack);
    m_renderedView->setReadOnly(true);
    MarkdownRenderer::configureViewer(m_renderedView);

    m_rawView = new SafePlainTextEdit(m_leftStack);
    m_rawView->setReadOnly(m_viewerMode == MarkdownViewerMode::MarkdownDocumentViewer);
    QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    monoFont.setPointSize(10);
    m_rawView->setFont(monoFont);

    auto scheme = ColorScheme::loadByName(ConfigManager::instance().activeTheme());
    QString edStyle = QString("QPlainTextEdit { background-color: %1; color: %2; selection-background-color: %3; }")
                          .arg(scheme.editorBg.name(), scheme.editorFg.name(), scheme.selectionBg.name());
    m_rawView->setStyleSheet(edStyle);

    connect(&ConfigManager::instance(), &ConfigManager::themeChanged, this, [this](const QString& themeName) {
        const ColorScheme updatedScheme = ColorScheme::loadByName(themeName);
        const QString updatedStyle = QString("QPlainTextEdit { background-color: %1; color: %2; selection-background-color: %3; }")
                                         .arg(updatedScheme.editorBg.name(), updatedScheme.editorFg.name(),
                                              updatedScheme.selectionBg.name());
        m_rawView->setStyleSheet(updatedStyle);
        m_snippetCodeEdit->setStyleSheet(updatedStyle);
        m_snippetHighlighter->setColorScheme(updatedScheme);
        renderMarkdownView(false);
    });

    m_leftStack->addWidget(m_renderedView);
    m_leftStack->addWidget(m_rawView);

    // Правая панель: Извлечённые файлы и фрагменты кода
    m_rightPane = new QWidget(mainSplitter);
    auto* rightLay = new QVBoxLayout(m_rightPane);
    rightLay->setContentsMargins(0, 0, 0, 0);
    rightLay->setSpacing(6);

    auto* rightHdrRow = new QHBoxLayout();
    auto* rightTitle = new QLabel("<b>Extracted Files & Code Fragments</b>", m_rightPane);
    m_saveAllFilesBtn = new QPushButton("Save All Detected Files...", m_rightPane);
    m_saveAllFilesBtn->setToolTip("Save all extracted code blocks that have a detected file path");
    m_saveAllFilesBtn->setEnabled(false);
    rightHdrRow->addWidget(rightTitle, 1);
    rightHdrRow->addWidget(m_saveAllFilesBtn);
    rightLay->addLayout(rightHdrRow);

    auto* rightSplit = new QSplitter(Qt::Vertical, m_rightPane);
    rightSplit->setChildrenCollapsible(false);

    m_snippetTree = new QTreeWidget(rightSplit);
    m_snippetTree->setColumnCount(3);
    m_snippetTree->setHeaderLabels({"#", "File / Fragment", "Lang / Lines"});
    m_snippetTree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_snippetTree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_snippetTree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_snippetTree->setAlternatingRowColors(true);
    m_snippetTree->setRootIsDecorated(false);
    m_snippetTree->setContextMenuPolicy(Qt::CustomContextMenu);

    auto* previewBox = new QWidget(rightSplit);
    auto* previewLay = new QVBoxLayout(previewBox);
    previewLay->setContentsMargins(0, 0, 0, 0);
    previewLay->setSpacing(4);

    m_snippetHeaderLabel = new QLabel("Select a file or code fragment above to preview, diff, or open.", previewBox);
    m_snippetHeaderLabel->setStyleSheet("color: palette(placeholder-text); font-size: 11px; font-weight: bold;");
    m_snippetHeaderLabel->setWordWrap(true);

    m_snippetCodeEdit = new SafePlainTextEdit(previewBox);
    m_snippetCodeEdit->setReadOnly(true); // Редактирование разрешено только в режиме View Raw Markdown
    m_snippetCodeEdit->setFont(monoFont);
    m_snippetCodeEdit->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_snippetCodeEdit->setStyleSheet(edStyle);

    m_snippetHighlighter = new LexicalHighlighter(m_snippetCodeEdit->document());
    m_snippetHighlighter->setColorScheme(scheme);

    // Ряд 1: Работа с файлами проекта (Replace in Editor, Diff) и открытие в новой вкладке
    auto* snippetActionRow1 = new QHBoxLayout();
    m_replaceInEditorBtn = new QPushButton("Open && Replace in Editor (Unsaved)", previewBox);
    m_replaceInEditorBtn->setToolTip(
        "Open the matching project file in the editor and replace its content with this code without saving to disk");
    ColorScheme::applyActionButtonStyle(m_replaceInEditorBtn, SemanticColor::Warning);

    m_diffWithProjectBtn = new QPushButton("View Diff...", previewBox);
    m_diffWithProjectBtn->setToolTip("Compare existing project file on disk with this generated code");
    ColorScheme::applyActionButtonStyle(m_diffWithProjectBtn, SemanticColor::Info);

    m_openSnippetTabBtn = new QPushButton("Open as New Tab", previewBox);
    m_openSnippetTabBtn->setToolTip("Open this code fragment in a new untitled editor tab");

    snippetActionRow1->addWidget(m_replaceInEditorBtn);
    snippetActionRow1->addWidget(m_diffWithProjectBtn);
    snippetActionRow1->addStretch();
    snippetActionRow1->addWidget(m_openSnippetTabBtn);

    // Ряд 2: Копирование и сохранение на диск
    auto* snippetActionRow2 = new QHBoxLayout();
    m_copySnippetBtn = new QPushButton("Copy Block", previewBox);
    m_copySelectedSnippetBtn = new QPushButton("Copy Selected", previewBox);
    m_saveSnippetBtn = new QPushButton("Save File / Fragment As...", previewBox);
    ColorScheme::applyActionButtonStyle(m_saveSnippetBtn, SemanticColor::Success);

    snippetActionRow2->addWidget(m_copySnippetBtn);
    snippetActionRow2->addWidget(m_copySelectedSnippetBtn);
    snippetActionRow2->addStretch();
    snippetActionRow2->addWidget(m_saveSnippetBtn);

    previewLay->addWidget(m_snippetHeaderLabel);
    previewLay->addWidget(m_snippetCodeEdit, 1);
    previewLay->addLayout(snippetActionRow1);
    previewLay->addLayout(snippetActionRow2);

    rightSplit->addWidget(m_snippetTree);
    rightSplit->addWidget(previewBox);
    rightSplit->setStretchFactor(0, 1);
    rightSplit->setStretchFactor(1, 2);
    rightSplit->setSizes({210, 460});

    rightLay->addWidget(rightSplit, 1);

    mainSplitter->addWidget(m_leftStack);
    mainSplitter->addWidget(m_rightPane);
    mainSplitter->setStretchFactor(0, 3);
    mainSplitter->setStretchFactor(1, 2);
    mainSplitter->setSizes({700, 540});

    mainLay->addWidget(mainSplitter, 1);

    m_followUpBox = new QWidget(this);
    auto* followUpLay = new QHBoxLayout(m_followUpBox);
    followUpLay->setContentsMargins(0, 4, 0, 0);
    followUpLay->setSpacing(6);

    m_followUpEdit = new SafePlainTextEdit(m_followUpBox);
    m_followUpEdit->setPlaceholderText("Continue request / ask follow-up question (previous project context and AI responses are preserved)...");
    m_followUpEdit->setMaximumHeight(64);
    m_followUpEdit->setEnabled(false);

    m_sendFollowUpBtn = new QPushButton("Continue / Send\nFollow-up", m_followUpBox);
    m_sendFollowUpBtn->setMinimumHeight(56);
    ColorScheme::applyActionButtonStyle(m_sendFollowUpBtn, SemanticColor::Accent, 6, 14);
    m_sendFollowUpBtn->setEnabled(false);

    followUpLay->addWidget(m_followUpEdit, 1);
    if (m_promptEnhancer) {
        m_enhanceFollowUpBtn = m_promptEnhancer->createButton(
            m_followUpBox, m_followUpEdit, m_sendFollowUpBtn,
            [this]() {
                PromptEnhancementRequest request;
                request.conversationHistory = m_conversationHistory;
                return request;
            });
        m_enhanceFollowUpBtn->setObjectName(QStringLiteral("followUpEnhanceButton"));
        m_enhanceFollowUpBtn->setEnabled(false);
        m_enhanceFollowUpBtn->setMinimumHeight(56);
        followUpLay->addWidget(m_enhanceFollowUpBtn);
    }
    followUpLay->addWidget(m_sendFollowUpBtn);
    m_followUpBox->setVisible(m_allowFollowUp);
    mainLay->addWidget(m_followUpBox);

    connect(m_continueGenBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onContinueCutOffClicked);
    connect(m_newAgentTaskBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onNewAgentTaskClicked);
    connect(m_sendFollowUpBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onSendFollowUpClicked);

    m_replaceInEditorBtn->setEnabled(false);
    m_diffWithProjectBtn->setEnabled(false);
    m_copySnippetBtn->setEnabled(false);
    m_copySelectedSnippetBtn->setEnabled(false);
    m_openSnippetTabBtn->setEnabled(false);
    m_saveSnippetBtn->setEnabled(false);

    connect(m_cancelBtn, &QPushButton::clicked, this, [this]() {
        if (!m_taskId.isEmpty()) emit cancelTaskRequested(m_taskId);
    });
    connect(m_rawModeBtn, &QPushButton::clicked, this, [this]() {
        setDisplaySubMode(MarkdownDisplaySubMode::RawMarkdown);
    });
    connect(m_renderedModeBtn, &QPushButton::clicked, this, [this]() {
        setDisplaySubMode(MarkdownDisplaySubMode::RenderedMarkdown);
    });
    connect(m_extendedModeBtn, &QPushButton::clicked, this, [this]() {
        setDisplaySubMode(MarkdownDisplaySubMode::ExtendedCodeView);
    });
    connect(m_copyMdBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onCopyFullMarkdown);
    connect(m_saveMdBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onSaveFullMarkdown);
    connect(m_openMdInTabBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onOpenFullMarkdownInEditor);

    connect(m_rawView, &QPlainTextEdit::textChanged, this, [this]() {
        if (m_leftStack->currentWidget() == m_rawView && !m_isStreaming && !m_updatingRenderedView) {
            m_markdownText = m_rawView->toPlainText();
            parseCodeSnippetsFromMarkdown();
            updateAgentFollowUpButtonState();
        }
    });

    connect(m_snippetTree, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem*, QTreeWidgetItem*) {
        onSnippetSelectionChanged();
    });
    connect(m_snippetTree, &QTreeWidget::customContextMenuRequested, this, &ProjectPromptResultDialog::onSnippetContextMenu);
    connect(m_snippetCodeEdit, &QPlainTextEdit::copyAvailable, m_copySelectedSnippetBtn, &QPushButton::setEnabled);

    connect(m_replaceInEditorBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onReplaceSnippetInEditor);
    connect(m_diffWithProjectBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onDiffSnippetWithProjectFile);
    connect(m_copySnippetBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onCopySnippetCode);
    connect(m_copySelectedSnippetBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onCopySelectedSnippetText);
    connect(m_saveSnippetBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onSaveSnippetAsFile);
    connect(m_openSnippetTabBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onOpenSnippetInEditor);
    connect(m_saveAllFilesBtn, &QPushButton::clicked, this, &ProjectPromptResultDialog::onSaveAllDetectedFiles);

    m_streamRenderTimer.setSingleShot(true);
    connect(&m_streamRenderTimer, &QTimer::timeout, this, &ProjectPromptResultDialog::onStreamRenderTick);

    QScrollBar* vbar = m_renderedView->verticalScrollBar();
    connect(vbar, &QScrollBar::valueChanged, this, [this, vbar](int val) {
        if (m_updatingRenderedView) return;
        m_followStreamScroll = (vbar->maximum() == 0) || (val >= vbar->maximum() - 20);
    });
    connect(vbar, &QScrollBar::sliderReleased, this, [this]() {
        if (m_isStreaming && !m_streamRenderTimer.isActive()) {
            m_streamRenderTimer.start(50);
        }
    });

    updateAgentFollowUpButtonState();
}

void ProjectPromptResultDialog::setAgentFollowUpEnabled(bool enabled) {
    m_agentFollowUpEnabled = enabled;
    updateAgentFollowUpButtonState();
}

void ProjectPromptResultDialog::updateAgentFollowUpButtonState() {
    if (!m_newAgentTaskBtn) return;
    const bool showBtn = m_agentFollowUpEnabled &&
                         m_viewerMode == MarkdownViewerMode::ProjectPromptResult;
    m_newAgentTaskBtn->setVisible(showBtn);
    const QString currentText = (m_leftStack && m_leftStack->currentWidget() == m_rawView)
                                    ? m_rawView->toPlainText()
                                    : m_markdownText;
    m_newAgentTaskBtn->setEnabled(showBtn && !m_isStreaming && !currentText.trimmed().isEmpty());
}

void ProjectPromptResultDialog::setDisplaySubMode(MarkdownDisplaySubMode subMode) {
    if (m_subMode == MarkdownDisplaySubMode::RawMarkdown && subMode != MarkdownDisplaySubMode::RawMarkdown) {
        m_markdownText = m_rawView->toPlainText();
    }
    m_subMode = subMode;

    if (m_rawModeBtn) m_rawModeBtn->setChecked(subMode == MarkdownDisplaySubMode::RawMarkdown);
    if (m_renderedModeBtn) m_renderedModeBtn->setChecked(subMode == MarkdownDisplaySubMode::RenderedMarkdown);
    if (m_extendedModeBtn) m_extendedModeBtn->setChecked(subMode == MarkdownDisplaySubMode::ExtendedCodeView);

    if (subMode == MarkdownDisplaySubMode::RawMarkdown) {
        m_updatingRenderedView = true;
        m_rawView->setReadOnly(m_isStreaming || m_viewerMode == MarkdownViewerMode::MarkdownDocumentViewer);
        m_rawView->setPlainText(m_markdownText);
        m_updatingRenderedView = false;
        m_leftStack->setCurrentWidget(m_rawView);
        if (m_rightPane) m_rightPane->hide();
    } else if (subMode == MarkdownDisplaySubMode::RenderedMarkdown) {
        m_leftStack->setCurrentWidget(m_renderedView);
        if (m_rightPane) m_rightPane->hide();
        renderMarkdownView(false);
    } else {
        m_leftStack->setCurrentWidget(m_renderedView);
        if (m_rightPane) m_rightPane->show();
        renderMarkdownView(false);
        parseCodeSnippetsFromMarkdown();
    }
}

void ProjectPromptResultDialog::setDocumentContent(const QString& markdownText, const QString& projectRootPath) {
    QString cleanRoot = projectRootPath.isEmpty() ? QString() : QDir::cleanPath(projectRootPath);
    if (m_projectRootPath != cleanRoot) {
        m_projectRootPath = cleanRoot;
    }
    refreshProjectFilesIndex();
    m_isStreaming = false;
    m_streamRenderTimer.stop();
    m_markdownText = markdownText;
    setDisplaySubMode(m_subMode);
    updateAgentFollowUpButtonState();
}

void ProjectPromptResultDialog::setWebSourcesMarkdown(const QString& markdownText) {
    if (m_webSourcesMarkdown == markdownText) return;
    m_webSourcesMarkdown = markdownText;
    renderMarkdownView(false);
}

void ProjectPromptResultDialog::refreshProjectFilesIndex() {
    m_projectFiles.clear();
    if (m_projectRootPath.isEmpty() || !QDir(m_projectRootPath).exists()) return;

    const auto& cfgMgr = ConfigManager::instance();
    QDir rootDir(m_projectRootPath);

    auto scanDir = [&](auto& self, const QString& currentDirPath) -> void {
        QDir dir(currentDirPath);
        const QFileInfoList subDirs = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden,
                                                        QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo& subFi : subDirs) {
            if (subFi.isSymLink() || cfgMgr.isDirectoryIgnoredForSummary(subFi.fileName())) continue;
            self(self, subFi.absoluteFilePath());
        }
        const QFileInfoList files = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot,
                                                      QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo& fileFi : files) {
            if (fileFi.suffix().compare("aide", Qt::CaseInsensitive) == 0) continue;
            QString rel = rootDir.relativeFilePath(fileFi.absoluteFilePath());
            rel.replace('\\', '/');
            m_projectFiles.append(rel);
        }
    };

    scanDir(scanDir, m_projectRootPath);
}

QString ProjectPromptResultDialog::resolveExistingProjectFile(const QString& suggestedPath) const {
    if (m_projectRootPath.isEmpty() || suggestedPath.trimmed().isEmpty()) return {};

    QString clean = QDir::cleanPath(suggestedPath.trimmed());
    clean.replace('\\', '/');
    while (clean.startsWith("./")) clean.remove(0, 2);
    while (clean.startsWith('/')) clean.remove(0, 1);
    if (clean.isEmpty()) return {};

    QFileInfo directFi(QDir(m_projectRootPath).filePath(clean));
    if (directFi.exists() && directFi.isFile()) {
        return directFi.absoluteFilePath();
    }

    QString suffixTarget = "/" + clean;
    QStringList matches;
    for (const QString& rel : m_projectFiles) {
        if (rel.compare(clean, Qt::CaseInsensitive) == 0) {
            return QFileInfo(QDir(m_projectRootPath).filePath(rel)).absoluteFilePath();
        }
        if (rel.endsWith(suffixTarget, Qt::CaseInsensitive)) {
            matches.append(rel);
        }
    }

    if (matches.size() == 1) {
        return QFileInfo(QDir(m_projectRootPath).filePath(matches.first())).absoluteFilePath();
    }
    if (matches.size() > 1) {
        std::sort(matches.begin(), matches.end(), [](const QString& a, const QString& b) {
            return a.length() < b.length();
        });
        return QFileInfo(QDir(m_projectRootPath).filePath(matches.first())).absoluteFilePath();
    }
    return {};
}

void ProjectPromptResultDialog::beginFollowUpStream(const QString& newTaskId,
                                                    const QString& displayFollowUp,
                                                    bool seamlessAppend) {
    if (!m_allowFollowUp) return;
    if (m_promptEnhancer) m_promptEnhancer->cancelEnhancement(m_followUpEdit);
    m_taskId = newTaskId;
    m_isStreaming = true;
    m_followStreamScroll = true;
    m_currentTurnAssistantText.clear();
    m_rawView->setReadOnly(true);

    if (!seamlessAppend && !displayFollowUp.trimmed().isEmpty()) {
        if (!m_markdownText.endsWith('\n')) m_markdownText += "\n";
        m_markdownText += QString("\n---\n### Follow-up Prompt\n> %1\n\n").arg(displayFollowUp.trimmed());
    }

    m_cancelBtn->show();
    m_continueGenBtn->hide();
    m_followUpEdit->setEnabled(false);
    m_sendFollowUpBtn->setEnabled(false);
    if (m_enhanceFollowUpBtn) m_enhanceFollowUpBtn->setEnabled(false);
    m_statusLabel->setStyleSheet("color: palette(link); font-weight: bold;");
    setStatusText("AI: Continuing Markdown response...");
    updateAgentFollowUpButtonState();
    renderMarkdownView(true);
}

void ProjectPromptResultDialog::appendStreamChunk(const QString& chunk) {
    if (chunk.isEmpty()) return;
    m_currentTurnAssistantText += chunk;
    m_markdownText += chunk;
    setStatusText(QString("AI: Streaming Markdown response (%1 chars)...").arg(m_markdownText.length()));

    if (!m_streamRenderTimer.isActive()) {
        int delayMs = qBound(120, m_markdownText.length() / 120, 420);
        m_streamRenderTimer.start(delayMs);
    }
}

void ProjectPromptResultDialog::showAutoReviewProgress() {
    if (!m_isStreaming) return;
    setStatusText(QStringLiteral("AI: Auto-reviewing the buffered draft response..."));
}

void ProjectPromptResultDialog::finalizeResponse(const QString& fullMarkdownText, bool autoReviewed) {
    m_isStreaming = false;
    m_streamRenderTimer.stop();

    if (m_conversationHistory.isEmpty() && !fullMarkdownText.trimmed().isEmpty() && m_markdownText.isEmpty()) {
        m_markdownText = fullMarkdownText;
        m_currentTurnAssistantText = fullMarkdownText;
    }

    if (!m_currentTurnUserPrompt.isEmpty() && !m_currentTurnAssistantText.isEmpty()) {
        m_conversationHistory.append({"user", m_currentTurnUserPrompt});
        m_conversationHistory.append({"assistant", m_currentTurnAssistantText});
        m_currentTurnUserPrompt.clear();
        m_currentTurnAssistantText.clear();
    }

    m_rawView->setReadOnly(m_viewerMode == MarkdownViewerMode::MarkdownDocumentViewer);
    m_cancelBtn->hide();
    m_continueGenBtn->setVisible(m_allowFollowUp);
    m_followUpEdit->setEnabled(m_allowFollowUp);
    m_sendFollowUpBtn->setEnabled(m_allowFollowUp);
    if (m_enhanceFollowUpBtn) m_enhanceFollowUpBtn->setEnabled(m_allowFollowUp);
    m_followUpBox->setVisible(m_allowFollowUp);
    renderMarkdownView(false);
    parseCodeSnippetsFromMarkdown();
    updateAgentFollowUpButtonState();

    m_statusLabel->setStyleSheet("color: palette(link); font-weight: bold;");
    setStatusText(QString(autoReviewed ? "Completed after auto-review: %1 chars | Extracted %2 code block(s)"
                                       : "Completed: %1 chars | Extracted %2 code block(s)")
                      .arg(m_markdownText.length())
                      .arg(m_snippets.size()));
}

void ProjectPromptResultDialog::markFailedOrCancelled(const QString& message) {
    m_isStreaming = false;
    m_streamRenderTimer.stop();

    if (!m_currentTurnUserPrompt.isEmpty() && !m_currentTurnAssistantText.isEmpty()) {
        m_conversationHistory.append({"user", m_currentTurnUserPrompt});
        m_conversationHistory.append({"assistant", m_currentTurnAssistantText});
        m_currentTurnUserPrompt.clear();
        m_currentTurnAssistantText.clear();
    }

    m_rawView->setReadOnly(m_viewerMode == MarkdownViewerMode::MarkdownDocumentViewer);
    m_cancelBtn->hide();
    m_continueGenBtn->setVisible(m_allowFollowUp && !m_markdownText.trimmed().isEmpty());
    m_followUpEdit->setEnabled(m_allowFollowUp);
    m_sendFollowUpBtn->setEnabled(m_allowFollowUp);
    if (m_enhanceFollowUpBtn) m_enhanceFollowUpBtn->setEnabled(m_allowFollowUp);
    m_followUpBox->setVisible(m_allowFollowUp);
    m_statusLabel->setStyleSheet("color: palette(bright-text); font-weight: bold;");
    setStatusText(message);
    renderMarkdownView(false);
    parseCodeSnippetsFromMarkdown();
    updateAgentFollowUpButtonState();
}

void ProjectPromptResultDialog::renderMarkdownView(bool scrollToBottom) {
    QString displayMarkdown = m_webSourcesMarkdown;
    if (!m_markdownText.isEmpty()) {
        if (!displayMarkdown.isEmpty()) displayMarkdown += QStringLiteral("\n\n---\n\n");
        displayMarkdown += m_markdownText;
    }
    m_updatingRenderedView = true;
    if (m_leftStack->currentWidget() == m_rawView) {
        QScrollBar* rawBar = m_rawView->verticalScrollBar();
        int oldRawPos = rawBar->value();
        bool rawAtBottom = (rawBar->maximum() == 0) || (oldRawPos >= rawBar->maximum() - 20);
        m_rawView->setUpdatesEnabled(false);
        m_rawView->setPlainText(displayMarkdown);
        rawBar->setValue((scrollToBottom && rawAtBottom) ? rawBar->maximum() : oldRawPos);
        m_rawView->setUpdatesEnabled(true);
    } else {
        QScrollBar* vbar = m_renderedView->verticalScrollBar();
        int oldScroll = vbar->value();
        m_renderedView->setUpdatesEnabled(false);
        m_renderedView->setHtml(MarkdownRenderer::toHtml(displayMarkdown));
        if (scrollToBottom && m_followStreamScroll) {
            vbar->setValue(vbar->maximum());
        } else {
            vbar->setValue(oldScroll);
        }
        m_renderedView->setUpdatesEnabled(true);
    }
    m_updatingRenderedView = false;
}

void ProjectPromptResultDialog::onStreamRenderTick() {
    if (!m_isStreaming) return;
    if (m_renderedView->verticalScrollBar()->isSliderDown() ||
        m_rawView->verticalScrollBar()->isSliderDown()) {
        m_streamRenderTimer.start(100);
        return;
    }
    renderMarkdownView(m_followStreamScroll);
    parseCodeSnippetsFromMarkdown();
}

void ProjectPromptResultDialog::onCopyFullMarkdown() {
    QApplication::clipboard()->setText(m_markdownText);
    setStatusText("Full Markdown copied to clipboard.");
}

void ProjectPromptResultDialog::onSaveFullMarkdown() {
    QString baseDir = ConfigManager::instance().resolveInitialDialogDir(m_projectRootPath);
    QString defaultFile = QDir(baseDir).filePath("project_ai_response.md");
    QString path = QFileDialog::getSaveFileName(
        this, "Save Markdown Document", defaultFile, "Markdown Files (*.md *.markdown);;All Files (*)");
    if (path.isEmpty()) return;

    ConfigManager::instance().setLastDialogDir(path);
    bool proceed = true;
    emit filesAboutToBeSaved({path}, &proceed);
    if (!proceed) return;

    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, "Save Error",
                             "Failed to open file for writing:\n" + path + "\n\n" + f.errorString());
        return;
    }
    const QByteArray raw = m_markdownText.toUtf8();
    if (f.write(raw) != raw.size() || !f.commit()) {
        QMessageBox::warning(this, "Save Error",
                             "Failed to save Markdown document:\n" + path + "\n\n" + f.errorString());
        return;
    }
    setStatusText("Saved Markdown document to: " + QDir::toNativeSeparators(path));
    emit fileSavedToDisk(path);
}

void ProjectPromptResultDialog::onOpenFullMarkdownInEditor() {
    emit openContentInEditorRequested("project_ai_response.md", m_markdownText, "markdown");
}

void ProjectPromptResultDialog::onNewAgentTaskClicked() {
    if (m_isStreaming) return;
    const QString rawMarkdown = (m_leftStack && m_leftStack->currentWidget() == m_rawView)
                                    ? m_rawView->toPlainText().trimmed()
                                    : m_markdownText.trimmed();
    if (rawMarkdown.isEmpty()) return;
    emit startAgentTaskRequested(rawMarkdown);
}

void ProjectPromptResultDialog::onContinueCutOffClicked() {
    if (m_isStreaming || !m_allowFollowUp) return;
    QString contPrompt = QStringLiteral(
        "Continue generating the response from the exact line/character where you stopped. "
        "Do NOT repeat already generated text or headings.");
    m_currentTurnUserPrompt = contPrompt;
    emit continueRequestTriggered(this, m_systemPrompt, m_conversationHistory, contPrompt, true);
}

void ProjectPromptResultDialog::onSendFollowUpClicked() {
    if (m_isStreaming || !m_allowFollowUp) return;
    QString followUp = m_followUpEdit->toPlainText().trimmed();
    if (followUp.isEmpty()) {
        onContinueCutOffClicked();
        return;
    }
    ConfigManager::instance().setLastCustomPrompt(followUp);
    m_followUpEdit->clear();
    m_currentTurnUserPrompt = followUp;
    emit continueRequestTriggered(this, m_systemPrompt, m_conversationHistory, followUp, false);
}

QString ProjectPromptResultDialog::normalizeAndValidatePathCandidate(QString candidate, bool requireKnownOrLowerExt) {
    candidate = candidate.trimmed();
    while (!candidate.isEmpty() &&
           (candidate.startsWith('`') || candidate.startsWith('\'') ||
            candidate.startsWith('"') || candidate.startsWith('*') ||
            candidate.startsWith('(') || candidate.startsWith('['))) {
        candidate.remove(0, 1);
    }
    while (!candidate.isEmpty() &&
           (candidate.endsWith('`') || candidate.endsWith('\'') ||
            candidate.endsWith('"') || candidate.endsWith('*') ||
            candidate.endsWith(':') || candidate.endsWith(';') ||
            candidate.endsWith(',') || candidate.endsWith(')') ||
            candidate.endsWith(']'))) {
        candidate.chop(1);
    }

    candidate.replace('\\', '/');
    while (candidate.startsWith("./")) candidate.remove(0, 2);
    while (candidate.startsWith('/')) candidate.remove(0, 1);

    if (candidate.isEmpty() || candidate.contains("..") || candidate.contains("//")) {
        return {};
    }
    if (candidate.startsWith("http:", Qt::CaseInsensitive) ||
        candidate.startsWith("https:", Qt::CaseInsensitive)) {
        return {};
    }

    QFileInfo fi(candidate);
    QString fileName = fi.fileName();
    QString ext = fi.suffix();

    const QStringList allowedNames = ConfigManager::instance().aiBehavior().summaryAllowedFilenames;
    if (ext.isEmpty()) {
        for (const QString& specialName : allowedNames) {
            if (fileName.compare(specialName.trimmed(), Qt::CaseInsensitive) == 0) {
                return candidate;
            }
        }
        return {};
    }

    if (ext.length() > 12 || !ext[0].isLetter()) {
        return {};
    }

    if (requireKnownOrLowerExt && !candidate.contains('/')) {
        if (ext != ext.toLower()) {
            return {};
        }
    }
    return candidate;
}

QString ProjectPromptResultDialog::detectFilePathFromLine(const QString& line) {
    QString clean = line.trimmed();
    if (clean.isEmpty()) return {};

    static const QRegularExpression rxBacktick(R"(`([^`]+)`)");
    auto btIt = rxBacktick.globalMatch(clean);
    while (btIt.hasNext()) {
        auto m = btIt.next();
        QString token = m.captured(1).trimmed();
        if (token.contains('(') || token.contains(')') || token.contains(' ')) continue;
        QString valid = normalizeAndValidatePathCandidate(token, false);
        if (!valid.isEmpty()) {
            return valid;
        }
    }

    static const QRegularExpression rxExplicitLabel(
        R"((?:^|[\s\*#\-])(?:File(?:\s*name)?|Path|Файл)\s*[:\-]\s*[`\*\"']*([A-Za-z0-9_\-\./\\]+(?:\.[A-Za-z][A-Za-z0-9_+\-]*)?))",
        QRegularExpression::CaseInsensitiveOption);
    auto lm = rxExplicitLabel.match(clean);
    if (lm.hasMatch()) {
        QString valid = normalizeAndValidatePathCandidate(lm.captured(1), false);
        if (!valid.isEmpty()) {
            return valid;
        }
    }

    static const QRegularExpression rxPath(
        R"((?:^|[\s:`\*#\-"\(\[])([A-Za-z0-9_\-\./\\]+\.[A-Za-z][A-Za-z0-9_+\-]*)(?=$|[\s:`\*\"'\)\],;]))");
    auto it = rxPath.globalMatch(clean);
    while (it.hasNext()) {
        auto m = it.next();
        QString valid = normalizeAndValidatePathCandidate(m.captured(1), true);
        if (!valid.isEmpty()) {
            return valid;
        }
    }
    return {};
}

QString ProjectPromptResultDialog::detectFilePathFromCodeComment(const QString& firstCodeLine) {
    QString trimmed = firstCodeLine.trimmed();
    if (trimmed.isEmpty()) return {};

    QString commentBody;
    if (trimmed.startsWith("//")) {
        int i = 2;
        while (i < trimmed.length() && trimmed[i] == '/') ++i;
        commentBody = trimmed.mid(i).trimmed();
    } else if (trimmed.startsWith("/*")) {
        commentBody = trimmed.mid(2);
        if (commentBody.endsWith("*/")) commentBody.chop(2);
        commentBody = commentBody.trimmed();
    } else if (trimmed.startsWith("--")) {
        commentBody = trimmed.mid(2).trimmed();
    } else if (trimmed.startsWith('#')) {
        if (trimmed.startsWith("#!")) return {};
        static const QRegularExpression rxPreproc(
            R"(^#\s*(?:include|pragma|ifndef|ifdef|if|elif|else|endif|define|undef|error|warning|line|import|using|region|endregion)\b)",
            QRegularExpression::CaseInsensitiveOption);
        if (rxPreproc.match(trimmed).hasMatch()) {
            return {};
        }
        int i = 1;
        while (i < trimmed.length() && trimmed[i] == '#') ++i;
        commentBody = trimmed.mid(i).trimmed();
    } else {
        return {};
    }

    if (commentBody.isEmpty()) return {};

    static const QRegularExpression rxPrefix(
        R"(^(?:File(?:\s*name)?|Path|Файл)\s*[:\-]\s*)",
        QRegularExpression::CaseInsensitiveOption);
    commentBody.remove(rxPrefix);
    commentBody = commentBody.trimmed();

    static const QRegularExpression rxCommentPath(
        R"(^[`\*\"']*([A-Za-z0-9_\-\./\\]+(?:\.[A-Za-z][A-Za-z0-9_+\-]*)?)[`\*\"']*(?:\s*(?:[\-\—\|]|\(.*\)).*)?$)");
    auto m = rxCommentPath.match(commentBody);
    if (m.hasMatch()) {
        return normalizeAndValidatePathCandidate(m.captured(1), true);
    }
    return {};
}

QVector<ExtractedCodeSnippet> ProjectPromptResultDialog::extractSnippets(const QString& markdown) {
    QVector<ExtractedCodeSnippet> result;
    QString normalized = markdown;
    normalized.replace("\r\n", "\n");
    normalized.replace('\r', '\n');
    const QStringList lines = normalized.split('\n');

    bool inFence = false;
    QString fenceMarker;
    QString fenceLang;
    QString fenceHintPath;
    int fenceStartLine = 0;
    int lastFenceEndLine = -1;
    QStringList codeLines;

    for (int i = 0; i < lines.size(); ++i) {
        const QString& rawLine = lines[i];
        const QString trimmed = rawLine.trimmed();

        if (!inFence && trimmed.startsWith("```")) {
            int backticks = 0;
            while (backticks < trimmed.length() && trimmed[backticks] == '`') ++backticks;
            fenceMarker = QString(backticks, '`');

            QString info = trimmed.mid(backticks).trimmed();
            fenceLang.clear();
            fenceHintPath.clear();

            if (!info.isEmpty()) {
                int colonIdx = info.indexOf(':');
                int spaceIdx = info.indexOf(' ');
                if (colonIdx > 0) {
                    fenceLang = info.left(colonIdx).trimmed();
                    fenceHintPath = detectFilePathFromLine(info.mid(colonIdx + 1));
                } else if (spaceIdx > 0) {
                    fenceLang = info.left(spaceIdx).trimmed();
                    fenceHintPath = detectFilePathFromLine(info.mid(spaceIdx + 1));
                } else {
                    if (info.contains('.') || info.contains('/')) {
                        fenceHintPath = detectFilePathFromLine(info);
                        fenceLang = QFileInfo(fenceHintPath).suffix().toLower();
                    } else {
                        fenceLang = info.toLower();
                    }
                }
            }

            inFence = true;
            fenceStartLine = i;
            codeLines.clear();
            continue;
        }

        if (inFence) {
            if (trimmed.startsWith(fenceMarker) && trimmed.mid(fenceMarker.length()).trimmed().isEmpty()) {
                ExtractedCodeSnippet snip;
                snip.index = result.size() + 1;
                snip.language = fenceLang.isEmpty() ? "txt" : fenceLang;
                snip.code = codeLines.join('\n');

                QString detectedPath = fenceHintPath;
                if (detectedPath.isEmpty()) {
                    static const QRegularExpression rxHr(R"(^(?:-\s*){3,}$|^(?:\*\s*){3,}$\vert{}^(?:_\s*){3,}$)");
                    static const QRegularExpression rxLabelLine(
                        R"(^(?:[#]+|\*{1,2}|[-+]\s+\*{0,2})?\s*(?:File(?:\s*name)?|Path|Файл)\s*[:\-])",
                        QRegularExpression::CaseInsensitiveOption);

                    int minLine = qMax(lastFenceEndLine + 1, fenceStartLine - 25);
                    for (int prev = fenceStartLine - 1; prev >= minLine; --prev) {
                        QString prevLine = lines[prev].trimmed();
                        if (prevLine.isEmpty()) continue;
                        if (prevLine.startsWith("```") || rxHr.match(prevLine).hasMatch()) break;

                        bool isHeading = prevLine.startsWith('#');
                        bool isExplicitFileLabel = rxLabelLine.match(prevLine).hasMatch();
                        if (isHeading || isExplicitFileLabel) {
                            detectedPath = detectFilePathFromLine(prevLine);
                            break;
                        }
                    }

                    if (detectedPath.isEmpty()) {
                        for (int prev = fenceStartLine - 1; prev >= qMax(minLine, fenceStartLine - 3); --prev) {
                            QString prevLine = lines[prev].trimmed();
                            if (prevLine.isEmpty()) continue;
                            if (prevLine.startsWith("```") || rxHr.match(prevLine).hasMatch()) break;
                            QString stripped = prevLine;
                            stripped.remove(QRegularExpression(R"(^[\s\*_`#\-:]+|[\s\*_`#\-:]+$)"));
                            if (!stripped.contains(' ')) {
                                detectedPath = normalizeAndValidatePathCandidate(stripped, true);
                            }
                            break;
                        }
                    }
                }

                if (detectedPath.isEmpty() && !codeLines.isEmpty()) {
                    detectedPath = detectFilePathFromCodeComment(codeLines.first());
                }

                snip.suggestedFilePath = detectedPath;
                if (!detectedPath.isEmpty() && (snip.language == "txt" || snip.language.isEmpty())) {
                    snip.language = ConfigManager::instance().languageIdForFile(detectedPath);
                }

                snip.title = detectedPath.isEmpty()
                                 ? QString("Fragment #%1 (%2)").arg(snip.index).arg(snip.language)
                                 : detectedPath;

                result.append(snip);
                inFence = false;
                lastFenceEndLine = i;
                fenceMarker.clear();
                codeLines.clear();
            } else {
                codeLines.append(rawLine);
            }
        }
    }
    return result;
}

void ProjectPromptResultDialog::parseCodeSnippetsFromMarkdown() {
    QVector<ExtractedCodeSnippet> newSnippets = extractSnippets(m_markdownText);
    for (auto& snip : newSnippets) {
        if (!snip.suggestedFilePath.isEmpty()) {
            snip.matchedProjectFilePath = resolveExistingProjectFile(snip.suggestedFilePath);
        }
    }

    if (newSnippets.size() == m_snippets.size()) {
        bool identical = true;
        for (int i = 0; i < newSnippets.size(); ++i) {
            if (newSnippets[i].title != m_snippets[i].title ||
                newSnippets[i].matchedProjectFilePath != m_snippets[i].matchedProjectFilePath ||
                newSnippets[i].code != m_snippets[i].code ||
                newSnippets[i].language != m_snippets[i].language) {
                identical = false;
                break;
            }
        }
        if (identical && (!newSnippets.isEmpty() || m_snippetTree->topLevelItemCount() == 0)) {
            return;
        }
    }

    int prevRow = m_snippetTree->indexOfTopLevelItem(m_snippetTree->currentItem());
    m_snippets = std::move(newSnippets);

    m_snippetTree->setUpdatesEnabled(false);
    m_snippetTree->blockSignals(true);
    m_snippetTree->clear();

    int detectedFileCount = 0;
    for (const auto& s : m_snippets) {
        int lineCount = s.code.isEmpty() ? 0 : (s.code.count('\n') + 1);
        auto* item = new QTreeWidgetItem(m_snippetTree);
        item->setText(0, QString::number(s.index));

        if (!s.matchedProjectFilePath.isEmpty()) {
            QString relMatched = QDir(m_projectRootPath).relativeFilePath(s.matchedProjectFilePath);
            item->setText(1, QString("%1 [Existing]").arg(relMatched));
            item->setToolTip(1, QString("Matches existing project file:\n%1").arg(
                                    QDir::toNativeSeparators(s.matchedProjectFilePath)));
            item->setForeground(1, ColorScheme::semanticColor(SemanticColor::Info));
            ++detectedFileCount;
        } else if (!s.suggestedFilePath.isEmpty()) {
            item->setText(1, QString("%1 [New]").arg(s.title));
            item->setToolTip(1, QString("New file path suggested by AI: %1").arg(s.suggestedFilePath));
            item->setForeground(1, ColorScheme::semanticColor(SemanticColor::Success));
            ++detectedFileCount;
        } else {
            item->setText(1, s.title);
            item->setForeground(1, palette().color(QPalette::Text));
        }
        item->setText(2, QString("%1 (%2 L)").arg(s.language).arg(lineCount));
    }

    m_saveAllFilesBtn->setEnabled(detectedFileCount > 0);
    m_saveAllFilesBtn->setText(detectedFileCount > 0
                                   ? QString("Save All Detected Files (%1)...").arg(detectedFileCount)
                                   : "Save All Detected Files...");

    int targetRow = -1;
    if (!m_snippets.isEmpty()) {
        targetRow = (prevRow >= 0 && prevRow < m_snippets.size()) ? prevRow : 0;
        m_snippetTree->setCurrentItem(m_snippetTree->topLevelItem(targetRow));
    }

    m_snippetTree->blockSignals(false);
    m_snippetTree->setUpdatesEnabled(true);

    if (targetRow >= 0) {
        onSnippetSelectionChanged();
    } else {
        m_snippetCodeEdit->clear();
        m_snippetHeaderLabel->setText("No fenced code blocks (```) found in Markdown.");
        m_replaceInEditorBtn->setEnabled(false);
        m_diffWithProjectBtn->setEnabled(false);
        m_copySnippetBtn->setEnabled(false);
        m_openSnippetTabBtn->setEnabled(false);
        m_saveSnippetBtn->setEnabled(false);
    }
}

void ProjectPromptResultDialog::onSnippetSelectionChanged() {
    int row = m_snippetTree->indexOfTopLevelItem(m_snippetTree->currentItem());
    if (row < 0 || row >= m_snippets.size()) {
        m_replaceInEditorBtn->setEnabled(false);
        m_diffWithProjectBtn->setEnabled(false);
        m_copySnippetBtn->setEnabled(false);
        m_openSnippetTabBtn->setEnabled(false);
        m_saveSnippetBtn->setEnabled(false);
        return;
    }

    const auto& s = m_snippets[row];
    bool hasExistingMatch = !s.matchedProjectFilePath.isEmpty();

    if (hasExistingMatch) {
        QString relMatched = QDir(m_projectRootPath).relativeFilePath(s.matchedProjectFilePath);
        m_snippetHeaderLabel->setText(
            QString("Matched Project File: %1 | Language: %2 (use 'Open & Replace in Editor' or 'View Diff...')")
                .arg(relMatched, s.language));
        m_snippetHeaderLabel->setStyleSheet("color: palette(link); font-size: 11px; font-weight: bold;");
    } else if (!s.suggestedFilePath.isEmpty()) {
        m_snippetHeaderLabel->setText(
            QString("Detected New File: %1 | Language: %2")
                .arg(s.suggestedFilePath, s.language));
        m_snippetHeaderLabel->setStyleSheet("color: palette(link); font-size: 11px; font-weight: bold;");
    } else {
        m_snippetHeaderLabel->setText(
            QString("Fragment #%1 | Language: %2 (read-only preview; select lines to copy or save)")
                .arg(s.index)
                .arg(s.language));
        m_snippetHeaderLabel->setStyleSheet("color: palette(placeholder-text); font-size: 11px; font-weight: bold;");
    }

    QString targetForLang = hasExistingMatch ? s.matchedProjectFilePath : s.suggestedFilePath;
    QString langId = targetForLang.isEmpty()
                         ? s.language
                         : ConfigManager::instance().languageIdForFile(targetForLang);
    m_snippetHighlighter->setLanguage(langId);
    m_snippetCodeEdit->setPlainText(s.code);

    m_replaceInEditorBtn->setEnabled(hasExistingMatch);
    m_diffWithProjectBtn->setEnabled(hasExistingMatch);
    m_copySnippetBtn->setEnabled(true);
    m_openSnippetTabBtn->setEnabled(true);
    m_saveSnippetBtn->setEnabled(true);
}

void ProjectPromptResultDialog::onSnippetContextMenu(const QPoint& pos) {
    QTreeWidgetItem* item = m_snippetTree->itemAt(pos);
    if (!item) return;
    m_snippetTree->setCurrentItem(item);
    int row = m_snippetTree->indexOfTopLevelItem(item);
    if (row < 0 || row >= m_snippets.size()) return;

    const auto& s = m_snippets[row];
    bool hasExistingMatch = !s.matchedProjectFilePath.isEmpty();

    QMenu menu(this);
    QAction* replaceAct = menu.addAction("Open && Replace in Editor (Unsaved)",
                                         this, &ProjectPromptResultDialog::onReplaceSnippetInEditor);
    replaceAct->setEnabled(hasExistingMatch);

    QAction* diffAct = menu.addAction("View Diff with Project File...",
                                      this, &ProjectPromptResultDialog::onDiffSnippetWithProjectFile);
    diffAct->setEnabled(hasExistingMatch);

    menu.addSeparator();
    menu.addAction("Open as New Editor Tab", this, &ProjectPromptResultDialog::onOpenSnippetInEditor);
    menu.addAction("Copy Code Block", this, &ProjectPromptResultDialog::onCopySnippetCode);
    menu.addAction("Save File / Fragment As...", this, &ProjectPromptResultDialog::onSaveSnippetAsFile);
    menu.exec(m_snippetTree->viewport()->mapToGlobal(pos));
}

void ProjectPromptResultDialog::onCopySnippetCode() {
    QApplication::clipboard()->setText(m_snippetCodeEdit->toPlainText());
    if (m_statusLabel) setStatusText("Code block copied to clipboard.");
}

void ProjectPromptResultDialog::onCopySelectedSnippetText() {
    QTextCursor c = m_snippetCodeEdit->textCursor();
    QString txt = c.hasSelection() ? c.selectedText().replace(QChar(0x2029), '\n') : m_snippetCodeEdit->toPlainText();
    QApplication::clipboard()->setText(txt);
    if (m_statusLabel) setStatusText("Selected code fragment copied to clipboard.");
}

void ProjectPromptResultDialog::onSaveSnippetAsFile() {
    int row = m_snippetTree->indexOfTopLevelItem(m_snippetTree->currentItem());
    if (row < 0 || row >= m_snippets.size()) return;
    const auto& s = m_snippets[row];

    QTextCursor c = m_snippetCodeEdit->textCursor();
    QString contentToSave = m_snippetCodeEdit->toPlainText();
    if (c.hasSelection()) {
        auto ans = QMessageBox::question(
            this,
            "Save Code Fragment",
            "You have a selection in the code preview.\nSave ONLY the selected lines (Yes) or the ENTIRE code block (No)?",
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);
        if (ans == QMessageBox::Cancel) return;
        if (ans == QMessageBox::Yes) {
            contentToSave = c.selectedText().replace(QChar(0x2029), '\n');
        }
    }

    QString baseDir = ConfigManager::instance().resolveInitialDialogDir(m_projectRootPath);
    QString initialPath;
    if (!s.matchedProjectFilePath.isEmpty()) {
        initialPath = s.matchedProjectFilePath;
    } else if (!s.suggestedFilePath.isEmpty()) {
        initialPath = QDir(baseDir).filePath(s.suggestedFilePath);
    } else {
        QString ext = s.language.isEmpty() ? "txt" : s.language;
        initialPath = QDir(baseDir).filePath(QString("fragment_%1.%2").arg(s.index).arg(ext));
    }

    QFileInfo targetFi(initialPath);
    if (!targetFi.dir().exists()) {
        QDir().mkpath(targetFi.absolutePath());
    }

    QString savePath = QFileDialog::getSaveFileName(this, "Save File or Code Fragment", initialPath);
    if (savePath.isEmpty()) return;

    ConfigManager::instance().setLastDialogDir(savePath);
    bool proceed = true;
    emit filesAboutToBeSaved({savePath}, &proceed);
    if (!proceed) return;

    QSaveFile f(savePath);
    if (!f.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, "Save Error", "Failed to write file:\n" + savePath + "\n\n" + f.errorString());
        return;
    }
    const QByteArray raw = contentToSave.toUtf8();
    if (f.write(raw) != raw.size() || !f.commit()) {
        QMessageBox::warning(this, "Save Error", "Failed to write file:\n" + savePath + "\n\n" + f.errorString());
        return;
    }
    if (m_statusLabel) setStatusText("Saved file: " + QDir::toNativeSeparators(savePath));
    refreshProjectFilesIndex();
    parseCodeSnippetsFromMarkdown();
    emit fileSavedToDisk(savePath);
}

void ProjectPromptResultDialog::onOpenSnippetInEditor() {
    int row = m_snippetTree->indexOfTopLevelItem(m_snippetTree->currentItem());
    if (row < 0 || row >= m_snippets.size()) return;
    const auto& s = m_snippets[row];
    emit openContentInEditorRequested(s.suggestedFilePath, m_snippetCodeEdit->toPlainText(), s.language);
}

void ProjectPromptResultDialog::onReplaceSnippetInEditor() {
    int row = m_snippetTree->indexOfTopLevelItem(m_snippetTree->currentItem());
    if (row < 0 || row >= m_snippets.size()) return;
    const auto& s = m_snippets[row];
    if (s.matchedProjectFilePath.isEmpty()) return;

    QString langId = ConfigManager::instance().languageIdForFile(s.matchedProjectFilePath);
    emit replaceFileInEditorRequested(s.matchedProjectFilePath, m_snippetCodeEdit->toPlainText(), langId);
}

void ProjectPromptResultDialog::onDiffSnippetWithProjectFile() {
    int row = m_snippetTree->indexOfTopLevelItem(m_snippetTree->currentItem());
    if (row < 0 || row >= m_snippets.size()) return;
    const auto& s = m_snippets[row];
    if (s.matchedProjectFilePath.isEmpty()) return;

    QFile f(s.matchedProjectFilePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QMessageBox::warning(this, "Diff Error",
                             "Failed to read existing project file:\n" +
                                 QDir::toNativeSeparators(s.matchedProjectFilePath));
        return;
    }
    QString existingContent = QString::fromUtf8(f.readAll());
    QString newContent = m_snippetCodeEdit->toPlainText();
    QString relTitle = QDir(m_projectRootPath).relativeFilePath(s.matchedProjectFilePath);
    QString langId = ConfigManager::instance().languageIdForFile(s.matchedProjectFilePath);

    DiffViewerDialog dlg(relTitle,
                         existingContent,
                         newContent,
                         langId,
                         this,
                         "BEFORE (Existing Project File: " + relTitle + ")",
                         "AFTER (Markdown Code Block)");
    dlg.exec();
}

void ProjectPromptResultDialog::onSaveAllDetectedFiles() {
    QString startDir = ConfigManager::instance().resolveInitialDialogDir(m_projectRootPath);
    QString targetRoot = QFileDialog::getExistingDirectory(
        this, "Select Target Root Folder to Save Detected Files", startDir);
    if (targetRoot.isEmpty()) return;

    struct PendingSave {
        QString absolutePath;
        QByteArray content;
    };
    QVector<PendingSave> pending;
    QStringList existingFiles;
    for (const auto& s : m_snippets) {
        if (s.suggestedFilePath.isEmpty()) continue;
        const QString relPath = !s.matchedProjectFilePath.isEmpty()
                                    ? QDir(m_projectRootPath).relativeFilePath(s.matchedProjectFilePath)
                                    : s.suggestedFilePath;
        const QString absPath = QDir::cleanPath(QDir(targetRoot).filePath(relPath));
        const QString checkRel = QDir(targetRoot).relativeFilePath(absPath);
        if (checkRel == QStringLiteral("..") || checkRel.startsWith(QStringLiteral("../"))
            || QDir::isAbsolutePath(checkRel)) {
            continue;
        }
        pending.append({absPath, s.code.toUtf8()});
        if (QFileInfo::exists(absPath)) existingFiles.append(absPath);
    }
    if (pending.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Save Detected Files"),
                                 QStringLiteral("No valid file paths were detected."));
        return;
    }

    if (!existingFiles.isEmpty()) {
        QStringList shown = existingFiles.mid(0, 8);
        for (QString& path : shown) path = QDir(targetRoot).relativeFilePath(path);
        if (existingFiles.size() > shown.size()) {
            shown.append(QStringLiteral("… and %1 more").arg(existingFiles.size() - shown.size()));
        }
        const auto answer = QMessageBox::warning(
            this,
            QStringLiteral("Overwrite Existing Files"),
            QStringLiteral("%1 existing file(s) will be overwritten:\n\n%2")
                .arg(existingFiles.size())
                .arg(shown.join(QLatin1Char('\n'))),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (answer != QMessageBox::Yes) return;
    }

    QStringList targetPaths;
    targetPaths.reserve(pending.size());
    for (const auto& item : pending) targetPaths.append(item.absolutePath);
    bool proceed = true;
    emit filesAboutToBeSaved(targetPaths, &proceed);
    if (!proceed) return;

    ConfigManager::instance().setLastDialogDir(targetRoot);
    int savedCount = 0;
    QStringList errors;
    for (const auto& item : pending) {
        const QFileInfo fi(item.absolutePath);
        if (!fi.dir().exists() && !QDir().mkpath(fi.absolutePath())) {
            errors.append(item.absolutePath + QStringLiteral(": cannot create target folder"));
            continue;
        }

        QSaveFile f(item.absolutePath);
        if (!f.open(QIODevice::WriteOnly)) {
            errors.append(item.absolutePath + QStringLiteral(": ") + f.errorString());
            continue;
        }
        if (f.write(item.content) != item.content.size() || !f.commit()) {
            errors.append(item.absolutePath + QStringLiteral(": ") + f.errorString());
            continue;
        }
        ++savedCount;
        emit fileSavedToDisk(item.absolutePath);
    }

    refreshProjectFilesIndex();
    parseCodeSnippetsFromMarkdown();
    if (m_statusLabel) {
        setStatusText(QStringLiteral("Saved %1 file(s); %2 failed.")
                                   .arg(savedCount)
                                   .arg(errors.size()));
    }
    if (!errors.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Some Files Were Not Saved"),
                             errors.join(QStringLiteral("\n\n")));
    }
}
