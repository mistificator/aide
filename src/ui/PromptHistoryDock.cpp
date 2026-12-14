// src/ui/PromptHistoryDock.cpp
#include "PromptHistoryDock.h"
#include "SkillSelectionComboBox.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QSplitter>
#include <QScrollArea>
#include <QLineEdit>
#include <QListWidget>
#include "../editor/SafeTextEdit.h"
#include <QPushButton>
#include <QToolButton>
#include <QLabel>
#include <QMenu>

namespace {
bool matchesHistoryFilter(const PromptHistoryItem& entry, const QString& filter) {
    if (filter.isEmpty()) return true;
    if (entry.text.contains(filter, Qt::CaseInsensitive)
        || entry.advanced.expectedResult.contains(filter, Qt::CaseInsensitive)
        || entry.advanced.actualResult.contains(filter, Qt::CaseInsensitive)
        || entry.advanced.acceptanceCriteria.contains(filter, Qt::CaseInsensitive)
        || entry.advanced.constraints.contains(filter, Qt::CaseInsensitive)) {
        return true;
    }
    for (const QString& skillName : entry.selectedSkills) {
        if (skillName.contains(filter, Qt::CaseInsensitive)) return true;
    }
    return false;
}

QString buildHistoryTooltip(const PromptHistoryItem& entry) {
    QString tip = entry.text;

    if (entry.hasSelectedSkills()) {
        tip += QStringLiteral("\n\n[Saved Skills]\n") + entry.selectedSkills.join(QStringLiteral(", "));
    }

    if (entry.hasAdvancedFields()) {
        QStringList advLines;
        if (!entry.advanced.expectedResult.trimmed().isEmpty()) {
            advLines.append(QStringLiteral("Expected: %1").arg(entry.advanced.expectedResult.trimmed()));
        }
        if (!entry.advanced.actualResult.trimmed().isEmpty()) {
            advLines.append(QStringLiteral("Actual: %1").arg(entry.advanced.actualResult.trimmed()));
        }
        if (!entry.advanced.acceptanceCriteria.trimmed().isEmpty()) {
            advLines.append(QStringLiteral("Acceptance: %1").arg(entry.advanced.acceptanceCriteria.trimmed()));
        }
        if (!entry.advanced.constraints.trimmed().isEmpty()) {
            advLines.append(QStringLiteral("Constraints: %1").arg(entry.advanced.constraints.trimmed()));
        }
        if (!advLines.isEmpty()) {
            tip += QStringLiteral("\n\n[Agent Advanced Details]\n") + advLines.join(QLatin1Char('\n'));
        }
    }
    return tip;
}
} // namespace

