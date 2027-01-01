#include "FindReplaceDialog.h"

#include "../editor/CodeEditor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QTextCursor>
#include <QTextDocument>
#include <QVBoxLayout>

namespace {
const auto kFindHistoryKey = QStringLiteral("findReplace/findHistory");
const auto kReplaceHistoryKey = QStringLiteral("findReplace/replaceHistory");
constexpr int kHistoryLimit = 12;

QString normalizedSelection(QTextCursor cursor) {
    return cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
}
}

FindReplaceDialog::FindReplaceDialog(CodeEditor* editor, QWidget* parent)
    : QDialog(parent), m_editor(editor) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Find & Replace"));
    setModal(false);

    auto* layout = new QVBoxLayout(this);
    auto* fields = new QFormLayout();
    m_findCombo = new QComboBox(this);
    m_findCombo->setObjectName(QStringLiteral("findTextCombo"));
    m_findCombo->setEditable(true);
    m_findCombo->setInsertPolicy(QComboBox::NoInsert);
    m_findCombo->lineEdit()->setPlaceholderText(tr("Find text..."));
    m_replaceCombo = new QComboBox(this);
    m_replaceCombo->setObjectName(QStringLiteral("replaceTextCombo"));
    m_replaceCombo->setEditable(true);
    m_replaceCombo->setInsertPolicy(QComboBox::NoInsert);
    m_replaceCombo->lineEdit()->setPlaceholderText(tr("Replace with..."));

    QSettings settings;
    m_findCombo->addItems(settings.value(kFindHistoryKey).toStringList());
    m_replaceCombo->addItems(settings.value(kReplaceHistoryKey).toStringList());
    m_findCombo->setCurrentIndex(-1);
    m_replaceCombo->setCurrentIndex(-1);
    m_findCombo->lineEdit()->clear();
    m_replaceCombo->lineEdit()->clear();
    if (m_editor && m_editor->textCursor().hasSelection()) {
        m_findCombo->setEditText(normalizedSelection(m_editor->textCursor()));
    }
    fields->addRow(tr("Find:"), m_findCombo);
    fields->addRow(tr("Replace:"), m_replaceCombo);
    layout->addLayout(fields);

    auto* options = new QHBoxLayout();
    m_caseCheck = new QCheckBox(tr("Match case"), this);
    m_caseCheck->setObjectName(QStringLiteral("findMatchCase"));
    m_wholeWordsCheck = new QCheckBox(tr("Whole words"), this);
    m_wholeWordsCheck->setObjectName(QStringLiteral("findWholeWords"));
    m_regexCheck = new QCheckBox(tr("Regular expression"), this);
    m_regexCheck->setObjectName(QStringLiteral("findRegularExpression"));
    options->addWidget(m_caseCheck);
    options->addWidget(m_wholeWordsCheck);
    options->addWidget(m_regexCheck);
    options->addStretch();
    layout->addLayout(options);

    m_documentLabel = new QLabel(this);
    m_documentLabel->setObjectName(QStringLiteral("findDocumentLabel"));
    m_documentLabel->setText(m_editor
                                 ? tr("Document: %1").arg(m_editor->displayName())
                                 : tr("The document has been closed."));
    layout->addWidget(m_documentLabel);

    auto* buttons = new QHBoxLayout();
    m_findPreviousButton = new QPushButton(tr("Find Previous"), this);
    m_findPreviousButton->setObjectName(QStringLiteral("findPreviousButton"));
    m_findNextButton = new QPushButton(tr("Find Next"), this);
    m_findNextButton->setObjectName(QStringLiteral("findNextButton"));
    m_findNextButton->setDefault(true);
    m_replaceButton = new QPushButton(tr("Replace"), this);
    m_replaceButton->setObjectName(QStringLiteral("replaceButton"));
    m_replaceAllButton = new QPushButton(tr("Replace All"), this);
    m_replaceAllButton->setObjectName(QStringLiteral("replaceAllButton"));
    buttons->addWidget(m_findPreviousButton);
    buttons->addWidget(m_findNextButton);
    buttons->addWidget(m_replaceButton);
    buttons->addWidget(m_replaceAllButton);
    layout->addLayout(buttons);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setObjectName(QStringLiteral("findStatusLabel"));
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setStyleSheet(QStringLiteral("color: palette(placeholder-text);"));
    layout->addWidget(m_statusLabel);

    auto* closeButtons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    layout->addWidget(closeButtons);

    connect(m_findNextButton, &QPushButton::clicked, this, [this]() { find(false); });
    connect(m_findPreviousButton, &QPushButton::clicked, this, [this]() { find(true); });
    connect(m_replaceButton, &QPushButton::clicked, this, &FindReplaceDialog::replaceCurrent);
    connect(m_replaceAllButton, &QPushButton::clicked, this, &FindReplaceDialog::replaceAll);
    connect(m_findCombo->lineEdit(), &QLineEdit::returnPressed, this, [this]() { find(false); });
    connect(m_regexCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_wholeWordsCheck->setEnabled(!checked);
    });
    connect(closeButtons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    if (m_editor) {
        connect(m_editor, &QObject::destroyed, this, [this]() {
            m_editor.clear();
            m_documentLabel->setText(tr("The document has been closed."));
            updateButtons();
        });
    }
    updateButtons();
    m_findCombo->setFocus();
}

