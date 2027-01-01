// src/editor/CodeEditor.h
#pragma once
#include "SafeTextEdit.h"
#include <QTextCursor>
#include <QVector>
#include <QStringConverter>
#include "../syntax/ColorScheme.h"
#include "../core/ConfigManager.h"
#include "../core/SkillRegistry.h"

class QWidget;
class QLabel;
class QPushButton;
class LexicalHighlighter;
class PromptEnhancer;

enum class AiEditAction {
    ExplainCode, RefactorCode, FindBugs, OptimizePerformance,
    AddDocumentation, GenerateUnitTests, CompleteCode, CustomPrompt,
    CustomPromptToWindow
};

QString aiEditActionKey(AiEditAction action);
QString aiEditActionLabel(AiEditAction action, ProjectMode projectMode);

class CodeEditor : public SafePlainTextEdit {
    Q_OBJECT
public:
    explicit CodeEditor(QWidget* parent = nullptr);

    bool loadFile(const QString& filePath);
    bool saveFile();
    bool saveFileAs(const QString& newFilePath);
    void setFilePathAfterRename(const QString& newFilePath);
    void replaceContentUnsaved(const QString& newContent);

    QString filePath() const { return m_filePath; }
    QString savedDiskContent() const { return m_savedDiskContent; }
    QString displayName() const;
    QString lastError() const { return m_lastError; }
    bool hasExternalModifications() const;

    void applyColorScheme(const ColorScheme& scheme);
    void setSyntaxLanguage(const QString& langId);
    QString syntaxLanguage() const;

    void setProjectMode(ProjectMode mode) { m_projectMode = mode; }
    ProjectMode projectMode() const { return m_projectMode; }
    void setAvailableSkills(const QVector<SkillDefinition>& skills) { m_availableSkills = skills; }
    const QVector<SkillDefinition>& availableSkills() const { return m_availableSkills; }
    void setPromptEnhancer(PromptEnhancer* enhancer) { m_promptEnhancer = enhancer; }

    void triggerAiAction(AiEditAction action);
    void triggerCustomPromptWithText(const QString& initialPromptText,
                                     const QStringList& initialSelectedSkills = {});
    void triggerContinueAiGeneration();
    void triggerFollowUpAiPrompt();

    void setLastAiConversationContext(const QString& systemPrompt,
                                      const QVector<AiChatMessage>& history,
                                      AiEditAction lastAction);
    bool hasLastAiContext() const { return !m_lastAiHistory.isEmpty(); }
    QString lastAiSystemPrompt() const { return m_lastAiSystemPrompt; }
    QVector<AiChatMessage> lastAiHistory() const { return m_lastAiHistory; }
    AiEditAction lastAiAction() const { return m_lastAiAction; }

    void setAiBusy(bool busy, const QString& statusText = {});
    bool isAiBusy() const { return m_isAiBusy; }

    bool beginAiStreamEdit(int selectionStart = -1,
                           int selectionEnd = -1,
                           int expectedDocumentRevision = -1);
    void beginAiStreamContinueEdit();
    void appendAiStreamChunk(const QString& chunk);
    void finishAiStreamEdit(const QString& resultText);
    void cancelAndRollbackAiEdit();

    void lineNumberAreaPaintEvent(QPaintEvent* event);
    int lineNumberAreaWidth() const;

signals:
    void aiActionRequested(CodeEditor* editor, AiEditAction action, const QString& selectedText, const QString& customInstruction, const QStringList& selectedSkillNames);
    void aiContinueRequested(CodeEditor* editor, const QString& followUpInstruction, bool seamlessAppend);
    void cancelAiRequested(CodeEditor* editor);
    void diffRequested(CodeEditor* editor);
    void fileSaved(const QString& filePath, const QByteArray& content);
    void busyStateChanged(CodeEditor* editor, bool busy);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private slots:
    void updateLineNumberAreaWidth(int newBlockCount = 0);
    void highlightCurrentLine();
    void updateLineNumberArea(const QRect& rect, int dy);

private:
    void setupOverlayBanner();
    QByteArray encodeForDisk(const QString& text, bool* ok) const;
    void updateDiskSnapshot(const QByteArray& rawContent);

    QString m_filePath;
    QString m_savedDiskContent;
    QString m_lastError;
    QStringConverter::Encoding m_fileEncoding = QStringConverter::Utf8;
    bool m_fileHasBom = false;
    QByteArray m_lineEnding = "\n";
    QByteArray m_diskContentHash;
    QWidget* m_lineNumberArea = nullptr;
    LexicalHighlighter* m_highlighter = nullptr;
    ColorScheme m_scheme;
    ProjectMode m_projectMode = ProjectMode::Code;
    QVector<SkillDefinition> m_availableSkills;
    PromptEnhancer* m_promptEnhancer = nullptr;
    bool m_customPromptOutputToWindow = false;

    QWidget* m_busyBanner = nullptr;
    QLabel* m_busyLabel = nullptr;
    QPushButton* m_cancelBtn = nullptr;
    bool m_isAiBusy = false;

    QTextCursor m_streamCursor;
    bool m_isFirstChunk = true, m_headerResolved = false;
    bool m_userScrolledUpDuringStream = false;
    bool m_updatingStreamText = false;
    bool m_streamReceivedChunk = false;
    int m_streamOriginalStart = -1;
    int m_streamOriginalEnd = -1;
    int m_lastAutoScrollValue = 0;
    QString m_headerBuf, m_tailBuf, m_streamCommittedText;

    QString m_lastAiSystemPrompt;
    QVector<AiChatMessage> m_lastAiHistory;
    AiEditAction m_lastAiAction = AiEditAction::CustomPrompt;
};

class LineNumberArea : public QWidget {
public:
    explicit LineNumberArea(CodeEditor* editor) : QWidget(editor), m_editor(editor) {}
    QSize sizeHint() const override { return {m_editor->lineNumberAreaWidth(), 0}; }
protected:
    void paintEvent(QPaintEvent* event) override { m_editor->lineNumberAreaPaintEvent(event); }
private:
    CodeEditor* m_editor;
};