PromptHistoryDock::PromptHistoryDock(QWidget* parent)
    : QDockWidget("AI Prompt History", parent) {
    setObjectName("PromptHistoryDock");
    setMinimumWidth(220);

    auto* container = new QWidget(this);
    container->setMinimumWidth(0);
    auto* mainLay = new QVBoxLayout(container);
    mainLay->setContentsMargins(6, 6, 6, 6);
    mainLay->setSpacing(6);

    // 1. Строка поиска + счётчик лимита
    auto* searchRow = new QHBoxLayout();
    m_searchEdit = new QLineEdit(container);
    m_searchEdit->setPlaceholderText("Search prompts or skills in history...");
    m_searchEdit->setClearButtonEnabled(true);
    m_countLabel = new QLabel("0 / 50", container);
    m_countLabel->setStyleSheet("color: #888899; font-size: 11px; font-weight: bold;");
    searchRow->addWidget(m_searchEdit, 1);
    searchRow->addWidget(m_countLabel);
    mainLay->addLayout(searchRow);

    // 2. Панель действий над выбранным промптом
    auto* useBtnRow = new QHBoxLayout();
    useBtnRow->setSpacing(4);
    m_useBtn = new QPushButton("Doc Prompt...", container);
    m_useBtn->setToolTip("Open Document Custom Prompt dialog with this prompt and any saved skills (Agent Advanced fields are ignored)");
    m_useBtn->setStyleSheet("QPushButton { background-color: #bd93f9; color: #191a24; font-weight: bold; border-radius: 3px; padding: 3px 6px; }"
                            "QPushButton:hover { background-color: #caa6ff; }"
                            "QPushButton:disabled { background-color: #44475a; color: #888899; }");

    m_useProjectBtn = new QPushButton("Project...", container);
    m_useProjectBtn->setToolTip("Open Custom Prompt for Project dialog with this prompt and any saved skills (Agent Advanced fields are ignored)");
    m_useProjectBtn->setStyleSheet("QPushButton { background-color: #8be9fd; color: #191a24; font-weight: bold; border-radius: 3px; padding: 3px 6px; }"
                                   "QPushButton:hover { background-color: #a4f0ff; }"
                                   "QPushButton:disabled { background-color: #44475a; color: #888899; }");

    m_useAgentBtn = new QPushButton("Agent...", container);
    m_useAgentBtn->setObjectName(QStringLiteral("useAgentPromptButton"));
    m_useAgentBtn->setToolTip("Open AI Agent Task Wizard with this prompt, saved skills, and Agent Advanced details");
    m_useAgentBtn->setStyleSheet("QPushButton { background-color: #50fa7b; color: #191a24; font-weight: bold; border-radius: 3px; padding: 3px 6px; }"
                                 "QPushButton:hover { background-color: #69ff94; }"
                                 "QPushButton:disabled { background-color: #44475a; color: #888899; }");

    useBtnRow->addWidget(m_useBtn, 1);
    useBtnRow->addWidget(m_useProjectBtn);
    useBtnRow->addWidget(m_useAgentBtn);
    mainLay->addLayout(useBtnRow);

    auto* btnRow = new QHBoxLayout();
    btnRow->setSpacing(4);
    m_pinBtn = new QPushButton("Pin", container);
    m_pinBtn->setToolTip("Pin or unpin prompt at the top of the list");

    m_upBtn = new QPushButton("Up", container);
    m_upBtn->setToolTip("Move prompt up in history");

    m_downBtn = new QPushButton("Down", container);
    m_downBtn->setToolTip("Move prompt down in history");

    m_deleteBtn = new QPushButton("Del", container);
    m_deleteBtn->setToolTip("Delete selected prompt from history");

    btnRow->addWidget(m_pinBtn);
    btnRow->addWidget(m_upBtn);
    btnRow->addWidget(m_downBtn);
    btnRow->addWidget(m_deleteBtn);
    btnRow->addStretch();
    mainLay->addLayout(btnRow);

    // 3. Вертикальный сплиттер: список истории сверху, редактор промпта + скилы + Advanced-поля снизу
    auto* split = new QSplitter(Qt::Vertical, container);

    m_listWidget = new QListWidget(split);
    m_listWidget->setMinimumWidth(0);
    m_listWidget->setWordWrap(true);
    m_listWidget->setAlternatingRowColors(true);
    m_listWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    m_listWidget->setContextMenuPolicy(Qt::CustomContextMenu);

    auto* editBox = new QWidget(split);
    editBox->setMinimumWidth(0);
    auto* editLay = new QVBoxLayout(editBox);
    editLay->setContentsMargins(0, 4, 0, 0);
    editLay->setSpacing(4);

    auto* editHdr = new QHBoxLayout();
    auto* editTitle = new QLabel("Edit Selected / New Prompt:", editBox);
    editTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_addNewBtn = new QPushButton("+ Add as New", editBox);
    m_saveEditBtn = new QPushButton("Save Changes", editBox);
    editHdr->addWidget(editTitle, 1);
    editHdr->addWidget(m_addNewBtn);
    editHdr->addWidget(m_saveEditBtn);
    editLay->addLayout(editHdr);

    auto* editScroll = new QScrollArea(editBox);
    editScroll->setWidgetResizable(true);
    editScroll->setFrameShape(QFrame::NoFrame);
    auto* editBody = new QWidget(editScroll);
    auto* editBodyLay = new QVBoxLayout(editBody);
    editBodyLay->setContentsMargins(0, 0, 0, 0);
    editBodyLay->setSpacing(4);

    m_editorEdit = new SafePlainTextEdit(editBody);
    m_editorEdit->setPlaceholderText("Select a prompt above to edit its text directly, or type a new prompt and click '+ Add as New'...");
    m_editorEdit->setMinimumHeight(72);
    editBodyLay->addWidget(m_editorEdit, 1);

    auto* skillsRow = new QHBoxLayout();
    skillsRow->setSpacing(4);
    skillsRow->addWidget(new QLabel(QStringLiteral("Skills:"), editBody));
    m_skillCombo = new SkillSelectionComboBox(editBody);
    m_skillCombo->setObjectName(QStringLiteral("historySkillCombo"));
    skillsRow->addWidget(m_skillCombo, 1);
    editBodyLay->addLayout(skillsRow);

    m_missingSkillsContainer = new QWidget(editBody);
    auto* missingLay = new QHBoxLayout(m_missingSkillsContainer);
    missingLay->setContentsMargins(0, 0, 0, 0);
    missingLay->setSpacing(4);
    m_missingSkillsWarningLabel = new QLabel(m_missingSkillsContainer);
    m_missingSkillsWarningLabel->setObjectName(QStringLiteral("historyMissingSkillsWarningLabel"));
    m_missingSkillsWarningLabel->setWordWrap(true);
    m_missingSkillsWarningLabel->setStyleSheet(
        QStringLiteral("QLabel { color: #ffb86c; background-color: rgba(255, 184, 108, 28); "
                       "border: 1px solid #ffb86c; border-radius: 4px; padding: 3px 6px; font-size: 11px; }"));
    m_dropMissingSkillsBtn = new QPushButton(QStringLiteral("Drop"), m_missingSkillsContainer);
    m_dropMissingSkillsBtn->setObjectName(QStringLiteral("historyDropMissingSkillsButton"));
    m_dropMissingSkillsBtn->setToolTip(QStringLiteral("Remove missing skill names from the edited prompt entry"));
    missingLay->addWidget(m_missingSkillsWarningLabel, 1);
    missingLay->addWidget(m_dropMissingSkillsBtn, 0, Qt::AlignTop);
    m_missingSkillsWarningLabel->setVisible(false);
    m_missingSkillsContainer->setVisible(false);
    editBodyLay->addWidget(m_missingSkillsContainer);

    m_advancedToggle = new QToolButton(editBody);
    m_advancedToggle->setObjectName(QStringLiteral("historyAdvancedToggle"));
    m_advancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_advancedToggle->setArrowType(Qt::RightArrow);
    m_advancedToggle->setCheckable(true);
    m_advancedToggle->setChecked(false);
    m_advancedToggle->setAutoRaise(true);
    m_advancedToggle->setStyleSheet(QStringLiteral("QToolButton { font-weight: bold; padding: 2px 2px; }"));
    editBodyLay->addWidget(m_advancedToggle, 0, Qt::AlignLeft);

    m_advancedContainer = new QWidget(editBody);
    m_advancedContainer->setObjectName(QStringLiteral("historyAdvancedContainer"));
    auto* advForm = new QFormLayout(m_advancedContainer);
    advForm->setContentsMargins(8, 2, 0, 2);
    advForm->setSpacing(4);

    m_expectedEdit = new SafePlainTextEdit(m_advancedContainer);
    m_expectedEdit->setObjectName(QStringLiteral("historyExpectedEdit"));
    m_expectedEdit->setPlaceholderText("Optional: expected result / behavior");
    m_expectedEdit->setMaximumHeight(48);

    m_actualEdit = new SafePlainTextEdit(m_advancedContainer);
    m_actualEdit->setObjectName(QStringLiteral("historyActualEdit"));
    m_actualEdit->setPlaceholderText("Optional: actual result / symptoms");
    m_actualEdit->setMaximumHeight(48);

    m_acceptanceEdit = new SafePlainTextEdit(m_advancedContainer);
    m_acceptanceEdit->setObjectName(QStringLiteral("historyAcceptanceEdit"));
    m_acceptanceEdit->setPlaceholderText("Optional: acceptance criteria");
    m_acceptanceEdit->setMaximumHeight(48);

    m_constraintsEdit = new SafePlainTextEdit(m_advancedContainer);
    m_constraintsEdit->setObjectName(QStringLiteral("historyConstraintsEdit"));
    m_constraintsEdit->setPlaceholderText("Optional: hard constraints");
    m_constraintsEdit->setMaximumHeight(48);

    advForm->addRow("Expected:", m_expectedEdit);
    advForm->addRow("Actual:", m_actualEdit);
    advForm->addRow("Acceptance:", m_acceptanceEdit);
    advForm->addRow("Constraints:", m_constraintsEdit);
    m_advancedContainer->setVisible(false);
    editBodyLay->addWidget(m_advancedContainer);

    editScroll->setWidget(editBody);
    editLay->addWidget(editScroll, 1);

    split->addWidget(m_listWidget);
    split->addWidget(editBox);
    split->setStretchFactor(0, 2);
    split->setStretchFactor(1, 1);
    split->setSizes({330, 200});

    mainLay->addWidget(split, 1);
    setWidget(container);

    connect(m_advancedToggle, &QToolButton::toggled, this, [this](bool expanded) {
        m_advancedToggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        m_advancedContainer->setVisible(expanded);
    });
    connect(m_searchEdit, &QLineEdit::textChanged, this, &PromptHistoryDock::onSearchTextChanged);
    connect(m_listWidget, &QListWidget::currentRowChanged, this, [this](int) { onSelectionChanged(); });
    connect(m_listWidget, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) { onUseSelectedClicked(); });
    connect(m_listWidget, &QListWidget::customContextMenuRequested, this, &PromptHistoryDock::onContextMenuRequested);

    connect(m_useBtn, &QPushButton::clicked, this, &PromptHistoryDock::onUseSelectedClicked);
    connect(m_useProjectBtn, &QPushButton::clicked, this, &PromptHistoryDock::onUseSelectedForProjectClicked);
    connect(m_useAgentBtn, &QPushButton::clicked, this, &PromptHistoryDock::onUseSelectedForAgentClicked);
    connect(m_pinBtn, &QPushButton::clicked, this, &PromptHistoryDock::onTogglePinClicked);
    connect(m_upBtn, &QPushButton::clicked, this, &PromptHistoryDock::onMoveUpClicked);
    connect(m_downBtn, &QPushButton::clicked, this, &PromptHistoryDock::onMoveDownClicked);
    connect(m_deleteBtn, &QPushButton::clicked, this, &PromptHistoryDock::onDeleteSelectedClicked);
    connect(m_saveEditBtn, &QPushButton::clicked, this, &PromptHistoryDock::onSaveEditClicked);
    connect(m_addNewBtn, &QPushButton::clicked, this, &PromptHistoryDock::onAddNewPromptClicked);
    connect(m_dropMissingSkillsBtn, &QPushButton::clicked, this, &PromptHistoryDock::onDropMissingSkillsClicked);

    connect(m_editorEdit, &QPlainTextEdit::textChanged, this, [this]() {
        if (!m_updatingUi) updateButtonsState();
    });
    connect(m_skillCombo, &SkillSelectionComboBox::selectionChanged, this, [this]() {
        if (!m_updatingUi) updateButtonsState();
    });
    for (auto* edit : {m_expectedEdit, m_actualEdit, m_acceptanceEdit, m_constraintsEdit}) {
        connect(edit, &QPlainTextEdit::textChanged, this, [this]() {
            if (!m_updatingUi) {
                updateAdvancedToggleLabel();
                updateButtonsState();
            }
        });
    }

    connect(&ConfigManager::instance(), &ConfigManager::promptHistoryChanged, this, &PromptHistoryDock::refreshList);

    updateAdvancedToggleLabel();
    refreshList();
}