QTextDocument::FindFlags FindReplaceDialog::findFlags(bool backward) const {
    QTextDocument::FindFlags flags;
    if (m_caseCheck->isChecked()) flags |= QTextDocument::FindCaseSensitively;
    if (m_wholeWordsCheck->isChecked() && !m_regexCheck->isChecked()) {
        flags |= QTextDocument::FindWholeWords;
    }
    if (backward) flags |= QTextDocument::FindBackward;
    return flags;
}

QRegularExpression FindReplaceDialog::expression() const {
    QString pattern = m_findCombo->currentText();
    if (m_wholeWordsCheck->isChecked()) {
        pattern = QStringLiteral("\\b(?:%1)\\b").arg(pattern);
    }
    QRegularExpression expression(pattern);
    if (!m_caseCheck->isChecked()) {
        expression.setPatternOptions(expression.patternOptions() |
                                     QRegularExpression::CaseInsensitiveOption);
    }
    return expression;
}

void FindReplaceDialog::find(bool backward) {
    if (!m_editor || m_findCombo->currentText().isEmpty()) return;
    QRegularExpression rx;
    if (m_regexCheck->isChecked()) {
        rx = expression();
        if (!rx.isValid()) {
            m_statusLabel->setText(tr("Invalid regular expression: %1").arg(rx.errorString()));
            return;
        }
    }

    rememberHistory();
    const QTextCursor original = m_editor->textCursor();
    bool found = m_regexCheck->isChecked()
                     ? m_editor->find(rx, findFlags(backward))
                     : m_editor->find(m_findCombo->currentText(), findFlags(backward));
    if (!found) {
        m_editor->moveCursor(backward ? QTextCursor::End : QTextCursor::Start);
        found = m_regexCheck->isChecked()
                    ? m_editor->find(rx, findFlags(backward))
                    : m_editor->find(m_findCombo->currentText(), findFlags(backward));
    }
    if (!found) {
        m_editor->setTextCursor(original);
        m_statusLabel->setText(tr("No matches for “%1”.").arg(m_findCombo->currentText()));
        return;
    }
    m_statusLabel->setText(tr("Match at position %1.")
                               .arg(m_editor->textCursor().selectionStart() + 1));
}

bool FindReplaceDialog::matchesSelection() const {
    if (!m_editor || !m_editor->textCursor().hasSelection()) return false;
    const QString selected = normalizedSelection(m_editor->textCursor());
    if (m_regexCheck->isChecked()) {
        const QRegularExpression rx = expression();
        const auto match = rx.match(selected);
        return rx.isValid() && match.hasMatch() && match.capturedStart() == 0 &&
               match.capturedLength() == selected.size();
    }
    const Qt::CaseSensitivity sensitivity = m_caseCheck->isChecked()
                                                ? Qt::CaseSensitive
                                                : Qt::CaseInsensitive;
    if (selected.compare(m_findCombo->currentText(), sensitivity) != 0) return false;
    if (!m_wholeWordsCheck->isChecked()) return true;
    const QTextCursor found = m_editor->document()->find(m_findCombo->currentText(),
                                                         m_editor->textCursor().selectionStart(),
                                                         findFlags());
    return found.selectionStart() == m_editor->textCursor().selectionStart() &&
           found.selectionEnd() == m_editor->textCursor().selectionEnd();
}

