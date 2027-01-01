// src/editor/EditorTabWidget.h
#pragma once
#include <QTabWidget>
#include <QSet>
#include "CodeEditor.h"

class QFileSystemWatcher;

enum class MarkdownTabViewMode {
    RawMarkdown = 0,
    RenderedMarkdown = 1,
    ExtendedCodeView = 2
};

class EditorTabWidget : public QTabWidget {
    Q_OBJECT
public:
    explicit EditorTabWidget(QWidget* parent = nullptr);

    CodeEditor* newDocument();
    CodeEditor* openFile(const QString& filePath);
    CodeEditor* openNewFile(const QString& filePath, const QString& content);
    CodeEditor* currentEditor() const;
    CodeEditor* editorAt(int index) const;
    CodeEditor* findEditorByPath(const QString& filePath) const;

    void setProjectRootPath(const QString& rootPath);
    void setProjectMode(ProjectMode mode);
    void setAvailableSkills(const QVector<SkillDefinition>& skills);
    void refreshEditorModeBar(CodeEditor* ed);
    void handleFileRenamed(CodeEditor* ed, const QString& newFilePath);
    void toggleCurrentMarkdownViewMode();
    bool isCurrentTabInRawEditMode() const;

    bool saveCurrentDocument();
    bool saveCurrentDocumentAs();
    bool saveAllDocuments();
    bool closeDocument(int index);
    bool closeAllDocuments();
    bool closeProjectDocuments();
    bool confirmExternalSave(const QStringList& filePaths, bool* proceed);

    static bool isMarkdownEditor(const CodeEditor* ed);
    static bool isSvgEditor(const CodeEditor* ed);
    static void openContainingFolder(const QString& fileOrDirPath);
    static void openTerminalAtFolder(const QString& dirPath);

signals:
    void activeEditorChanged(CodeEditor* editor);
    void documentOpened(const QString& filePath, const QByteArray& content);
    void documentSaved(const QString& filePath, const QByteArray& content);
    void aiActionTriggered(CodeEditor* editor, AiEditAction action, const QString& selectedText, const QString& customInstruction, const QStringList& selectedSkillNames);
    void aiContinueTriggered(CodeEditor* editor, const QString& followUpInstruction, bool seamlessAppend);
    void cancelAiTriggered(CodeEditor* editor);
    void diffRequested(CodeEditor* editor);

private slots:
    void onTabBarContextMenu(const QPoint& pos);

private:
    QWidget* createTabPageForEditor(CodeEditor* ed);
    int indexOfEditor(const CodeEditor* ed) const;
    void setTabMarkdownViewMode(QWidget* page, MarkdownTabViewMode mode);
    void registerEditor(CodeEditor* ed);
    void updateTabTitle(CodeEditor* ed);
    bool maybeSave(CodeEditor* ed);
    void watchEditorFile(CodeEditor* ed);
    void handleExternalFileChange(const QString& filePath);
    bool showSaveError(CodeEditor* ed);

    QString m_projectRootPath;
    ProjectMode m_projectMode = ProjectMode::Code;
    QVector<SkillDefinition> m_availableSkills;
    QFileSystemWatcher* m_fileWatcher = nullptr;
    QSet<QString> m_externalChangePrompts;
};