void PromptHistoryDock::setAvailableSkills(const QVector<SkillDefinition>& skills) {
    m_availableSkills = skills;
    const QStringList desiredSkills = currentEditedSkills();

    m_updatingUi = true;
    m_skillCombo->setSkills(skills);
    m_skillCombo->setSelectedSkillNames(desiredSkills);
    m_preservedMissingSkills = m_skillCombo->missingSkillNames();
    m_updatingUi = false;

    updateMissingSkillsWarning();
    updateButtonsState();
}

int PromptHistoryDock::currentHistoryIndex() const {
    auto* item = m_listWidget->currentItem();
    if (!item) return -1;
    QString hash = item->data(Qt::UserRole).toString();
    const auto list = ConfigManager::instance().promptHistory();
    for (int i = 0; i < list.size(); ++i) {
        if (list[i].sha256 == hash) return i;
    }
    return -1;
}

void PromptHistoryDock::selectByHash(const QString& sha256) {
    if (sha256.isEmpty()) return;
    for (int i = 0; i < m_listWidget->count(); ++i) {
        auto* it = m_listWidget->item(i);
        if (it && it->data(Qt::UserRole).toString() == sha256) {
            m_listWidget->setCurrentItem(it);
            return;
        }
    }
}

PromptHistoryAdvancedFields PromptHistoryDock::currentEditedAdvanced() const {
    return {
        m_expectedEdit->toPlainText().trimmed(),
        m_actualEdit->toPlainText().trimmed(),
        m_acceptanceEdit->toPlainText().trimmed(),
        m_constraintsEdit->toPlainText().trimmed()
    };
}

