// src/ui/EditorPreferencesDialog.cpp
#include "EditorPreferencesDialog.h"
#include "../syntax/ThemeAndSyntaxDownloader.h"
#include "../syntax/LexicalHighlighter.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QComboBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTreeWidget>
#include <QStackedWidget>
#include <QHeaderView>
#include <QFileDialog>
#include <QFileInfo>
#include <QFile>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QHash>
#include <QMap>
#include <algorithm>

EditorPreferencesDialog::EditorPreferencesDialog(ThemeAndSyntaxDownloader* downloader, QWidget* parent)
    : QDialog(parent), m_downloader(downloader) {
    setWindowTitle("Editor Preferences — File Types & Syntax Highlighting");
    resize(820, 560);

    auto* mainLay = new QVBoxLayout(this);

    // 1. Источник определений синтаксиса
    auto* srcGroup = new QGroupBox("Syntax Definitions Source (KDE Kate XML Format)", this);
    auto* srcLay = new QVBoxLayout(srcGroup);

    auto* urlRow = new QHBoxLayout();
    urlRow->addWidget(new QLabel("Remote Syntax Base URL:", srcGroup));
    m_baseUrlEdit = new QLineEdit(ConfigManager::instance().syntaxBaseUrl(), srcGroup);
    auto* resetUrlBtn = new QPushButton("Reset Default", srcGroup);
    urlRow->addWidget(m_baseUrlEdit, 1);
    urlRow->addWidget(resetUrlBtn);
    srcLay->addLayout(urlRow);

    auto* kdeRow = new QHBoxLayout();
    m_indexKdeBtn = new QPushButton("1. Index All KDE Syntaxes from Web", srcGroup);
    m_kdeRemoteCombo = new QComboBox(srcGroup);
    m_kdeRemoteCombo->setMinimumWidth(220);
    m_kdeRemoteCombo->setPlaceholderText("Click 'Index All KDE Syntaxes'...");
    m_downloadSelectedBtn = new QPushButton("2. Download && Register Selected", srcGroup);
    m_downloadSelectedBtn->setEnabled(false);
    auto* importLocalBtn = new QPushButton("Import Syntax XML from Disk...", srcGroup);

    kdeRow->addWidget(m_indexKdeBtn);
    kdeRow->addWidget(m_kdeRemoteCombo, 1);
    kdeRow->addWidget(m_downloadSelectedBtn);
    kdeRow->addWidget(importLocalBtn);
    srcLay->addLayout(kdeRow);

    m_statusLabel = new QLabel("Ready. Local syntax storage: " + ConfigManager::instance().syntaxDirPath(), srcGroup);
    srcLay->addWidget(m_statusLabel);
    mainLay->addWidget(srcGroup);

    // 2. Табличное и древовидное представления типов файлов
    auto* fileTypesGroup = new QGroupBox("Available File Types & Extensions Mapping", this);
    auto* fileTypesLay = new QVBoxLayout(fileTypesGroup);

    auto* viewRow = new QHBoxLayout();
    viewRow->addWidget(new QLabel("View:", fileTypesGroup));
    m_fileTypeViewCombo = new QComboBox(fileTypesGroup);
    m_fileTypeViewCombo->setObjectName("fileTypeViewCombo");
    m_fileTypeViewCombo->addItem("Table");
    m_fileTypeViewCombo->addItem("Tree by Category");
    viewRow->addWidget(m_fileTypeViewCombo);
    viewRow->addStretch();
    auto* enabledHint = new QLabel("Checked syntaxes are supported by the project", fileTypesGroup);
    enabledHint->setStyleSheet("color: palette(mid);");
    viewRow->addWidget(enabledHint);
    fileTypesLay->addLayout(viewRow);

    m_fileTypeViewStack = new QStackedWidget(fileTypesGroup);
    m_fileTypeViewStack->setObjectName("fileTypeViewStack");

    m_table = new QTableWidget(0, 4, m_fileTypeViewStack);
    m_table->setObjectName("fileTypeTable");
    m_table->setHorizontalHeaderLabels({"Language ID", "Display Name", "Syntax File (.xml)", "Extensions (comma-separated)"});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSortIndicatorShown(true);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_fileTypeViewStack->addWidget(m_table);

    m_tree = new QTreeWidget(m_fileTypeViewStack);
    m_tree->setObjectName("fileTypeTree");
    m_tree->setColumnCount(4);
    m_tree->setHeaderLabels({"Language ID / Category", "Display Name", "Syntax File (.xml)", "Extensions"});
    m_tree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_tree->header()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_tree->setUniformRowHeights(true);
    m_fileTypeViewStack->addWidget(m_tree);
    fileTypesLay->addWidget(m_fileTypeViewStack);

    auto* tblBtnRow = new QHBoxLayout();
    auto* addRowBtn = new QPushButton("+ Add File Type", fileTypesGroup);
    auto* removeRowBtn = new QPushButton("- Remove Selected", fileTypesGroup);
    auto* sortByLangBtn = new QPushButton("Sort by Language ID", fileTypesGroup);
    auto* syncAllBtn = new QPushButton("Download All Missing XMLs", fileTypesGroup);
    tblBtnRow->addWidget(addRowBtn);
    tblBtnRow->addWidget(removeRowBtn);
    tblBtnRow->addWidget(sortByLangBtn);
    tblBtnRow->addStretch();
    tblBtnRow->addWidget(syncAllBtn);
    fileTypesLay->addLayout(tblBtnRow);
    mainLay->addWidget(fileTypesGroup, 1);

    // 3. Кнопки OK / Cancel
    auto* btnBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    mainLay->addWidget(btnBox);

    ConfigManager::instance().repairFileTypeExtensions();
    populateTable(ConfigManager::instance().fileTypeRules());
    const int savedViewIndex = ConfigManager::instance().fileTypeTreeViewEnabled() ? 1 : 0;
    m_fileTypeViewCombo->setCurrentIndex(savedViewIndex);
    m_fileTypeViewStack->setCurrentIndex(savedViewIndex);

    // Автозаполнение .xml и расширений при изменении Language ID
    connect(m_table, &QTableWidget::cellChanged, this, [this](int row, int col) {
        if (col != 0) return;
        auto* langItem = m_table->item(row, 0);
        if (!langItem) return;
        QString langId = langItem->text().trimmed().toLower();
        if (langId.isEmpty() || langId == "custom") return;

        m_table->blockSignals(true);
        m_table->setSortingEnabled(false);

        int currentRow = m_table->row(langItem);
        auto* nameItem = m_table->item(currentRow, 1);
        auto* xmlItem = m_table->item(currentRow, 2);
        auto* extItem = m_table->item(currentRow, 3);

        QString xmlFile = langId + ".xml";
        if (xmlItem && (xmlItem->text().trimmed().isEmpty() || xmlItem->text() == "custom.xml")) {
            xmlItem->setText(xmlFile);
        }

        QString localXmlPath = ConfigManager::instance().syntaxDirPath() + "/" + (xmlItem ? xmlItem->text().trimmed() : xmlFile);
        QStringList knownExts;
        QString dispName;
        if (QFile::exists(localXmlPath)) {
            auto meta = LexicalHighlighter::inspectSyntaxXml(localXmlPath);
            if (meta.valid) {
                dispName = meta.name;
                knownExts = meta.extensions;
            }
        }
        if (knownExts.isEmpty()) {
            knownExts = ConfigManager::knownExtensionsForLanguage(langId);
        }

        if (nameItem && (nameItem->text().trimmed().isEmpty() || nameItem->text() == "Custom Language")) {
            nameItem->setText(dispName.isEmpty() ? langId.toUpper() : dispName);
        }
        if (extItem && !knownExts.isEmpty()) {
            QString curExt = extItem->text().trimmed().toLower();
            if (curExt.isEmpty() || curExt == "ext" || curExt == langId) {
                extItem->setText(knownExts.join(", "));
            }
        }

        m_table->setSortingEnabled(true);
        m_table->sortItems(0, Qt::AscendingOrder);
        m_table->blockSignals(false);
    });

    connect(m_fileTypeViewCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index == 1) {
            populateTree(collectRulesFromTable());
        } else {
            applyTreeEnabledStatesToTable();
        }
        m_fileTypeViewStack->setCurrentIndex(index);
    });

    connect(resetUrlBtn, &QPushButton::clicked, this, [this]() {
        m_baseUrlEdit->setText("https://raw.githubusercontent.com/KDE/syntax-highlighting/master/data/syntax/");
    });
    connect(m_indexKdeBtn, &QPushButton::clicked, this, &EditorPreferencesDialog::onIndexKdeClicked);
    connect(m_downloadSelectedBtn, &QPushButton::clicked, this, &EditorPreferencesDialog::onDownloadSelectedKdeSyntax);
    connect(importLocalBtn, &QPushButton::clicked, this, &EditorPreferencesDialog::onImportLocalSyntaxFile);
    connect(addRowBtn, &QPushButton::clicked, this, &EditorPreferencesDialog::onAddCustomRow);
    connect(removeRowBtn, &QPushButton::clicked, this, &EditorPreferencesDialog::onRemoveSelectedRow);
    connect(sortByLangBtn, &QPushButton::clicked, this, [this]() {
        m_table->sortItems(0, Qt::AscendingOrder);
    });

    connect(syncAllBtn, &QPushButton::clicked, this, [this]() {
        ConfigManager::instance().setSyntaxBaseUrl(m_baseUrlEdit->text());
        ConfigManager::instance().setFileTypeRules(collectRulesFromTable());
        m_statusLabel->setText("Downloading syntax files from remote repository...");
        m_downloader->forceDownloadAll();
    });

    connect(m_downloader, &ThemeAndSyntaxDownloader::kdeSyntaxIndexFetched, this,
            [this](const QStringList& files, const QString& err) {
                m_indexKdeBtn->setEnabled(true);
                if (!err.isEmpty()) {
                    m_statusLabel->setText("Failed to index KDE repository: " + err);
                    return;
                }
                m_kdeRemoteCombo->clear();
                m_kdeRemoteCombo->addItems(files);
                m_downloadSelectedBtn->setEnabled(!files.isEmpty());
                m_statusLabel->setText(QString("Indexed %1 KDE syntax definitions from repository.").arg(files.size()));
            });

    connect(m_downloader, &ThemeAndSyntaxDownloader::allDownloadsFinished, this, [this]() {
        populateTable(ConfigManager::instance().fileTypeRules());
        m_statusLabel->setText("Syntax download complete and file extensions updated.");
    });

    connect(btnBox, &QDialogButtonBox::accepted, this, &EditorPreferencesDialog::onAcceptChanges);
    connect(btnBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

void EditorPreferencesDialog::populateTable(const QVector<FileTypeRule>& rules) {
    QVector<FileTypeRule> sortedRules = rules;
    std::sort(sortedRules.begin(), sortedRules.end(), [](const FileTypeRule& a, const FileTypeRule& b) {
        return a.langId.compare(b.langId, Qt::CaseInsensitive) < 0;
    });

    m_table->blockSignals(true);
    m_table->setSortingEnabled(false);
    m_table->setRowCount(0);

    for (const auto& r : sortedRules) {
        int row = m_table->rowCount();
        m_table->insertRow(row);
        auto* langItem = new QTableWidgetItem(r.langId);
        langItem->setFlags(langItem->flags() | Qt::ItemIsUserCheckable);
        langItem->setCheckState(r.enabled ? Qt::Checked : Qt::Unchecked);
        langItem->setData(Qt::UserRole + 1, r.category);
        m_table->setItem(row, 0, langItem);
        m_table->setItem(row, 1, new QTableWidgetItem(r.displayName));
        m_table->setItem(row, 2, new QTableWidgetItem(r.syntaxFile));
        m_table->setItem(row, 3, new QTableWidgetItem(r.extensions.join(", ")));
    }

    m_table->setSortingEnabled(true);
    m_table->sortItems(0, Qt::AscendingOrder);
    m_table->blockSignals(false);
    populateTree(sortedRules);
}

void EditorPreferencesDialog::populateTree(const QVector<FileTypeRule>& rules) {
    QVector<FileTypeRule> sortedRules = rules;
    std::sort(sortedRules.begin(), sortedRules.end(), [](const FileTypeRule& a, const FileTypeRule& b) {
        int cmp = a.category.compare(b.category, Qt::CaseInsensitive);
        if (cmp != 0) return cmp < 0;
        cmp = a.displayName.compare(b.displayName, Qt::CaseInsensitive);
        if (cmp != 0) return cmp < 0;
        return a.langId.compare(b.langId, Qt::CaseInsensitive) < 0;
    });

    m_tree->blockSignals(true);
    m_tree->clear();
    QMap<QString, QTreeWidgetItem*> categories;

    for (const auto& r : sortedRules) {
        const QString category = r.category.trimmed().isEmpty() ? QStringLiteral("Other") : r.category.trimmed();
        auto categoryIt = categories.find(category);
        if (categoryIt == categories.end()) {
            auto* categoryItem = new QTreeWidgetItem(m_tree, {category});
            categoryItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable |
                                   Qt::ItemIsUserCheckable | Qt::ItemIsAutoTristate);
            categoryIt = categories.insert(category, categoryItem);
        }

        auto* item = new QTreeWidgetItem(categoryIt.value());
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setText(0, r.langId);
        item->setText(1, r.displayName);
        item->setText(2, r.syntaxFile);
        item->setText(3, r.extensions.join(", "));
        item->setData(0, Qt::UserRole, r.langId.toLower());
        item->setCheckState(0, r.enabled ? Qt::Checked : Qt::Unchecked);
    }

    for (auto it = categories.cbegin(); it != categories.cend(); ++it) {
        int checkedCount = 0;
        for (int i = 0; i < it.value()->childCount(); ++i) {
            if (it.value()->child(i)->checkState(0) == Qt::Checked) ++checkedCount;
        }
        it.value()->setCheckState(0, checkedCount == 0 ? Qt::Unchecked
                                     : checkedCount == it.value()->childCount() ? Qt::Checked
                                                                                : Qt::PartiallyChecked);
    }
    m_tree->expandAll();
    m_tree->blockSignals(false);
}

