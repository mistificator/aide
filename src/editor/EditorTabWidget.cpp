// src/editor/EditorTabWidget.cpp
#include "EditorTabWidget.h"
#include "SafeTextEdit.h"
#include "../core/ConfigManager.h"
#include "../ui/MarkdownRenderer.h"
#include "../ui/ProjectPromptResultDialog.h"
#include <QFileDialog>
#include <QMessageBox>
#include <QFileInfo>
#include <QDir>
#include <QTabBar>
#include <QMenu>
#include <QProcess>
#include <QDesktopServices>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QStackedWidget>
#include <QTextEdit>
#include <QScrollBar>
#include <QFileSystemWatcher>
#include <QTimer>
#include <QSvgRenderer>
#include <QSvgWidget>

namespace {
enum class TabDocumentKind {
    Plain,
    Markdown,
    Svg
};

class EditorTabPage : public QWidget {
public:
    explicit EditorTabPage(CodeEditor* ed, QWidget* parent = nullptr)
        : QWidget(parent), editor(ed) {}

    CodeEditor* editor = nullptr;
    QWidget* modeBar = nullptr;
    QLabel* titleLbl = nullptr;
    QPushButton* rawViewBtn = nullptr;
    QPushButton* renderedViewBtn = nullptr;
    QPushButton* extendedViewBtn = nullptr;
    QStackedWidget* stack = nullptr;
    QTextEdit* renderedViewer = nullptr;
    ProjectPromptResultDialog* mdViewer = nullptr;
    QWidget* svgPreviewPage = nullptr;
    QSvgWidget* svgViewer = nullptr;
    QLabel* svgStatusLabel = nullptr;
    MarkdownTabViewMode viewMode = MarkdownTabViewMode::RawMarkdown;
    TabDocumentKind documentKind = TabDocumentKind::Plain;
};

TabDocumentKind documentKindForEditor(const CodeEditor* ed) {
    if (EditorTabWidget::isMarkdownEditor(ed)) return TabDocumentKind::Markdown;
    if (EditorTabWidget::isSvgEditor(ed)) return TabDocumentKind::Svg;
    return TabDocumentKind::Plain;
}

void configureModeBar(EditorTabPage* page) {
    const bool isSvg = EditorTabWidget::isSvgEditor(page->editor);
    const bool isMd = EditorTabWidget::isMarkdownEditor(page->editor);
    page->modeBar->setVisible(isMd || isSvg);
    page->titleLbl->setText(isSvg ? QStringLiteral("SVG View:") : QStringLiteral("Markdown View:"));
    page->rawViewBtn->setText(isSvg ? QStringLiteral("View SVG XML") : QStringLiteral("View Raw Markdown"));
    page->rawViewBtn->setToolTip(isSvg
        ? QStringLiteral("Edit SVG XML source text (editing is enabled only in XML mode)")
        : QStringLiteral("Edit raw Markdown source text (editing is enabled only in Raw mode)"));
    page->renderedViewBtn->setText(isSvg ? QStringLiteral("View SVG Image") : QStringLiteral("View Rendered Markdown"));
    page->renderedViewBtn->setToolTip(isSvg
        ? QStringLiteral("Read-only rendered SVG image")
        : QStringLiteral("Read-only formatted Markdown document view"));
    page->extendedViewBtn->setVisible(isMd);
}

void updateSvgPreview(EditorTabPage* page) {
    if (!page->svgViewer) return;
    page->svgViewer->load(page->editor->toPlainText().toUtf8());
    const bool valid = page->svgViewer->renderer() && page->svgViewer->renderer()->isValid();
    page->svgStatusLabel->setVisible(!valid);
}
} // namespace

EditorTabWidget::EditorTabWidget(QWidget* parent) : QTabWidget(parent) {
    setTabsClosable(true);
    setMovable(true);
    setDocumentMode(true);
    tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tabBar(), &QTabBar::customContextMenuRequested, this, &EditorTabWidget::onTabBarContextMenu);
    connect(this, &QTabWidget::tabCloseRequested, this, &EditorTabWidget::closeDocument);
    connect(this, &QTabWidget::currentChanged, this, [this](int) {
        if (auto* ed = currentEditor()) {
            refreshEditorModeBar(ed);
        }
        emit activeEditorChanged(currentEditor());
    });

    m_fileWatcher = new QFileSystemWatcher(this);
    connect(m_fileWatcher, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
        QTimer::singleShot(0, this, [this, path]() { handleExternalFileChange(path); });
    });
}

bool EditorTabWidget::isMarkdownEditor(const CodeEditor* ed) {
    if (!ed) return false;
    const QString lang = ed->syntaxLanguage().trimmed().toLower();
    if (lang == "markdown" || lang == "md") {
        return true;
    }
    const QString ext = QFileInfo(ed->filePath()).suffix().toLower();
    return (ext == "md" || ext == "markdown" || ext == "mdown" || ext == "mkd");
}