void PromptHistoryDock::setEditedAdvanced(const PromptHistoryAdvancedFields& fields) {
    m_expectedEdit->setPlainText(fields.expectedResult);
    m_actualEdit->setPlainText(fields.actualResult);
    m_acceptanceEdit->setPlainText(fields.acceptanceCriteria);
    m_constraintsEdit->setPlainText(fields.constraints);
    updateAdvancedToggleLabel();
}

QStringList PromptHistoryDock::currentEditedSkills() const {
    QStringList combined = m_skillCombo ? m_skillCombo->selectedSkillNames() : QStringList();
    combined.append(m_preservedMissingSkills);
    return ConfigManager::normalizeSkillNames(combined);
}

void PromptHistoryDock::updateMissingSkillsWarning() {
    if (!m_missingSkillsContainer || !m_missingSkillsWarningLabel) return;
    if (m_preservedMissingSkills.isEmpty()) {
        m_missingSkillsWarningLabel->clear();
        m_missingSkillsWarningLabel->setVisible(false);
        m_missingSkillsContainer->setVisible(false);
        return;
    }
    m_missingSkillsWarningLabel->setText(SkillRegistry::formatMissingSkillsWarning(m_preservedMissingSkills));
    m_missingSkillsWarningLabel->setVisible(true);
    m_missingSkillsContainer->setVisible(true);
}

