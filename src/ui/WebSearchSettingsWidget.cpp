#include "WebSearchSettingsWidget.h"

#include "../web/WebSearchManager.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>

WebSearchSettingsWidget::WebSearchSettingsWidget(WebSearchManager* manager, QWidget* parent)
    : QWidget(parent), m_manager(manager) {
    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout();

    m_enabledCheck = new QCheckBox(QStringLiteral("Enable web tools for the AI agent"), this);
    m_enabledCheck->setObjectName(QStringLiteral("webSearchEnabledCheckBox"));
    layout->addWidget(m_enabledCheck);

    m_providerCombo = new QComboBox(this);
    m_providerCombo->setObjectName(QStringLiteral("webSearchProviderCombo"));
    m_providerCombo->addItem(QStringLiteral("SearXNG (self-hosted)"), QStringLiteral("searxng"));
    m_providerCombo->addItem(QStringLiteral("Brave Search API"), QStringLiteral("brave"));
    m_providerCombo->addItem(QStringLiteral("Tavily API"), QStringLiteral("tavily"));
    form->addRow(QStringLiteral("Search provider:"), m_providerCombo);

    m_providerStack = new QStackedWidget(this);
    auto* searxngPage = new QWidget(m_providerStack);
    auto* searxngForm = new QFormLayout(searxngPage);
    searxngForm->setContentsMargins(0, 0, 0, 0);
    m_searxngEndpointEdit = new QLineEdit(searxngPage);
    m_searxngEndpointEdit->setObjectName(QStringLiteral("searxngEndpointEdit"));
    m_searxngEndpointEdit->setPlaceholderText(QStringLiteral("http://127.0.0.1:8080"));
    searxngForm->addRow(QStringLiteral("Instance URL:"), m_searxngEndpointEdit);
    auto* searxngHint = new QLabel(QStringLiteral("Enable the JSON search format in the SearXNG settings.yml file."), searxngPage);
    searxngHint->setWordWrap(true);
    searxngForm->addRow(searxngHint);
    m_providerStack->addWidget(searxngPage);

    auto* bravePage = new QWidget(m_providerStack);
    auto* braveForm = new QFormLayout(bravePage);
    braveForm->setContentsMargins(0, 0, 0, 0);
    m_braveKeyEdit = new QLineEdit(bravePage);
    m_braveKeyEdit->setObjectName(QStringLiteral("braveApiKeyEdit"));
    m_braveKeyEdit->setEchoMode(QLineEdit::Password);
    m_braveKeyEdit->setPlaceholderText(QStringLiteral("API key or AIDE_BRAVE_SEARCH_API_KEY"));
    braveForm->addRow(QStringLiteral("API key:"), m_braveKeyEdit);
    m_providerStack->addWidget(bravePage);

    auto* tavilyPage = new QWidget(m_providerStack);
    auto* tavilyForm = new QFormLayout(tavilyPage);
    tavilyForm->setContentsMargins(0, 0, 0, 0);
    m_tavilyKeyEdit = new QLineEdit(tavilyPage);
    m_tavilyKeyEdit->setObjectName(QStringLiteral("tavilyApiKeyEdit"));
    m_tavilyKeyEdit->setEchoMode(QLineEdit::Password);
    m_tavilyKeyEdit->setPlaceholderText(QStringLiteral("API key or AIDE_TAVILY_API_KEY"));
    tavilyForm->addRow(QStringLiteral("API key:"), m_tavilyKeyEdit);
    m_providerStack->addWidget(tavilyPage);
    form->addRow(m_providerStack);

    m_maxResultsSpin = new QSpinBox(this);
    m_maxResultsSpin->setObjectName(QStringLiteral("webSearchMaxResultsSpin"));
    m_maxResultsSpin->setRange(1, 20);
    m_maxResultsSpin->setSuffix(QStringLiteral(" result(s)"));
    form->addRow(QStringLiteral("Maximum results:"), m_maxResultsSpin);

    m_timeoutSpin = new QSpinBox(this);
    m_timeoutSpin->setRange(5, 120);
    m_timeoutSpin->setSuffix(QStringLiteral(" s"));
    form->addRow(QStringLiteral("Request timeout:"), m_timeoutSpin);

    m_maxPageCharsSpin = new QSpinBox(this);
    m_maxPageCharsSpin->setRange(1000, 50000);
    m_maxPageCharsSpin->setSingleStep(1000);
    m_maxPageCharsSpin->setSuffix(QStringLiteral(" chars"));
    form->addRow(QStringLiteral("Page text limit:"), m_maxPageCharsSpin);

    m_maxRequestsSpin = new QSpinBox(this);
    m_maxRequestsSpin->setRange(1, 30);
    form->addRow(QStringLiteral("Web calls per agent session:"), m_maxRequestsSpin);
    layout->addLayout(form);

    m_safeSearchCheck = new QCheckBox(QStringLiteral("Use strict safe-search filtering where supported"), this);
    layout->addWidget(m_safeSearchCheck);
    m_allowFetchCheck = new QCheckBox(QStringLiteral("Allow the agent to read selected pages with web_fetch"), this);
    layout->addWidget(m_allowFetchCheck);
    m_enrichPromptsCheck = new QCheckBox(QStringLiteral("Offer web enrichment by default for project custom prompts"), this);
    m_enrichPromptsCheck->setObjectName(QStringLiteral("webEnrichPromptsCheckBox"));
    layout->addWidget(m_enrichPromptsCheck);

    auto* securityHint = new QLabel(
#ifdef Q_OS_WIN
        QStringLiteral("Hosted API keys are saved in Windows Credential Manager. Environment variables can be used instead.")
#else
        QStringLiteral("Use AIDE_BRAVE_SEARCH_API_KEY or AIDE_TAVILY_API_KEY for hosted providers on this platform.")
#endif
        , this);
    securityHint->setWordWrap(true);
    layout->addWidget(securityHint);

    auto* testRow = new QHBoxLayout();
    m_testButton = new QPushButton(QStringLiteral("Test Connection"), this);
    m_testButton->setObjectName(QStringLiteral("webSearchTestButton"));
    m_testButton->setEnabled(m_manager != nullptr);
    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    testRow->addWidget(m_testButton);
    testRow->addWidget(m_statusLabel, 1);
    layout->addLayout(testRow);
    layout->addStretch();

    connect(m_providerCombo, &QComboBox::currentIndexChanged, this, [this](int) { updateProviderPage(); });
    connect(m_testButton, &QPushButton::clicked, this, &WebSearchSettingsWidget::testConnection);
    if (m_manager) {
        connect(m_manager, &WebSearchManager::searchFinished, this,
                [this](const QString& requestId, const WebSearchResponse& response) {
                    if (requestId != m_testRequestId) return;
                    m_testRequestId.clear();
                    m_testButton->setEnabled(true);
                    m_statusLabel->setText(response.success
                                               ? QStringLiteral("Connected. %1 result(s) returned.").arg(response.results.size())
                                               : response.error);
                });
    }
    updateProviderPage();
}