bool EditorTabWidget::isSvgEditor(const CodeEditor* ed) {
    if (!ed) return false;
    const QString lang = ed->syntaxLanguage().trimmed().toLower();
    if (lang == "svg") return true;
    return QFileInfo(ed->filePath()).suffix().compare(QStringLiteral("svg"), Qt::CaseInsensitive) == 0;
}

bool EditorTabWidget::isCurrentTabInRawEditMode() const {
    int idx = currentIndex();
    if (idx < 0) return false;
    auto* page = static_cast<EditorTabPage*>(widget(idx));
    if (!page || !page->editor) return false;
    return page->viewMode == MarkdownTabViewMode::RawMarkdown;
}

QWidget* EditorTabWidget::createTabPageForEditor(CodeEditor* ed) {
    auto* page = new EditorTabPage(ed, this);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    // Верхняя панель переключения режимов просмотра Markdown и SVG
    page->modeBar = new QWidget(page);
    page->modeBar->setStyleSheet(
        "QWidget { background-color: palette(window); border-bottom: 1px solid palette(mid); }");
    auto* barLay = new QHBoxLayout(page->modeBar);
    barLay->setContentsMargins(10, 4, 10, 4);
    barLay->setSpacing(6);

    page->titleLbl = new QLabel("Markdown View:", page->modeBar);
    page->titleLbl->setStyleSheet("color: palette(placeholder-text); font-size: 11px; font-weight: bold; border: none; background: transparent;");

    const QString btnStyle =
        "QPushButton { background-color: palette(button); color: palette(button-text); border: 1px solid palette(mid); "
        "border-radius: 4px; padding: 3px 10px; font-size: 11px; font-weight: bold; }"
        "QPushButton:hover { background-color: palette(midlight); }"
        "QPushButton:checked { background-color: palette(highlight); color: palette(highlighted-text); border-color: palette(highlight); }";

    page->rawViewBtn = new QPushButton("View Raw Markdown", page->modeBar);
    page->rawViewBtn->setCheckable(true);
    page->rawViewBtn->setChecked(true);
    page->rawViewBtn->setToolTip("Edit raw Markdown source text (editing is enabled only in Raw mode)");
    page->rawViewBtn->setStyleSheet(btnStyle);

    page->renderedViewBtn = new QPushButton("View Rendered Markdown", page->modeBar);
    page->renderedViewBtn->setCheckable(true);
    page->renderedViewBtn->setChecked(false);
    page->renderedViewBtn->setToolTip("Read-only formatted Markdown document view");
    page->renderedViewBtn->setStyleSheet(btnStyle);

    page->extendedViewBtn = new QPushButton("Extended Markdown Code View", page->modeBar);
    page->extendedViewBtn->setCheckable(true);
    page->extendedViewBtn->setChecked(false);
    page->extendedViewBtn->setToolTip("Read-only formatted Markdown with extracted files & code blocks inspector");
    page->extendedViewBtn->setStyleSheet(btnStyle);

    barLay->addWidget(page->titleLbl);
    barLay->addWidget(page->rawViewBtn);
    barLay->addWidget(page->renderedViewBtn);
    barLay->addWidget(page->extendedViewBtn);
    barLay->addStretch();

    page->stack = new QStackedWidget(page);
    ed->setParent(page->stack);
    page->stack->addWidget(ed);

    lay->addWidget(page->modeBar);
    lay->addWidget(page->stack, 1);

    configureModeBar(page);

    connect(page->rawViewBtn, &QPushButton::clicked, this, [this, page]() {
        setTabMarkdownViewMode(page, MarkdownTabViewMode::RawMarkdown);
    });
    connect(page->renderedViewBtn, &QPushButton::clicked, this, [this, page]() {
        setTabMarkdownViewMode(page, MarkdownTabViewMode::RenderedMarkdown);
    });
    connect(page->extendedViewBtn, &QPushButton::clicked, this, [this, page]() {
        setTabMarkdownViewMode(page, MarkdownTabViewMode::ExtendedCodeView);
    });

    connect(ed, &QPlainTextEdit::textChanged, this, [this, page]() {
        if (isSvgEditor(page->editor) && page->viewMode == MarkdownTabViewMode::RenderedMarkdown
            && page->svgViewer) {
            updateSvgPreview(page);
        } else if (page->viewMode == MarkdownTabViewMode::RenderedMarkdown && page->renderedViewer) {
            int oldScroll = page->renderedViewer->verticalScrollBar()->value();
            page->renderedViewer->setHtml(MarkdownRenderer::toHtml(page->editor->toPlainText()));
            page->renderedViewer->verticalScrollBar()->setValue(oldScroll);
        } else if (page->viewMode == MarkdownTabViewMode::ExtendedCodeView && page->mdViewer) {
            page->mdViewer->setDocumentContent(page->editor->toPlainText(), m_projectRootPath);
        }
    });

    connect(&ConfigManager::instance(), &ConfigManager::themeChanged, page, [this, page]() {
        if (page->viewMode == MarkdownTabViewMode::RenderedMarkdown && page->renderedViewer) {
            page->renderedViewer->setHtml(MarkdownRenderer::toHtml(page->editor->toPlainText()));
        } else if (page->viewMode == MarkdownTabViewMode::ExtendedCodeView && page->mdViewer) {
            page->mdViewer->setDocumentContent(page->editor->toPlainText(), m_projectRootPath);
        }
    });

    return page;
}

