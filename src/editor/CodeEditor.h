// src/editor/CodeEditor.h
#pragma once
#include "SafeTextEdit.h"
#include <QTextCursor>
#include <QVector>
#include "../syntax/ColorScheme.h"
#include "../core/ConfigManager.h"
#include "../core/SkillRegistry.h"

class QWidget;
class QLabel;
class QPushButton;
class LexicalHighlighter;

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

    void applyColorScheme(const ColorScheme& scheme);
    void setSyntaxLanguage(const QString& langId);
    QString syntaxLanguage() const;

    void setProjectMode(ProjectMode mode) { m_projectMode = mode; }
    ProjectMode projectMode() const { return m_projectMode; }
    void setAvailableSkills(const QVector<SkillDefinition>& skills) { m_availableSkills = skills; }
    const QVector<SkillDefinition>& availableSkills() const { return m_availableSkills; }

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

    void beginAiStreamEdit();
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

    QString m_filePath;
    QString m_savedDiskContent;
    QWidget* m_lineNumberArea = nullptr;
    LexicalHighlighter* m_highlighter = nullptr;
    ColorScheme m_scheme;
    ProjectMode m_projectMode = ProjectMode::Code;
    QVector<SkillDefinition> m_availableSkills;
    bool m_customPromptOutputToWindow = false;

    QWidget* m_busyBanner = nullptr;
    QLabel* m_busyLabel = nullptr;
    QPushButton* m_cancelBtn = nullptr;
    bool m_isAiBusy = false;

    QTextCursor m_streamCursor;
    bool m_isFirstChunk = true, m_headerResolved = false;
    bool m_userScrolledUpDuringStream = false;
    bool m_updatingStreamText = false;
    int m_lastAutoScrollValue = 0;
    QString m_headerBuf, m_tailBuf;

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