void WebSearchSettingsWidget::setConfig(const WebSearchConfig& config) {
    m_enabledCheck->setChecked(config.enabled);
    const int providerIndex = m_providerCombo->findData(config.provider);
    m_providerCombo->setCurrentIndex(providerIndex >= 0 ? providerIndex : 0);
    m_searxngEndpointEdit->setText(config.searxngEndpoint);
    m_braveKeyEdit->setText(config.braveApiKey);
    m_tavilyKeyEdit->setText(config.tavilyApiKey);
    m_maxResultsSpin->setValue(config.maxResults);
    m_timeoutSpin->setValue(config.timeoutSec);
    m_maxPageCharsSpin->setValue(config.maxPageChars);
    m_maxRequestsSpin->setValue(config.maxRequestsPerSession);
    m_safeSearchCheck->setChecked(config.safeSearch);
    m_allowFetchCheck->setChecked(config.allowPageFetch);
    m_enrichPromptsCheck->setChecked(config.enrichProjectPrompts);
    updateProviderPage();
}

WebSearchConfig WebSearchSettingsWidget::config() const {
    WebSearchConfig config;
    config.enabled = m_enabledCheck->isChecked();
    config.provider = m_providerCombo->currentData().toString();
    config.searxngEndpoint = m_searxngEndpointEdit->text().trimmed();
    config.braveApiKey = m_braveKeyEdit->text().trimmed();
    config.tavilyApiKey = m_tavilyKeyEdit->text().trimmed();
    config.maxResults = m_maxResultsSpin->value();
    config.timeoutSec = m_timeoutSpin->value();
    config.maxPageChars = m_maxPageCharsSpin->value();
    config.maxRequestsPerSession = m_maxRequestsSpin->value();
    config.safeSearch = m_safeSearchCheck->isChecked();
    config.allowPageFetch = m_allowFetchCheck->isChecked();
    config.enrichProjectPrompts = m_enrichPromptsCheck->isChecked();
    return config;
}

void WebSearchSettingsWidget::updateProviderPage() {
    m_providerStack->setCurrentIndex(qMax(0, m_providerCombo->currentIndex()));
}

void WebSearchSettingsWidget::testConnection() {
    if (!m_manager || !m_testRequestId.isEmpty()) return;
    m_statusLabel->setText(QStringLiteral("Testing..."));
    m_testButton->setEnabled(false);
    m_testRequestId = m_manager->testConnection(config());
}