void EditorTabWidget::setTabMarkdownViewMode(QWidget* rawPage, MarkdownTabViewMode mode) {
    auto* page = static_cast<EditorTabPage*>(rawPage);
    if (!page || !page->editor) return;

    if (mode != MarkdownTabViewMode::RawMarkdown
        && !isMarkdownEditor(page->editor) && !isSvgEditor(page->editor)) {
        mode = MarkdownTabViewMode::RawMarkdown;
    }
    if (mode == MarkdownTabViewMode::ExtendedCodeView && !isMarkdownEditor(page->editor)) {
        mode = MarkdownTabViewMode::RawMarkdown;
    }

    page->viewMode = mode;
    page->rawViewBtn->setChecked(mode == MarkdownTabViewMode::RawMarkdown);
    page->renderedViewBtn->setChecked(mode == MarkdownTabViewMode::RenderedMarkdown);
    page->extendedViewBtn->setChecked(mode == MarkdownTabViewMode::ExtendedCodeView);

    if (mode == MarkdownTabViewMode::RawMarkdown) {
        page->stack->setCurrentWidget(page->editor);
        page->editor->setFocus();
        emit activeEditorChanged(page->editor);
        return;
    }

    if (mode == MarkdownTabViewMode::RenderedMarkdown) {
        if (isSvgEditor(page->editor)) {
            if (!page->svgPreviewPage) {
                page->svgPreviewPage = new QWidget(page->stack);
                page->svgPreviewPage->setObjectName(QStringLiteral("svgPreviewPage"));
                page->svgPreviewPage->setStyleSheet(
                    QStringLiteral("QWidget#svgPreviewPage { background-color: palette(base); }"));
                auto* svgLay = new QVBoxLayout(page->svgPreviewPage);
                svgLay->setContentsMargins(8, 8, 8, 8);

                page->svgStatusLabel = new QLabel(
                    QStringLiteral("SVG preview is unavailable. Check the XML source."), page->svgPreviewPage);
                page->svgStatusLabel->setObjectName(QStringLiteral("svgPreviewStatus"));
                page->svgStatusLabel->setAlignment(Qt::AlignCenter);
                page->svgStatusLabel->setWordWrap(true);
                page->svgStatusLabel->setStyleSheet(
                    QStringLiteral("color: palette(placeholder-text); font-weight: bold;"));

                page->svgViewer = new QSvgWidget(page->svgPreviewPage);
                page->svgViewer->setObjectName(QStringLiteral("svgImagePreview"));
                page->svgViewer->setStyleSheet(QStringLiteral("background: transparent;"));
                svgLay->addWidget(page->svgStatusLabel);
                svgLay->addWidget(page->svgViewer, 1);
                page->stack->addWidget(page->svgPreviewPage);
            }
            updateSvgPreview(page);
            page->stack->setCurrentWidget(page->svgPreviewPage);
            page->svgPreviewPage->setFocus();
            emit activeEditorChanged(page->editor);
            return;
        }

        if (!page->renderedViewer) {
            page->renderedViewer = new SafeTextEdit(page->stack);
            page->renderedViewer->setReadOnly(true);
            MarkdownRenderer::configureViewer(page->renderedViewer);
            page->stack->addWidget(page->renderedViewer);
        }
        int oldScroll = page->renderedViewer->verticalScrollBar()->value();
        page->renderedViewer->setHtml(MarkdownRenderer::toHtml(page->editor->toPlainText()));
        page->renderedViewer->verticalScrollBar()->setValue(oldScroll);
        page->stack->setCurrentWidget(page->renderedViewer);
        page->renderedViewer->setFocus();
        emit activeEditorChanged(page->editor);
        return;
    }

    // ExtendedTabViewMode::ExtendedCodeView — отображается прямо внутри page->stack без отдельного окна
    if (!page->mdViewer) {
        page->mdViewer = new ProjectPromptResultDialog(m_projectRootPath, page->stack);
        page->stack->addWidget(page->mdViewer);

        connect(page->mdViewer, &ProjectPromptResultDialog::openContentInEditorRequested, this,
                [this](const QString& suggestedPath, const QString& code, const QString& langId) {
                    CodeEditor* newEd = newDocument();
                    if (newEd) {
                        newEd->setPlainText(code);
                        if (!langId.isEmpty()) {
                            newEd->setSyntaxLanguage(langId);
                        } else if (!suggestedPath.isEmpty()) {
                            newEd->setSyntaxLanguage(ConfigManager::instance().languageIdForFile(suggestedPath));
                        }
                        refreshEditorModeBar(newEd);
                        emit activeEditorChanged(newEd);
                        newEd->setFocus();
                    }
                });

        connect(page->mdViewer, &ProjectPromptResultDialog::replaceFileInEditorRequested, this,
                [this](const QString& existingFilePath, const QString& newCode, const QString& langId) {
                    if (existingFilePath.isEmpty()) return;
                    if (auto* targetEd = openFile(existingFilePath)) {
                        targetEd->replaceContentUnsaved(newCode);
                        if (!langId.isEmpty()) {
                            targetEd->setSyntaxLanguage(langId);
                        }
                        refreshEditorModeBar(targetEd);
                        emit activeEditorChanged(targetEd);
                        targetEd->setFocus();
                    }
                });

        connect(page->mdViewer, &ProjectPromptResultDialog::filesAboutToBeSaved, this,
                &EditorTabWidget::confirmExternalSave);

        connect(page->mdViewer, &ProjectPromptResultDialog::fileSavedToDisk, this,
                [this](const QString& savedPath) {
                    if (auto* openEd = findEditorByPath(savedPath)) {
                        if (!openEd->document()->isModified() && openEd->loadFile(savedPath)) {
                            watchEditorFile(openEd);
                            refreshEditorModeBar(openEd);
                        }
                    }
                });
    }

    page->mdViewer->setDisplaySubMode(MarkdownDisplaySubMode::ExtendedCodeView);
    page->mdViewer->setDocumentContent(page->editor->toPlainText(), m_projectRootPath);
    page->stack->setCurrentWidget(page->mdViewer);
    page->mdViewer->setFocus();
    emit activeEditorChanged(page->editor);
}

