// src/ui/SkillSelectionComboBox.cpp
#include "SkillSelectionComboBox.h"
#include <QDir>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStandardItem>

SkillSelectionComboBox::SkillSelectionComboBox(QWidget* parent)
    : QComboBox(parent),
      m_model(new QStandardItemModel(this)) {
    setModel(m_model);
    setEditable(true);
    setInsertPolicy(QComboBox::NoInsert);
    lineEdit()->setReadOnly(true);
    setMinimumContentsLength(20);
    setSizeAdjustPolicy(QComboBox::AdjustToContents);
    connect(m_model, &QStandardItemModel::itemChanged, this, [this](QStandardItem*) {
        if (m_updating) return;
        updateSummary();
        emit selectionChanged();
    });
    connect(this, &QComboBox::currentIndexChanged, this, [this](int) {
        if (!m_updating) updateSummary();
    });
    updateSummary();
}

void SkillSelectionComboBox::setSkills(const QVector<SkillDefinition>& skills) {
    const QStringList previousSelection = selectedSkillNames();
    m_updating = true;
    m_model->clear();

    for (const SkillDefinition& skill : skills) {
        const QString scope = skill.scope == SkillScope::Project ? "project" : "user";
        auto* item = new QStandardItem(QString("%1 [%2]").arg(skill.name, scope));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(previousSelection.contains(skill.name) ? Qt::Checked : Qt::Unchecked);
        item->setData(skill.name, Qt::UserRole);
        item->setToolTip(QString("%1\n\nScope: %2\nSource: %3")
                             .arg(skill.description, scope, QDir::toNativeSeparators(skill.filePath)));
        m_model->appendRow(item);
    }

    setEnabled(!skills.isEmpty());
    m_updating = false;
    updateSummary();
    emit selectionChanged();
}

void SkillSelectionComboBox::setSelectedSkillNames(const QStringList& names) {
    m_updating = true;
    for (int row = 0; row < m_model->rowCount(); ++row) {
        if (auto* item = m_model->item(row)) {
            item->setCheckState(names.contains(item->data(Qt::UserRole).toString()) ? Qt::Checked : Qt::Unchecked);
        }
    }
    m_updating = false;
    updateSummary();
}

QStringList SkillSelectionComboBox::selectedSkillNames() const {
    QStringList names;
    for (int row = 0; row < m_model->rowCount(); ++row) {
        const QStandardItem* item = m_model->item(row);
        if (item && item->checkState() == Qt::Checked) {
            names.append(item->data(Qt::UserRole).toString());
        }
    }
    return names;
}

void SkillSelectionComboBox::updateSummary() {
    const QStringList selected = selectedSkillNames();
    QString text;
    if (m_model->rowCount() == 0) {
        text = "No skills found";
    } else if (selected.isEmpty()) {
        text = "No skills selected";
    } else if (selected.size() == 1) {
        text = selected.first();
    } else {
        text = QString("%1 skills selected").arg(selected.size());
    }

    setEnabled(m_model->rowCount() > 0);
    QSignalBlocker blocker(lineEdit());
    lineEdit()->setText(text);
    lineEdit()->setCursorPosition(0);
    setToolTip(m_model->rowCount() == 0
                   ? QString("Create SKILL.md in ~/.aide/skills/<name>/ or .agents/skills/<name>/")
                   : selected.isEmpty()
                       ? QString("Optional: select one or more skills for this request")
                       : selected.join(", "));
}