void EditorPreferencesDialog::applyTreeEnabledStatesToTable() {
    QHash<QString, Qt::CheckState> enabledStates;
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        const auto* category = m_tree->topLevelItem(i);
        for (int j = 0; j < category->childCount(); ++j) {
            const auto* item = category->child(j);
            enabledStates.insert(item->data(0, Qt::UserRole).toString(), item->checkState(0));
        }
    }

    m_table->blockSignals(true);
    for (int row = 0; row < m_table->rowCount(); ++row) {
        auto* langItem = m_table->item(row, 0);
        if (!langItem) continue;
        const auto stateIt = enabledStates.constFind(langItem->text().trimmed().toLower());
        if (stateIt != enabledStates.cend()) langItem->setCheckState(stateIt.value());
    }
    m_table->blockSignals(false);
}

QVector<FileTypeRule> EditorPreferencesDialog::collectRulesFromTable() const {
    QHash<QString, Qt::CheckState> treeEnabledStates;
    if (m_fileTypeViewStack->currentWidget() == m_tree) {
        for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
            const auto* category = m_tree->topLevelItem(i);
            for (int j = 0; j < category->childCount(); ++j) {
                const auto* item = category->child(j);
                treeEnabledStates.insert(item->data(0, Qt::UserRole).toString(), item->checkState(0));
            }
        }
    }

    QVector<FileTypeRule> rules;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        auto getCell = [&](int col) {
            auto* it = m_table->item(row, col);
            return it ? it->text().trimmed() : QString();
        };
        auto* langItem = m_table->item(row, 0);
        FileTypeRule r;
        r.langId = getCell(0).toLower();
        r.displayName = getCell(1);
        r.syntaxFile = getCell(2);
        r.category = langItem ? langItem->data(Qt::UserRole + 1).toString() : QStringLiteral("Other");
        if (r.category.trimmed().isEmpty()) r.category = QStringLiteral("Other");
        r.enabled = !langItem || langItem->checkState() == Qt::Checked;
        const auto treeState = treeEnabledStates.constFind(r.langId);
        if (treeState != treeEnabledStates.cend()) r.enabled = treeState.value() == Qt::Checked;
        QString extRaw = getCell(3);
        extRaw.replace(';', ',');
        for (QString e : extRaw.split(',', Qt::SkipEmptyParts)) {
            e = e.trimmed().toLower();
            if (e.startsWith("*.")) e = e.mid(2);
            else if (e.startsWith('.')) e = e.mid(1);
            if (!e.isEmpty() && !r.extensions.contains(e)) r.extensions.append(e);
        }
        if (!r.langId.isEmpty()) rules.append(r);
    }

    std::sort(rules.begin(), rules.end(), [](const FileTypeRule& a, const FileTypeRule& b) {
        return a.langId.compare(b.langId, Qt::CaseInsensitive) < 0;
    });
    return rules;
}