void EditorTabWidget::setProjectRootPath(const QString& rootPath) {
    m_projectRootPath = rootPath.isEmpty() ? QString() : QDir::cleanPath(rootPath);
    for (int i = 0; i < count(); ++i) {
        auto* page = static_cast<EditorTabPage*>(widget(i));
        if (page && page->mdViewer && page->viewMode == MarkdownTabViewMode::ExtendedCodeView) {
            page->mdViewer->setDocumentContent(page->editor->toPlainText(), m_projectRootPath);
        }
    }
}

void EditorTabWidget::setProjectMode(ProjectMode mode) {
    m_projectMode = mode;
    for (int i = 0; i < count(); ++i) {
        if (auto* ed = editorAt(i)) ed->setProjectMode(mode);
    }
}

void EditorTabWidget::setAvailableSkills(const QVector<SkillDefinition>& skills) {
    m_availableSkills = skills;
    for (int i = 0; i < count(); ++i) {
        if (auto* ed = editorAt(i)) ed->setAvailableSkills(skills);
    }
}

void EditorTabWidget::refreshEditorModeBar(CodeEditor* ed) {
    int idx = indexOfEditor(ed);
    if (idx < 0) return;
    auto* page = static_cast<EditorTabPage*>(widget(idx));
    if (!page) return;

    const TabDocumentKind kind = documentKindForEditor(ed);
    configureModeBar(page);
    if (kind != page->documentKind) {
        page->documentKind = kind;
        const MarkdownTabViewMode defaultMode = kind == TabDocumentKind::Svg
            ? MarkdownTabViewMode::RenderedMarkdown
            : MarkdownTabViewMode::RawMarkdown;
        if (page->viewMode != defaultMode
            || (kind == TabDocumentKind::Svg && !page->svgViewer)) {
            setTabMarkdownViewMode(page, defaultMode);
        }
        return;
    }

    if (kind == TabDocumentKind::Plain && page->viewMode != MarkdownTabViewMode::RawMarkdown) {
        setTabMarkdownViewMode(page, MarkdownTabViewMode::RawMarkdown);
    } else if (kind == TabDocumentKind::Markdown) {
        if (page->viewMode == MarkdownTabViewMode::RenderedMarkdown && page->renderedViewer) {
            page->renderedViewer->setHtml(MarkdownRenderer::toHtml(ed->toPlainText()));
        } else if (page->viewMode == MarkdownTabViewMode::ExtendedCodeView && page->mdViewer) {
            page->mdViewer->setDocumentContent(ed->toPlainText(), m_projectRootPath);
        }
    } else if (kind == TabDocumentKind::Svg
               && page->viewMode == MarkdownTabViewMode::RenderedMarkdown) {
        updateSvgPreview(page);
    }
}