void PromptHistoryDock::updateAdvancedToggleLabel() {
    int filled = 0;
    for (const auto* edit : {m_expectedEdit, m_actualEdit, m_acceptanceEdit, m_constraintsEdit}) {
        if (edit && !edit->toPlainText().trimmed().isEmpty()) ++filled;
    }
    if (filled > 0) {
        m_advancedToggle->setText(QStringLiteral("Agent Advanced Details (%1 filled)").arg(filled));
    } else {
        m_advancedToggle->setText(QStringLiteral("Agent Advanced Details"));
    }
}

void PromptHistoryDock::refreshList() {
    m_updatingUi = true;
    QString prevHash;
    if (auto* cur = m_listWidget->currentItem()) {
        prevHash = cur->data(Qt::UserRole).toString();
    }

    m_listWidget->clear();
    const auto& cfg = ConfigManager::instance();
    const auto history = cfg.promptHistory();
    const QString filter = m_searchEdit->text().trimmed();

    m_countLabel->setText(QString("%1 / %2").arg(history.size()).arg(cfg.promptHistoryLimit()));

    for (const auto& entry : history) {
        if (!matchesHistoryFilter(entry, filter)) {
            continue;
        }

        QString singleLinePreview = entry.text;
        singleLinePreview.replace('\n', ' ');
        if (singleLinePreview.length() > 140) {
            singleLinePreview = singleLinePreview.left(140) + "...";
        }

        QString prefix;
        if (entry.pinned) prefix += QStringLiteral("[PINNED] ");
        if (entry.hasAdvancedFields()) prefix += QStringLiteral("[ADV] ");
        if (entry.hasSelectedSkills()) prefix += QStringLiteral("[SKILLS] ");
        const QString display = prefix + singleLinePreview;

        auto* item = new QListWidgetItem(display, m_listWidget);
        item->setData(Qt::UserRole, entry.sha256);
        item->setToolTip(buildHistoryTooltip(entry));

        if (entry.pinned) {
            // Подсветка приколотых промптов в начале списка
            item->setForeground(QColor("#f1fa8c"));
            item->setBackground(QColor(189, 147, 249, 45));
            QFont f = item->font();
            f.setBold(true);
            item->setFont(f);
        }
    }

    if (!prevHash.isEmpty()) {
        selectByHash(prevHash);
    } else if (m_listWidget->count() > 0) {
        m_listWidget->setCurrentRow(0);
    }

    m_updatingUi = false;
    onSelectionChanged();
}