void EditorPreferencesDialog::onIndexKdeClicked() {
    m_indexKdeBtn->setEnabled(false);
    m_statusLabel->setText("Fetching KDE syntax list from GitHub API...");
    m_downloader->fetchKdeSyntaxRepositoryIndex();
}

void EditorPreferencesDialog::onDownloadSelectedKdeSyntax() {
    QString xmlFile = m_kdeRemoteCombo->currentText().trimmed();
    if (xmlFile.isEmpty()) return;
    ConfigManager::instance().setSyntaxBaseUrl(m_baseUrlEdit->text());
    ConfigManager::instance().setFileTypeRules(collectRulesFromTable());
    m_statusLabel->setText("Downloading " + xmlFile + "...");
    m_downloader->downloadSpecificSyntaxFiles({xmlFile}, true);
}

void EditorPreferencesDialog::onImportLocalSyntaxFile() {
    QString startDir = ConfigManager::instance().resolveInitialDialogDir();
    QString path = QFileDialog::getOpenFileName(this, "Import Syntax Highlighting XML File",
                                                startDir, "Syntax Files (*.xml *.json);;All Files (*)");
    if (path.isEmpty()) return;

    ConfigManager::instance().setLastDialogDir(path);
    QFileInfo fi(path);
    QString destPath = ConfigManager::instance().syntaxDirPath() + "/" + fi.fileName();
    if (QFile::exists(destPath) && QFileInfo(destPath).canonicalFilePath() != fi.canonicalFilePath()) {
        QFile::remove(destPath);
    }
    QFile::copy(path, destPath);

    auto meta = LexicalHighlighter::inspectSyntaxXml(destPath);

    FileTypeRule r;
    r.langId = fi.baseName().toLower();
    r.displayName = meta.valid ? meta.name : fi.baseName().toUpper();
    r.syntaxFile = fi.fileName();
    r.category = meta.valid && !meta.section.trimmed().isEmpty() ? meta.section.trimmed() : QStringLiteral("Other");
    r.extensions = (meta.valid && !meta.extensions.isEmpty())
                       ? meta.extensions
                       : ConfigManager::knownExtensionsForLanguage(r.langId);
    if (r.extensions.isEmpty()) {
        r.extensions = {r.langId};
    }

    auto current = collectRulesFromTable();
    ConfigManager::instance().setFileTypeRules(current);
    ConfigManager::instance().upsertFileTypeRule(r);
    populateTable(ConfigManager::instance().fileTypeRules());

    m_statusLabel->setText(QString("Imported '%1' (%2) with extensions: %3")
                               .arg(r.displayName, r.syntaxFile, r.extensions.join(", ")));
}