void EditorTabWidget::handleFileRenamed(CodeEditor* ed, const QString& newFilePath) {
    if (!ed || indexOfEditor(ed) < 0) return;
    const QString oldFilePath = ed->filePath();
    if (!oldFilePath.isEmpty() && m_fileWatcher->files().contains(oldFilePath)) {
        m_fileWatcher->removePath(oldFilePath);
    }
    ed->setFilePathAfterRename(newFilePath);
    watchEditorFile(ed);
    updateTabTitle(ed);
    refreshEditorModeBar(ed);
    if (ed == currentEditor()) emit activeEditorChanged(ed);
}

void EditorTabWidget::toggleCurrentMarkdownViewMode() {
    int idx = currentIndex();
    if (idx < 0) return;
    auto* page = static_cast<EditorTabPage*>(widget(idx));
    if (!page || !page->editor
        || (!isMarkdownEditor(page->editor) && !isSvgEditor(page->editor))) return;

    MarkdownTabViewMode nextMode = MarkdownTabViewMode::RawMarkdown;
    if (page->viewMode == MarkdownTabViewMode::RawMarkdown) {
        nextMode = MarkdownTabViewMode::RenderedMarkdown;
    } else if (page->viewMode == MarkdownTabViewMode::RenderedMarkdown
               && isMarkdownEditor(page->editor)) {
        nextMode = MarkdownTabViewMode::ExtendedCodeView;
    } else {
        nextMode = MarkdownTabViewMode::RawMarkdown;
    }
    setTabMarkdownViewMode(page, nextMode);
}

CodeEditor* EditorTabWidget::currentEditor() const {
    return editorAt(currentIndex());
}

CodeEditor* EditorTabWidget::editorAt(int index) const {
    if (index < 0 || index >= count()) return nullptr;
    QWidget* w = widget(index);
    if (auto* directEd = qobject_cast<CodeEditor*>(w)) return directEd;
    auto* page = static_cast<EditorTabPage*>(w);
    return page ? page->editor : nullptr;
}

int EditorTabWidget::indexOfEditor(const CodeEditor* ed) const {
    if (!ed) return -1;
    for (int i = 0; i < count(); ++i) {
        if (editorAt(i) == ed) return i;
    }
    return -1;
}

CodeEditor* EditorTabWidget::findEditorByPath(const QString& filePath) const {
    QString clean = QFileInfo(filePath).absoluteFilePath();
    for (int i = 0; i < count(); ++i)
        if (auto* ed = editorAt(i); ed && ed->filePath() == clean) return ed;
    return nullptr;
}

void EditorTabWidget::openContainingFolder(const QString& fileOrDirPath) {
    if (fileOrDirPath.isEmpty()) return;
    QFileInfo fi(fileOrDirPath);
    QString dirPath = fi.isDir() ? fi.absoluteFilePath() : fi.absolutePath();
#if defined(Q_OS_WIN)
    if (fi.exists() && fi.isFile()) {
        QProcess::startDetached("explorer.exe", {"/select,", QDir::toNativeSeparators(fi.absoluteFilePath())});
        return;
    }
#elif defined(Q_OS_MAC)
    if (fi.exists() && fi.isFile()) {
        QProcess::startDetached("open", {"-R", fi.absoluteFilePath()});
        return;
    }
#endif
    QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath));
}

void EditorTabWidget::openTerminalAtFolder(const QString& dirPath) {
    if (dirPath.isEmpty() || !QDir(dirPath).exists()) return;
#if defined(Q_OS_WIN)
    QString wt = QStandardPaths::findExecutable("wt");
    if (!wt.isEmpty()) {
        QProcess::startDetached(wt, {"-d", QDir::toNativeSeparators(dirPath)}, dirPath);
        return;
    }
    QProcess::startDetached("cmd.exe",
                            {"/C", "start", "", "/D", QDir::toNativeSeparators(dirPath), "cmd.exe"},
                            dirPath);
#elif defined(Q_OS_MAC)
    QProcess::startDetached("open", {"-a", "Terminal", dirPath});
#else
    const QStringList terminals = {
        "x-terminal-emulator", "konsole", "gnome-terminal", "xfce4-terminal",
        "alacritty", "kitty", "tilix", "mate-terminal", "lxterminal", "xterm"
    };
    for (const QString& term : terminals) {
        QString exe = QStandardPaths::findExecutable(term);
        if (!exe.isEmpty()) {
            QProcess::startDetached(exe, {}, dirPath);
            return;
        }
    }
#endif
}

