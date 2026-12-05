// src/ui/SkillSelectionComboBox.h
#pragma once
#include <QComboBox>
#include <QVector>
#include <QStringList>
#include "../core/SkillRegistry.h"

class QStandardItemModel;

class SkillSelectionComboBox : public QComboBox {
    Q_OBJECT
public:
    explicit SkillSelectionComboBox(QWidget* parent = nullptr);

    void setSkills(const QVector<SkillDefinition>& skills);
    void setSelectedSkillNames(const QStringList& names);
    QStringList selectedSkillNames() const;

signals:
    void selectionChanged();

private:
    void updateSummary();

    QStandardItemModel* m_model = nullptr;
    bool m_updating = false;
};
