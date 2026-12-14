// src/ui/SkillSelectionComboBox.cpp
#include "SkillSelectionComboBox.h"
#include <QAbstractItemView>
#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QSet>
#include <QSignalBlocker>
#include <QStandardItem>
#include <QStandardItemModel>

SkillSelectionComboBox::SkillSelectionComboBox(QWidget* parent)
    : QComboBox(parent),
    m_model(new QStandardItemModel(this)) {
    setModel(m_model);
    setEditable(true);
    setInsertPolicy(QComboBox::NoInsert);
    lineEdit()->setReadOnly(true);
    lineEdit()->setCursor(Qt::ArrowCursor);
    lineEdit()->installEventFilter(this);

    if (auto* v = view()) {
        v->installEventFilter(this);
        if (auto* vp = v->viewport()) {
            vp->installEventFilter(this);
        }
    }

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
    connect(this, &QComboBox::activated, this, [this](int) {
        if (!m_updating) updateSummary();
    });
    updateSummary();
}

bool SkillSelectionComboBox::isPopupOpen() const {
    return (m_popupContainer && m_popupContainer->isVisible()) ||
           (view() && view()->isVisible());
}

void SkillSelectionComboBox::setSkills(const QVector<SkillDefinition>& skills) {
    const QStringList previousSelection = selectedSkillNames();
    QSet<QString> prevKeys;
    for (const QString& name : previousSelection) {
        prevKeys.insert(name.trimmed().toLower());
    }

    m_updating = true;
    m_model->clear();

    QSet<QString> availableKeys;
    for (const SkillDefinition& skill : skills) {
        const QString scope = skill.scope == SkillScope::Project ? QStringLiteral("project") : QStringLiteral("user");
        auto* item = new QStandardItem(QStringLiteral("%1 [%2]").arg(skill.name, scope));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        const QString key = skill.name.trimmed().toLower();
        availableKeys.insert(key);
        item->setCheckState(prevKeys.contains(key) ? Qt::Checked : Qt::Unchecked);
        item->setData(skill.name, Qt::UserRole);
        item->setToolTip(QStringLiteral("%1\n\nScope: %2\nSource: %3")
                             .arg(skill.description, scope, QDir::toNativeSeparators(skill.filePath)));
        m_model->appendRow(item);
    }

    QStringList stillMissing;
    for (const QString& miss : m_missingSkills) {
        if (!availableKeys.contains(miss.trimmed().toLower())) {
            stillMissing.append(miss);
        }
    }
    m_missingSkills = stillMissing;

    setCurrentIndex(-1);
    setEnabled(!skills.isEmpty());
    m_updating = false;
    updateSummary();
    emit selectionChanged();
}