void EditorTabWidget::onTabBarContextMenu(const QPoint& pos) {
    int idx = tabBar()->tabAt(pos);
    if (idx < 0) return;
    CodeEditor* ed = editorAt(idx);
    if (!ed) return;

    auto* page = static_cast<EditorTabPage*>(widget(idx));
    const bool isMd = isMarkdownEditor(ed);
    const bool isSvg = isSvgEditor(ed);
    const bool hasFile = !ed->filePath().isEmpty();
    if (!isMd && !isSvg && !hasFile) return;

    QMenu menu(this);
    if ((isMd || isSvg) && page) {
        QAction* rawAct = menu.addAction(isSvg ? QStringLiteral("View SVG XML")
                                               : QStringLiteral("View Raw Markdown"),
                                         this, [this, page]() {
            setTabMarkdownViewMode(page, MarkdownTabViewMode::RawMarkdown);
        });
        rawAct->setCheckable(true);
        rawAct->setChecked(page->viewMode == MarkdownTabViewMode::RawMarkdown);

        QAction* rendAct = menu.addAction(isSvg ? QStringLiteral("View SVG Image")
                                                : QStringLiteral("View Rendered Markdown"),
                                          this, [this, page]() {
            setTabMarkdownViewMode(page, MarkdownTabViewMode::RenderedMarkdown);
        });
        rendAct->setCheckable(true);
        rendAct->setChecked(page->viewMode == MarkdownTabViewMode::RenderedMarkdown);

        if (isMd) {
            QAction* extAct = menu.addAction("Extended Markdown Code View", this, [this, page]() {
                setTabMarkdownViewMode(page, MarkdownTabViewMode::ExtendedCodeView);
            });
            extAct->setCheckable(true);
            extAct->setChecked(page->viewMode == MarkdownTabViewMode::ExtendedCodeView);
        }

        if (hasFile) menu.addSeparator();
    }
    if (hasFile) {
        QString filePath = ed->filePath();
        QString folderPath = QFileInfo(filePath).absolutePath();
        menu.addAction("Open Folder in Explorer / File Manager", this, [filePath]() {
            openContainingFolder(filePath);
        });
        menu.addAction("Open Console Terminal Here", this, [folderPath]() {
            openTerminalAtFolder(folderPath);
        });
    }
    menu.exec(tabBar()->mapToGlobal(pos));
}

CodeEditor* EditorTabWidget::newDocument() {
    auto* ed = new CodeEditor(this);
    registerEditor(ed);
    QWidget* page = createTabPageForEditor(ed);
    setCurrentIndex(addTab(page, ed->displayName()));
    ed->setFocus();
    return ed;
}

CodeEditor* EditorTabWidget::openNewFile(const QString& filePath, const QString& content) {
    const QString cleanPath = QDir::cleanPath(filePath);
    if (cleanPath.isEmpty() || QFileInfo::exists(cleanPath) || findEditorByPath(cleanPath)) {
        return nullptr;
    }

    CodeEditor* ed = nullptr;
    if (count() == 1) {
        auto* first = editorAt(0);
        if (first && first->filePath().isEmpty() && !first->document()->isModified() && first->toPlainText().isEmpty()) {
            ed = first;
        }
    }
    if (!ed) ed = newDocument();

    ed->setFilePathAfterRename(cleanPath);
    ed->replaceContentUnsaved(content);
    ed->document()->setModified(true);
    updateTabTitle(ed);
    refreshEditorModeBar(ed);
    ConfigManager::instance().setLastDialogDir(cleanPath);
    if (ed == currentEditor()) emit activeEditorChanged(ed);
    ed->setFocus();
    return ed;
}

CodeEditor* EditorTabWidget::openFile(const QString& filePath) {
    if (auto* existing = findEditorByPath(filePath)) {
        int idx = indexOfEditor(existing);
        if (idx >= 0) setCurrentIndex(idx);
        ConfigManager::instance().setLastDialogDir(filePath);
        return existing;
    }
    if (count() == 1) {
        auto* first = editorAt(0);
        if (first && first->filePath().isEmpty() && !first->document()->isModified() && first->toPlainText().isEmpty()) {
            if (first->loadFile(filePath)) {
                updateTabTitle(first);
                refreshEditorModeBar(first);
                ConfigManager::instance().setLastDialogDir(filePath);
                emit documentOpened(first->filePath(), first->toPlainText().toUtf8());
                emit activeEditorChanged(first);
                return first;
            }
        }
    }

    auto* ed = new CodeEditor(this);
    if (!ed->loadFile(filePath)) {
        delete ed;
        return nullptr;
    }
    registerEditor(ed);
    QWidget* page = createTabPageForEditor(ed);
    setCurrentIndex(addTab(page, ed->displayName()));
    updateTabTitle(ed);
    refreshEditorModeBar(ed);
    ConfigManager::instance().setLastDialogDir(filePath);
    emit documentOpened(ed->filePath(), ed->toPlainText().toUtf8());
    return ed;
}