void PromptHistoryDock::onSearchTextChanged(const QString&) {
    refreshList();
}

void PromptHistoryDock::onSelectionChanged() {
    if (m_updatingUi) return;
    m_updatingUi = true;
    int idx = currentHistoryIndex();
    const auto history = ConfigManager::instance().promptHistory();
    if (idx >= 0 && idx < history.size()) {
        m_editorEdit->setPlainText(history[idx].text);
        setEditedAdvanced(history[idx].advanced);
        m_skillCombo->setSelectedSkillNames(history[idx].selectedSkills);
        m_preservedMissingSkills = m_skillCombo->missingSkillNames();
        m_pinBtn->setText(history[idx].pinned ? "Unpin" : "Pin");
    } else {
        m_preservedMissingSkills.clear();
        m_pinBtn->setText("Pin");
    }
    m_updatingUi = false;
    updateMissingSkillsWarning();
    updateButtonsState();
}

void PromptHistoryDock::updateButtonsState() {
    int idx = currentHistoryIndex();
    const auto history = ConfigManager::instance().promptHistory();
    bool hasSel = (idx >= 0 && idx < history.size());
    QString editedText = m_editorEdit->toPlainText().trimmed();
    const PromptHistoryAdvancedFields editedAdv = currentEditedAdvanced();
    const QStringList editedSkills = currentEditedSkills();

    m_useBtn->setEnabled(hasSel || !editedText.isEmpty());
    m_useProjectBtn->setEnabled(hasSel || !editedText.isEmpty());
    m_useAgentBtn->setEnabled(hasSel || !editedText.isEmpty());
    m_pinBtn->setEnabled(hasSel);
    m_deleteBtn->setEnabled(hasSel);
    m_addNewBtn->setEnabled(!editedText.isEmpty());
    m_saveEditBtn->setEnabled(
        hasSel && !editedText.isEmpty() &&
        (editedText != history[idx].text ||
         editedAdv != history[idx].advanced.trimmed() ||
         editedSkills != ConfigManager::normalizeSkillNames(history[idx].selectedSkills)));

    bool canMoveUp = false;
    bool canMoveDown = false;
    if (hasSel) {
        bool isPinned = history[idx].pinned;
        if (idx > 0 && history[idx - 1].pinned == isPinned) canMoveUp = true;
        if (idx + 1 < history.size() && history[idx + 1].pinned == isPinned) canMoveDown = true;
    }
    m_upBtn->setEnabled(canMoveUp);
    m_downBtn->setEnabled(canMoveDown);
}

