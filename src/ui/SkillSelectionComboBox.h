// src/ui/SkillSelectionComboBox.h
#pragma once
#include <QComboBox>
#include <QElapsedTimer>
#include <QPointer>
#include <QStringList>
#include <QVector>
#include "../core/SkillRegistry.h"

class QStandardItemModel;
class QWidget;

class SkillSelectionComboBox : public QComboBox {
    Q_OBJECT
public:
    explicit SkillSelectionComboBox(QWidget* parent = nullptr);

    void setSkills(const QVector<SkillDefinition>& skills);
    void setSelectedSkillNames(const QStringList& names);
    QStringList selectedSkillNames() const;
    QStringList missingSkillNames() const { return m_missingSkills; }

    void showPopup() override;
    void hidePopup() override;

signals:
    void selectionChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    bool isPopupOpen() const;
    void toggleRow(int row);
    void updateSummary();

    QStandardItemModel* m_model = nullptr;
    QPointer<QWidget> m_popupContainer;
    QStringList m_missingSkills;
    QElapsedTimer m_lastMouseHideTimer;
    int m_pressedRow = -1;
    bool m_openingFromLineEditPress = false;
    bool m_updating = false;
};