void EditorTabWidget::registerEditor(CodeEditor* ed) {
    ed->setProjectMode(m_projectMode);
    ed->setAvailableSkills(m_availableSkills);
    watchEditorFile(ed);
    connect(ed->document(), &QTextDocument::modificationChanged, this, [this, ed](bool) {
        updateTabTitle(ed);
    });
    connect(ed, &CodeEditor::busyStateChanged, this, [this, ed](CodeEditor*, bool busy) {
        updateTabTitle(ed);
        int idx = indexOfEditor(ed);
        if (idx >= 0) {
            auto* page = static_cast<EditorTabPage*>(widget(idx));
            if (busy && page && page->viewMode != MarkdownTabViewMode::RawMarkdown) {
                setTabMarkdownViewMode(page, MarkdownTabViewMode::RawMarkdown);
            } else if (!busy) {
                refreshEditorModeBar(ed);
            }
        }
        if (ed == currentEditor()) {
            emit activeEditorChanged(ed);
        }
    });
    connect(ed, &CodeEditor::fileSaved, this, [this, ed](const QString& path, const QByteArray& content) {
        watchEditorFile(ed);
        updateTabTitle(ed);
        refreshEditorModeBar(ed);
        emit documentSaved(path, content);
        if (ed == currentEditor()) {
            emit activeEditorChanged(ed);
        }
    });
    connect(ed, &CodeEditor::aiActionRequested, this, &EditorTabWidget::aiActionTriggered);
    connect(ed, &CodeEditor::cancelAiRequested, this, &EditorTabWidget::cancelAiTriggered);
    connect(ed, &CodeEditor::diffRequested, this, &EditorTabWidget::diffRequested);
    connect(ed, &CodeEditor::aiContinueRequested, this, &EditorTabWidget::aiContinueTriggered);
}

void EditorTabWidget::updateTabTitle(CodeEditor* ed) {
    int idx = indexOfEditor(ed);
    if (idx == -1) return;
    QString title = (ed->isAiBusy() ? "[AI] " : "") + ed->displayName() + (ed->document()->isModified() ? " *" : "");
    setTabText(idx, title);
    setTabToolTip(idx, ed->filePath().isEmpty() ? "Unsaved Document" : ed->filePath());
}

void EditorTabWidget::watchEditorFile(CodeEditor* ed) {
    if (!ed || ed->filePath().isEmpty() || !QFileInfo::exists(ed->filePath())) return;
    if (!m_fileWatcher->files().contains(ed->filePath())) m_fileWatcher->addPath(ed->filePath());
}

void EditorTabWidget::handleExternalFileChange(const QString& filePath) {
    CodeEditor* ed = findEditorByPath(filePath);
    if (!ed) return;
    watchEditorFile(ed);
    if (!ed->hasExternalModifications()) return;

    const QString promptKey = QDir::cleanPath(QFileInfo(filePath).absoluteFilePath());
    if (m_externalChangePrompts.contains(promptKey)) return;
    m_externalChangePrompts.insert(promptKey);
    const bool exists = QFileInfo::exists(filePath);
    if (!ed->document()->isModified() && exists) {
        ed->loadFile(filePath);
        watchEditorFile(ed);
        refreshEditorModeBar(ed);
        m_externalChangePrompts.remove(promptKey);
        return;
    }

    QMessageBox prompt(this);
    prompt.setIcon(QMessageBox::Warning);
    prompt.setWindowTitle(QStringLiteral("File Changed on Disk"));
    prompt.setText(exists
                       ? QStringLiteral("'%1' was changed outside AIDE.").arg(ed->displayName())
                       : QStringLiteral("'%1' was removed outside AIDE.").arg(ed->displayName()));
    prompt.setInformativeText(ed->document()->isModified()
                                  ? QStringLiteral("Reloading will discard the unsaved editor changes.")
                                  : QStringLiteral("The editor content has been kept."));
    if (exists && ed->document()->isModified()) {
        auto* reload = prompt.addButton(QStringLiteral("Reload from Disk"), QMessageBox::DestructiveRole);
        prompt.addButton(QStringLiteral("Keep Editor Content"), QMessageBox::RejectRole);
        prompt.exec();
        if (prompt.clickedButton() == reload) {
            ed->loadFile(filePath);
            refreshEditorModeBar(ed);
        }
    } else {
        prompt.addButton(QMessageBox::Ok);
        prompt.exec();
    }
    watchEditorFile(ed);
    m_externalChangePrompts.remove(promptKey);
}