void PromptHistoryDock::onUseSelectedClicked() {
    int idx = currentHistoryIndex();
    const auto history = ConfigManager::instance().promptHistory();
    PromptHistoryItem itemToUse;
    if (idx >= 0 && idx < history.size()) {
        itemToUse = history[idx];
    } else {
        itemToUse.text = m_editorEdit->toPlainText().trimmed();
        itemToUse.selectedSkills = currentEditedSkills();
    }
    if (!itemToUse.text.isEmpty()) {
        emit usePromptHistoryItemRequested(itemToUse);
        emit usePromptRequested(itemToUse.text);
    }
}

void PromptHistoryDock::onUseSelectedForProjectClicked() {
    int idx = currentHistoryIndex();
    const auto history = ConfigManager::instance().promptHistory();
    PromptHistoryItem itemToUse;
    if (idx >= 0 && idx < history.size()) {
        itemToUse = history[idx];
    } else {
        itemToUse.text = m_editorEdit->toPlainText().trimmed();
        itemToUse.selectedSkills = currentEditedSkills();
    }
    if (!itemToUse.text.isEmpty()) {
        emit useProjectHistoryItemRequested(itemToUse);
        emit useProjectPromptRequested(itemToUse.text);
    }
}

void PromptHistoryDock::onUseSelectedForAgentClicked() {
    int idx = currentHistoryIndex();
    const auto history = ConfigManager::instance().promptHistory();
    PromptHistoryItem itemToUse;
    if (idx >= 0 && idx < history.size()) {
        itemToUse = history[idx];
    } else {
        itemToUse.text = m_editorEdit->toPlainText().trimmed();
        itemToUse.advanced = currentEditedAdvanced();
        itemToUse.selectedSkills = currentEditedSkills();
    }
    if (!itemToUse.text.isEmpty()) {
        emit useAgentHistoryItemRequested(itemToUse);
        emit useAgentPromptRequested(itemToUse.text);
    }
}

void PromptHistoryDock::onTogglePinClicked() {
    int idx = currentHistoryIndex();
    auto history = ConfigManager::instance().promptHistory();
    if (idx < 0 || idx >= history.size()) return;

    PromptHistoryItem item = history.takeAt(idx);
    item.pinned = !item.pinned;
    QString hash = item.sha256;

    if (item.pinned) {
        // Приколотый помещаем в начало списка
        history.prepend(item);
    } else {
        // Откреплённый помещаем сразу после всех приколотых
        int insertPos = 0;
        while (insertPos < history.size() && history[insertPos].pinned) {
            ++insertPos;
        }
        history.insert(insertPos, item);
    }

    ConfigManager::instance().setPromptHistory(history);
    selectByHash(hash);
}

void PromptHistoryDock::onMoveUpClicked() {
    int idx = currentHistoryIndex();
    auto history = ConfigManager::instance().promptHistory();
    if (idx <= 0 || idx >= history.size()) return;
    if (history[idx - 1].pinned != history[idx].pinned) return;

    QString hash = history[idx].sha256;
    history.swapItemsAt(idx - 1, idx);
    ConfigManager::instance().setPromptHistory(history);
    selectByHash(hash);
}

