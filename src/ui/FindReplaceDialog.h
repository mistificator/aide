#pragma once

#include <QDialog>
#include <QPointer>
#include <QRegularExpression>
#include <QTextDocument>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class CodeEditor;

class FindReplaceDialog : public QDialog {
    Q_OBJECT
public:
    explicit FindReplaceDialog(CodeEditor* editor, QWidget* parent = nullptr);

private:
    void find(bool backward = false);
    void replaceCurrent();
    void replaceAll();
    bool matchesSelection() const;
    QRegularExpression expression() const;
    QTextDocument::FindFlags findFlags(bool backward = false) const;
    QString expandedReplacement(const QRegularExpressionMatch& match) const;
    void rememberHistory();
    void updateButtons();

    QPointer<CodeEditor> m_editor;
    QComboBox* m_findCombo = nullptr;
    QComboBox* m_replaceCombo = nullptr;
    QCheckBox* m_caseCheck = nullptr;
    QCheckBox* m_wholeWordsCheck = nullptr;
    QCheckBox* m_regexCheck = nullptr;
    QLabel* m_documentLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QPushButton* m_findPreviousButton = nullptr;
    QPushButton* m_findNextButton = nullptr;
    QPushButton* m_replaceButton = nullptr;
    QPushButton* m_replaceAllButton = nullptr;
};