bool EditorTabWidget::showSaveError(CodeEditor* ed) {
    if (!ed || ed->lastError().isEmpty()) return false;
    QMessageBox::warning(this, QStringLiteral("Save Error"),
                         QStringLiteral("Could not save '%1'.\n\n%2")
                             .arg(ed->displayName(), ed->lastError()));
    return false;
}

bool EditorTabWidget::saveCurrentDocument() {
    auto* ed = currentEditor();
    if (!ed) return false;
    const bool ok = ed->filePath().isEmpty() ? saveCurrentDocumentAs() : ed->saveFile();
    return ok || showSaveError(ed);
}

bool EditorTabWidget::saveCurrentDocumentAs() {
    auto* ed = currentEditor();
    if (!ed) return false;
    QString initialPath = ed->filePath().isEmpty()
                              ? ConfigManager::instance().resolveInitialDialogDir()
                              : ed->filePath();
    QString path = QFileDialog::getSaveFileName(this, "Save File As", initialPath);
    if (path.isEmpty()) return false;
    ConfigManager::instance().setLastDialogDir(path);
    bool ok = ed->saveFileAs(path);
    updateTabTitle(ed);
    refreshEditorModeBar(ed);
    watchEditorFile(ed);
    if (ok) {
        emit activeEditorChanged(ed);
        return true;
    }
    return showSaveError(ed);
}

bool EditorTabWidget::saveAllDocuments() {
    for (int i = 0; i < count(); ++i) {
        auto* ed = editorAt(i);
        if (ed && ed->document()->isModified()) {
            bool ok = false;
            if (ed->filePath().isEmpty()) {
                setCurrentIndex(i);
                ok = saveCurrentDocumentAs();
            } else {
                ok = ed->saveFile();
            }
            if (!ok) {
                showSaveError(ed);
                return false;
            }
        }
    }
    return true;
}

bool EditorTabWidget::maybeSave(CodeEditor* ed) {
    if (!ed || !ed->document()->isModified()) return true;
    int idx = indexOfEditor(ed);
    if (idx >= 0) setCurrentIndex(idx);
    auto btn = QMessageBox::warning(
        this,
        "Unsaved Changes",
        QString("Document '%1' has unsaved changes.\nDo you want to save them?").arg(ed->displayName()),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (btn == QMessageBox::Save) return saveCurrentDocument();
    return btn != QMessageBox::Cancel;
}

bool EditorTabWidget::closeDocument(int index) {
    auto* ed = editorAt(index);
    if (!ed) return false;
    if (ed->isAiBusy()) {
        auto res = QMessageBox::question(
            this,
            "AI Operation in Progress",
            "An AI operation is currently running on this document. Cancel it and close?",
            QMessageBox::Yes | QMessageBox::No);
        if (res == QMessageBox::No) return false;
        emit cancelAiTriggered(ed);
    }
    if (!maybeSave(ed)) return false;
    if (!ed->filePath().isEmpty() && m_fileWatcher->files().contains(ed->filePath())) {
        m_fileWatcher->removePath(ed->filePath());
    }
    QWidget* page = widget(index);
    removeTab(index);
    if (page) page->deleteLater();
    return true;
}

bool EditorTabWidget::closeAllDocuments() {
    while (count() > 0)
        if (!closeDocument(0)) return false;
    return true;
}

bool EditorTabWidget::closeProjectDocuments() {
    if (m_projectRootPath.isEmpty()) return true;
    const QDir root(m_projectRootPath);
    for (int i = count() - 1; i >= 0; --i) {
        CodeEditor* ed = editorAt(i);
        if (!ed || ed->filePath().isEmpty()) continue;
        const QString relative = root.relativeFilePath(ed->filePath());
        const bool outside = relative == QStringLiteral("..")
                             || relative.startsWith(QStringLiteral("../"))
                             || QDir::isAbsolutePath(relative);
        if (!outside && !closeDocument(i)) return false;
    }
    return true;
}

bool EditorTabWidget::confirmExternalSave(const QStringList& filePaths, bool* proceed) {
    if (!proceed) return false;
    *proceed = true;
    for (const QString& path : filePaths) {
        CodeEditor* ed = findEditorByPath(path);
        if (!ed || !ed->document()->isModified()) continue;
        const int index = indexOfEditor(ed);
        if (index >= 0) setCurrentIndex(index);
        const auto answer = QMessageBox::warning(
            this,
            QStringLiteral("Open Document Has Unsaved Changes"),
            QStringLiteral("Saving generated content will overwrite '%1' on disk.\n\nSave the editor changes first, discard them in favor of the generated content, or cancel?")
                .arg(ed->displayName()),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
            QMessageBox::Save);
        if (answer == QMessageBox::Cancel) {
            *proceed = false;
            return false;
        }
        if (answer == QMessageBox::Save && !saveCurrentDocument()) {
            *proceed = false;
            return false;
        }
    }
    return true;
}