void SkillSelectionComboBox::setSelectedSkillNames(const QStringList& names) {
    QSet<QString> requestedKeys;
    QStringList orderedRequested;
    for (const QString& raw : names) {
        const QString clean = raw.trimmed();
        const QString key = clean.toLower();
        if (key.isEmpty() || requestedKeys.contains(key)) continue;
        requestedKeys.insert(key);
        orderedRequested.append(clean);
    }

    QSet<QString> matchedKeys;
    m_updating = true;
    for (int row = 0; row < m_model->rowCount(); ++row) {
        if (auto* item = m_model->item(row)) {
            const QString key = item->data(Qt::UserRole).toString().trimmed().toLower();
            const bool selected = requestedKeys.contains(key);
            if (selected) matchedKeys.insert(key);
            item->setCheckState(selected ? Qt::Checked : Qt::Unchecked);
        }
    }
    setCurrentIndex(-1);
    m_updating = false;

    m_missingSkills.clear();
    for (const QString& req : orderedRequested) {
        if (!matchedKeys.contains(req.toLower())) {
            m_missingSkills.append(req);
        }
    }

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

void SkillSelectionComboBox::showPopup() {
    if (!isEnabled() || m_model->rowCount() == 0) return;

    // Отключаем 150-мс анимацию разворачивания (qScrollEffect на Windows),
    // чтобы контейнер popup становился видимым и принимал клики сразу.
    const bool animateComboWasEnabled = QApplication::isEffectEnabled(Qt::UI_AnimateCombo);
    if (animateComboWasEnabled) {
        QApplication::setEffectEnabled(Qt::UI_AnimateCombo, false);
    }
    QComboBox::showPopup();
    if (animateComboWasEnabled) {
        QApplication::setEffectEnabled(Qt::UI_AnimateCombo, true);
    }

    m_pressedRow = -1;

    if (auto* v = view()) {
        if (auto* container = v->window(); container && container != this && container != window()) {
            m_popupContainer = container;
            container->removeEventFilter(this);
            container->installEventFilter(this);
        }
        // Переустанавливаем фильтр последним (LIFO), чтобы перехватывать клики мыши
        // до внутреннего QComboBoxPrivateContainer и не давать ему закрывать список.
        v->removeEventFilter(this);
        v->installEventFilter(this);
        if (auto* vp = v->viewport()) {
            vp->removeEventFilter(this);
            vp->installEventFilter(this);
        }
        if (!v->currentIndex().isValid() && m_model->rowCount() > 0) {
            v->setCurrentIndex(m_model->index(0, 0));
        }
    }
}

void SkillSelectionComboBox::hidePopup() {
    m_pressedRow = -1;
    m_openingFromLineEditPress = false;
    if (QApplication::mouseButtons() != Qt::NoButton) {
        m_lastMouseHideTimer.restart();
    } else {
        m_lastMouseHideTimer.invalidate();
    }
    QComboBox::hidePopup();
    updateSummary();
}

void SkillSelectionComboBox::toggleRow(int row) {
    if (row < 0 || row >= m_model->rowCount()) return;
    QStandardItem* item = m_model->item(row);
    if (!item || !item->isEnabled() || !item->isCheckable()) return;
    const Qt::CheckState next = (item->checkState() == Qt::Checked) ? Qt::Unchecked : Qt::Checked;
    item->setCheckState(next);
}

bool SkillSelectionComboBox::eventFilter(QObject* watched, QEvent* event) {
    if (watched == lineEdit()) {
        if (event->type() == QEvent::MouseButtonPress) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                if (!isEnabled() || m_model->rowCount() == 0) return false;
                if (isPopupOpen()) {
                    m_openingFromLineEditPress = false;
                    hidePopup();
                    return true;
                }
                if (m_lastMouseHideTimer.isValid() && m_lastMouseHideTimer.elapsed() < 200) {
                    m_openingFromLineEditPress = false;
                    return true;
                }
                m_openingFromLineEditPress = true;
                showPopup();
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::MouseButtonDblClick) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                m_openingFromLineEditPress = false;
                return true;
            }
        }
        return QComboBox::eventFilter(watched, event);
    }

    if (m_popupContainer && watched == m_popupContainer) {
        if (event->type() == QEvent::Hide) {
            m_pressedRow = -1;
            m_openingFromLineEditPress = false;
            if (QApplication::mouseButtons() != Qt::NoButton) {
                m_lastMouseHideTimer.restart();
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton && m_openingFromLineEditPress) {
                m_openingFromLineEditPress = false;
                return true;
            }
        }
        return QComboBox::eventFilter(watched, event);
    }

    auto* v = view();
    if (v && watched == v->viewport()) {
        if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                m_openingFromLineEditPress = false;
                const QPoint pos = me->position().toPoint();
                if (!v->viewport()->rect().contains(pos)) {
                    m_pressedRow = -1;
                    return false;
                }
                const QModelIndex idx = v->indexAt(pos);
                if (idx.isValid()) {
                    m_pressedRow = idx.row();
                    v->setCurrentIndex(idx);
                    return true;
                }
                m_pressedRow = -1;
                return true;
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            auto* me = static_cast<QMouseEvent*>(event);
            if (me->button() == Qt::LeftButton) {
                const bool fromOpeningClick = m_openingFromLineEditPress;
                m_openingFromLineEditPress = false;
                const QPoint pos = me->position().toPoint();
                if (!v->viewport()->rect().contains(pos)) {
                    m_pressedRow = -1;
                    return false;
                }
                const QModelIndex idx = v->indexAt(pos);
                const int pressed = m_pressedRow;
                m_pressedRow = -1;
                if (!fromOpeningClick && idx.isValid() && pressed >= 0 && idx.row() == pressed) {
                    toggleRow(idx.row());
                }
                return true;
            }
        }
        return QComboBox::eventFilter(watched, event);
    }

    if (v && watched == v && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Space) {
            const QModelIndex idx = v->currentIndex();
            if (idx.isValid()) {
                toggleRow(idx.row());
                return true;
            }
        } else if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter || ke->key() == Qt::Key_Escape) {
            hidePopup();
            return true;
        }
    }

    return QComboBox::eventFilter(watched, event);
}

void SkillSelectionComboBox::updateSummary() {
    const QStringList selected = selectedSkillNames();
    QString text;
    if (m_model->rowCount() == 0) {
        text = QStringLiteral("No skills found");
    } else if (selected.isEmpty()) {
        text = QStringLiteral("No skills selected");
    } else if (selected.size() == 1) {
        text = selected.first();
    } else {
        text = QStringLiteral("%1 skills selected").arg(selected.size());
    }

    setEnabled(m_model->rowCount() > 0);
    QSignalBlocker blocker(lineEdit());
    lineEdit()->setText(text);
    lineEdit()->setCursorPosition(0);

    QString tip = m_model->rowCount() == 0
                      ? QStringLiteral("Create SKILL.md in ~/.aide/skills/<name>/ or .agents/skills/<name>/")
                      : (selected.isEmpty()
                             ? QStringLiteral("Optional: select one or more skills for this request")
                             : selected.join(QStringLiteral(", ")));
    if (!m_missingSkills.isEmpty()) {
        tip += QStringLiteral("\n\n") + SkillRegistry::formatMissingSkillsWarning(m_missingSkills);
    }
    setToolTip(tip);
}
