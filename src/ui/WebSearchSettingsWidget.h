#pragma once

#include <QWidget>
#include "../core/ConfigManager.h"
#include "../web/WebSearchProvider.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class WebSearchManager;

class WebSearchSettingsWidget : public QWidget {
    Q_OBJECT
public:
    explicit WebSearchSettingsWidget(WebSearchManager* manager, QWidget* parent = nullptr);

    void setConfig(const WebSearchConfig& config);
    WebSearchConfig config() const;

private:
    void updateProviderPage();
    void testConnection();

    WebSearchManager* m_manager = nullptr;
    QCheckBox* m_enabledCheck = nullptr;
    QComboBox* m_providerCombo = nullptr;
    QStackedWidget* m_providerStack = nullptr;
    QLineEdit* m_searxngEndpointEdit = nullptr;
    QLineEdit* m_braveKeyEdit = nullptr;
    QLineEdit* m_tavilyKeyEdit = nullptr;
    QSpinBox* m_maxResultsSpin = nullptr;
    QSpinBox* m_timeoutSpin = nullptr;
    QSpinBox* m_maxPageCharsSpin = nullptr;
    QSpinBox* m_maxRequestsSpin = nullptr;
    QCheckBox* m_safeSearchCheck = nullptr;
    QCheckBox* m_allowFetchCheck = nullptr;
    QCheckBox* m_enrichPromptsCheck = nullptr;
    QPushButton* m_testButton = nullptr;
    QLabel* m_statusLabel = nullptr;
    QString m_testRequestId;
};