void EditorPreferencesDialog::onAddCustomRow() {
    if (m_fileTypeViewStack->currentWidget() == m_tree) m_fileTypeViewCombo->setCurrentIndex(0);
    m_table->blockSignals(true);
    m_table->setSortingEnabled(false);

    int row = m_table->rowCount();
    m_table->insertRow(row);
    auto* langItem = new QTableWidgetItem("custom");
    langItem->setFlags(langItem->flags() | Qt::ItemIsUserCheckable);
    langItem->setCheckState(Qt::Checked);
    langItem->setData(Qt::UserRole + 1, QStringLiteral("Other"));
    m_table->setItem(row, 0, langItem);
    m_table->setItem(row, 1, new QTableWidgetItem("Custom Language"));
    m_table->setItem(row, 2, new QTableWidgetItem("custom.xml"));
    m_table->setItem(row, 3, new QTableWidgetItem("ext"));

    m_table->setSortingEnabled(true);
    m_table->blockSignals(false);

    int sortedRow = m_table->row(langItem);
    m_table->selectRow(sortedRow);
    m_table->scrollToItem(langItem);
}

void EditorPreferencesDialog::onRemoveSelectedRow() {
    QString selectedLangId;
    if (m_fileTypeViewStack->currentWidget() == m_tree) {
        if (auto* item = m_tree->currentItem(); item && item->parent()) {
            selectedLangId = item->data(0, Qt::UserRole).toString();
        }
        m_fileTypeViewCombo->setCurrentIndex(0);
    }

    int row = m_table->currentRow();
    if (!selectedLangId.isEmpty()) {
        for (int i = 0; i < m_table->rowCount(); ++i) {
            const auto* item = m_table->item(i, 0);
            if (item && item->text().trimmed().toLower() == selectedLangId) {
                row = i;
                break;
            }
        }
    }
    if (row >= 0) m_table->removeRow(row);
}

void EditorPreferencesDialog::onAcceptChanges() {
    ConfigManager::instance().setSyntaxBaseUrl(m_baseUrlEdit->text());
    ConfigManager::instance().setFileTypeTreeViewEnabled(m_fileTypeViewCombo->currentIndex() == 1);
    ConfigManager::instance().setFileTypeRules(collectRulesFromTable());
    accept();
}
