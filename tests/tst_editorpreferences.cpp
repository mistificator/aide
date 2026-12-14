#include <QtTest>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include "core/ConfigManager.h"
#include "syntax/ThemeAndSyntaxDownloader.h"
#include "testutils.h"
#include "ui/EditorPreferencesDialog.h"

class TestEditorPreferences : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void fileTypeViewsAndEnabledRulesRoundTrip();

private:
    QTemporaryDir m_home;
};

void TestEditorPreferences::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestEditorPreferences::fileTypeViewsAndEnabledRulesRoundTrip() {
    ConfigManager& config = ConfigManager::instance();
    QVERIFY(config.fileTypeTreeViewEnabled());
    config.setFileTypeRules({
        {QStringLiteral("alpha"), QStringLiteral("Alpha"), QStringLiteral("alpha.xml"),
         {QStringLiteral("a1")}, QStringLiteral("Sources"), true},
        {QStringLiteral("beta"), QStringLiteral("Beta"), QStringLiteral("beta.xml"),
         {QStringLiteral("b1")}, QStringLiteral("Sources"), false},
        {QStringLiteral("gamma"), QStringLiteral("Gamma"), QStringLiteral("gamma.xml"),
         {QStringLiteral("g1")}, QStringLiteral("Scripts"), true}
    });

    ThemeAndSyntaxDownloader downloader;
    EditorPreferencesDialog dialog(&downloader);
    auto* viewCombo = dialog.findChild<QComboBox*>(QStringLiteral("fileTypeViewCombo"));
    auto* viewStack = dialog.findChild<QStackedWidget*>(QStringLiteral("fileTypeViewStack"));
    auto* table = dialog.findChild<QTableWidget*>(QStringLiteral("fileTypeTable"));
    auto* tree = dialog.findChild<QTreeWidget*>(QStringLiteral("fileTypeTree"));
    QVERIFY(viewCombo && viewStack && table && tree);
    QCOMPARE(table->rowCount(), 3);
    QCOMPARE(viewCombo->currentIndex(), 1);
    QCOMPARE(viewStack->currentWidget(), static_cast<QWidget*>(tree));

    auto tableItem = [table](const QString& langId) -> QTableWidgetItem* {
        for (int row = 0; row < table->rowCount(); ++row) {
            auto* item = table->item(row, 0);
            if (item && item->text() == langId) return item;
        }
        return nullptr;
    };
    QVERIFY(tableItem(QStringLiteral("alpha"))->checkState() == Qt::Checked);
    QVERIFY(tableItem(QStringLiteral("beta"))->checkState() == Qt::Unchecked);

    viewCombo->setCurrentIndex(1);
    QCOMPARE(viewStack->currentWidget(), static_cast<QWidget*>(tree));
    QCOMPARE(tree->topLevelItemCount(), 2);

    auto category = [tree](const QString& name) -> QTreeWidgetItem* {
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            auto* item = tree->topLevelItem(i);
            if (item->text(0) == name) return item;
        }
        return nullptr;
    };
    auto* sources = category(QStringLiteral("Sources"));
    auto* scripts = category(QStringLiteral("Scripts"));
    QVERIFY(sources && scripts);
    QCOMPARE(sources->childCount(), 2);
    QCOMPARE(scripts->childCount(), 1);
    QCOMPARE(sources->checkState(0), Qt::PartiallyChecked);

    auto treeItem = [](QTreeWidgetItem* parent, const QString& langId) -> QTreeWidgetItem* {
        for (int i = 0; i < parent->childCount(); ++i) {
            auto* item = parent->child(i);
            if (item->data(0, Qt::UserRole).toString() == langId) return item;
        }
        return nullptr;
    };
    QVERIFY(treeItem(sources, QStringLiteral("beta"))->checkState(0) == Qt::Unchecked);
    sources->setCheckState(0, Qt::Unchecked);
    QVERIFY(treeItem(sources, QStringLiteral("alpha"))->checkState(0) == Qt::Unchecked);
    QVERIFY(treeItem(sources, QStringLiteral("beta"))->checkState(0) == Qt::Unchecked);

    treeItem(sources, QStringLiteral("beta"))->setCheckState(0, Qt::Checked);
    treeItem(scripts, QStringLiteral("gamma"))->setCheckState(0, Qt::Unchecked);
    viewCombo->setCurrentIndex(0);
    QVERIFY(tableItem(QStringLiteral("alpha"))->checkState() == Qt::Unchecked);
    QVERIFY(tableItem(QStringLiteral("beta"))->checkState() == Qt::Checked);
    QVERIFY(tableItem(QStringLiteral("gamma"))->checkState() == Qt::Unchecked);

    tableItem(QStringLiteral("alpha"))->setCheckState(Qt::Checked);
    viewCombo->setCurrentIndex(1);
    sources = category(QStringLiteral("Sources"));
    QVERIFY(sources);
    QVERIFY(treeItem(sources, QStringLiteral("alpha"))->checkState(0) == Qt::Checked);

    auto* buttons = dialog.findChild<QDialogButtonBox*>();
    QVERIFY(buttons);
    buttons->button(QDialogButtonBox::Ok)->click();
    QCOMPARE(dialog.result(), QDialog::Accepted);

    const auto rules = config.fileTypeRules();
    QCOMPARE(rules.size(), 3);
    for (const auto& rule : rules) {
        if (rule.langId == QStringLiteral("alpha")) QVERIFY(rule.enabled);
        if (rule.langId == QStringLiteral("beta")) QVERIFY(rule.enabled);
        if (rule.langId == QStringLiteral("gamma")) QVERIFY(!rule.enabled);
    }
    QCOMPARE(config.ruleForLanguage(QStringLiteral("alpha")).category, QStringLiteral("Sources"));
    QCOMPARE(config.ruleForLanguage(QStringLiteral("gamma")).category, QStringLiteral("Scripts"));

    QVERIFY(config.fileTypeTreeViewEnabled());
    config.loadConfig();
    QVERIFY(config.ruleForLanguage(QStringLiteral("alpha")).enabled);
    QVERIFY(config.ruleForLanguage(QStringLiteral("beta")).enabled);
    QVERIFY(!config.ruleForLanguage(QStringLiteral("gamma")).enabled);
    QVERIFY(config.fileTypeTreeViewEnabled());

    viewCombo->setCurrentIndex(0);
    buttons->button(QDialogButtonBox::Ok)->click();
    QVERIFY(!config.fileTypeTreeViewEnabled());
    config.loadConfig();
    QVERIFY(!config.fileTypeTreeViewEnabled());

    EditorPreferencesDialog reopenedDialog(&downloader);
    auto* reopenedCombo = reopenedDialog.findChild<QComboBox*>(QStringLiteral("fileTypeViewCombo"));
    auto* reopenedStack = reopenedDialog.findChild<QStackedWidget*>(QStringLiteral("fileTypeViewStack"));
    auto* reopenedTable = reopenedDialog.findChild<QTableWidget*>(QStringLiteral("fileTypeTable"));
    QVERIFY(reopenedCombo && reopenedStack && reopenedTable);
    QCOMPARE(reopenedCombo->currentIndex(), 0);
    QCOMPARE(reopenedStack->currentWidget(), static_cast<QWidget*>(reopenedTable));
}

QTEST_MAIN(TestEditorPreferences)
#include "tst_editorpreferences.moc"