QString FindReplaceDialog::expandedReplacement(const QRegularExpressionMatch& match) const {
    QString replacement = m_replaceCombo->currentText();
    for (int group = match.lastCapturedIndex(); group >= 0; --group) {
        replacement.replace(QStringLiteral("\\%1").arg(group), match.captured(group));
    }
    return replacement;
}

void FindReplaceDialog::replaceCurrent() {
    if (!m_editor || m_editor->isReadOnly() || m_findCombo->currentText().isEmpty()) return;
    if (m_regexCheck->isChecked() && !expression().isValid()) {
        find(false);
        return;
    }
    rememberHistory();
    if (matchesSelection()) {
        QTextCursor cursor = m_editor->textCursor();
        const QString replacement = m_regexCheck->isChecked()
                                        ? expandedReplacement(expression().match(normalizedSelection(cursor)))
                                        : m_replaceCombo->currentText();
        cursor.beginEditBlock();
        cursor.insertText(replacement);
        cursor.endEditBlock();
        m_editor->setTextCursor(cursor);
    }
    find(false);
}

void FindReplaceDialog::replaceAll() {
    if (!m_editor || m_editor->isReadOnly() || m_findCombo->currentText().isEmpty()) return;
    QRegularExpression rx;
    if (m_regexCheck->isChecked()) {
        rx = expression();
        if (!rx.isValid()) {
            m_statusLabel->setText(tr("Invalid regular expression: %1").arg(rx.errorString()));
            return;
        }
    }

    rememberHistory();
    QTextDocument* document = m_editor->document();
    const QTextCursor originalCursor = m_editor->textCursor();
    QTextCursor editCursor(document);
    int position = 0;
    int replacements = 0;
    editCursor.beginEditBlock();
    while (position <= document->characterCount()) {
        QTextCursor match = m_regexCheck->isChecked()
                                ? document->find(rx, position, findFlags())
                                : document->find(m_findCombo->currentText(), position, findFlags());
        if (match.isNull()) break;
        const int matchedLength = match.selectionEnd() - match.selectionStart();
        const QString replacement = m_regexCheck->isChecked()
                                        ? expandedReplacement(rx.match(normalizedSelection(match)))
                                        : m_replaceCombo->currentText();
        match.insertText(replacement);
        ++replacements;
        position = match.position();
        if (matchedLength == 0) ++position;
    }
    editCursor.endEditBlock();
    m_editor->setTextCursor(originalCursor);
    m_statusLabel->setText(tr("%n replacement(s) made.", nullptr, replacements));
}

void FindReplaceDialog::rememberHistory() {
    QSettings settings;
    auto update = [this](QComboBox* combo, const QString& key, QSettings& settings) {
        const QString value = combo->currentText();
        if (value.isEmpty() && combo == m_findCombo) return;
        QStringList history = settings.value(key).toStringList();
        history.removeAll(value);
        history.prepend(value);
        history = history.mid(0, kHistoryLimit);
        settings.setValue(key, history);
        const QString current = combo->currentText();
        combo->clear();
        combo->addItems(history);
        combo->setEditText(current);
    };
    update(m_findCombo, kFindHistoryKey, settings);
    update(m_replaceCombo, kReplaceHistoryKey, settings);
}

void FindReplaceDialog::updateButtons() {
    const bool available = m_editor;
    const bool writable = available && !m_editor->isReadOnly();
    m_findPreviousButton->setEnabled(available);
    m_findNextButton->setEnabled(available);
    m_replaceButton->setEnabled(writable);
    m_replaceAllButton->setEnabled(writable);
}