void PromptHistoryDock::onMoveDownClicked() {
    int idx = currentHistoryIndex();
    auto history = ConfigManager::instance().promptHistory();
    if (idx < 0 || idx + 1 >= history.size()) return;
    if (history[idx + 1].pinned != history[idx].pinned) return;

    QString hash = history[idx].sha256;
    history.swapItemsAt(idx, idx + 1);
    ConfigManager::instance().setPromptHistory(history);
    selectByHash(hash);
}

void PromptHistoryDock::onDeleteSelectedClicked() {
    int idx = currentHistoryIndex();
    auto history = ConfigManager::instance().promptHistory();
    if (idx < 0 || idx >= history.size()) return;

    history.removeAt(idx);
    ConfigManager::instance().setPromptHistory(history);
}

void PromptHistoryDock::onDropMissingSkillsClicked() {
    if (m_preservedMissingSkills.isEmpty()) return;
    m_preservedMissingSkills.clear();
    m_updatingUi = true;
    m_skillCombo->setSelectedSkillNames(m_skillCombo->selectedSkillNames());
    m_updatingUi = false;
    updateMissingSkillsWarning();
    updateButtonsState();
}

void PromptHistoryDock::onSaveEditClicked() {
    int idx = currentHistoryIndex();
    auto history = ConfigManager::instance().promptHistory();
    if (idx < 0 || idx >= history.size()) return;

    QString updatedText = m_editorEdit->toPlainText().trimmed();
    if (updatedText.isEmpty()) return;

    QString newHash = ConfigManager::computePromptHash(updatedText);
    history[idx].text = updatedText;
    history[idx].sha256 = newHash;
    history[idx].advanced = currentEditedAdvanced();
    history[idx].selectedSkills = currentEditedSkills();
    history[idx].updatedAt = QDateTime::currentDateTimeUtc();

    ConfigManager::instance().setPromptHistory(history);
    selectByHash(newHash);
}

void PromptHistoryDock::onAddNewPromptClicked() {
    QString text = m_editorEdit->toPlainText().trimmed();
    if (text.isEmpty()) return;
    QString hash = ConfigManager::computePromptHash(text);
    ConfigManager::instance().addPromptToHistory(text, currentEditedAdvanced(), currentEditedSkills(), true, true);
    selectByHash(hash);
}

void PromptHistoryDock::onContextMenuRequested(const QPoint& pos) {
    int idx = currentHistoryIndex();
    const auto history = ConfigManager::instance().promptHistory();
    bool hasSel = (idx >= 0 && idx < history.size());

    QMenu menu(this);
    if (hasSel) {
        menu.addAction("Use in Document Custom Prompt...", this, &PromptHistoryDock::onUseSelectedClicked);
        menu.addAction("Use in Project Custom Prompt...", this, &PromptHistoryDock::onUseSelectedForProjectClicked);
        menu.addAction("Use as Agent Goal", this, &PromptHistoryDock::onUseSelectedForAgentClicked);
        menu.addAction(history[idx].pinned ? "Unpin Prompt" : "Pin Prompt to Top",
                       this, &PromptHistoryDock::onTogglePinClicked);
        menu.addSeparator();
        QAction* upAct = menu.addAction("Move Up", this, &PromptHistoryDock::onMoveUpClicked);
        upAct->setEnabled(m_upBtn->isEnabled());
        QAction* downAct = menu.addAction("Move Down", this, &PromptHistoryDock::onMoveDownClicked);
        downAct->setEnabled(m_downBtn->isEnabled());
        menu.addSeparator();
        menu.addAction("Delete Prompt", this, &PromptHistoryDock::onDeleteSelectedClicked);
    }
    menu.addSeparator();
    menu.addAction("Clear All Unpinned Prompts", this, []() {
        auto list = ConfigManager::instance().promptHistory();
        QVector<PromptHistoryItem> pinnedOnly;
        for (const auto& it : list) {
            if (it.pinned) pinnedOnly.append(it);
        }
        ConfigManager::instance().setPromptHistory(pinnedOnly);
    });
    menu.exec(m_listWidget->viewport()->mapToGlobal(pos));
}
