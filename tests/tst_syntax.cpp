#include <QtTest>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QTextLayout>
#include "core/ConfigManager.h"
#include "syntax/ColorScheme.h"
#include "syntax/LexicalHighlighter.h"
#include "syntax/ThemeAndSyntaxDownloader.h"
#include "fakellmserver.h"
#include "testutils.h"

class TestSyntax : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void colorSchemeLoadingAndFallback();
    void syntaxMetadataAndLanguageRules();
    void lexicalFormattingAndMultilineComments();
    void disabledSyntaxDoesNotHighlight();
    void downloadsSyntaxAndRegistersMetadata();

private:
    QTemporaryDir m_home;
};

void TestSyntax::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    qputenv("NO_PROXY", "127.0.0.1,localhost,::1");
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestSyntax::colorSchemeLoadingAndFallback() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath("custom.json");
    const QJsonObject json{
        {QStringLiteral("name"), QStringLiteral("custom")},
        {QStringLiteral("editor"), QJsonObject{{QStringLiteral("background"), QStringLiteral("#010203")},
                                              {QStringLiteral("foreground"), QStringLiteral("#a0b0c0")},
                                              {QStringLiteral("selection"), QStringLiteral("#112233")}}},
        {QStringLiteral("tokens"), QJsonObject{
            {QStringLiteral("keyword"), QJsonObject{{QStringLiteral("color"), QStringLiteral("#ff0000")},
                                                    {QStringLiteral("bold"), true}}},
            {QStringLiteral("comment"), QJsonObject{{QStringLiteral("color"), QStringLiteral("#00ff00")},
                                                    {QStringLiteral("italic"), true}}}
        }}
    };
    QVERIFY(TestUtils::writeFile(path, QJsonDocument(json).toJson()));
    const ColorScheme loaded = ColorScheme::loadFromFile(path);
    QCOMPARE(loaded.name, QStringLiteral("custom"));
    QCOMPARE(loaded.editorBg, QColor("#010203"));
    QCOMPARE(loaded.editorFg, QColor("#a0b0c0"));
    QCOMPARE(loaded.selectionBg, QColor("#112233"));
    QCOMPARE(loaded.formats.value(TokenRole::Keyword).foreground().color(), QColor("#ff0000"));
    QVERIFY(loaded.formats.value(TokenRole::Keyword).fontWeight() == QFont::Bold);
    QVERIFY(loaded.formats.value(TokenRole::Comment).fontItalic());
    const ColorScheme missing = ColorScheme::loadFromFile(temp.filePath("missing.json"));
    QCOMPARE(missing.name, QStringLiteral("dracula"));
    QCOMPARE(missing.editorBg, ColorScheme::defaultDracula().editorBg);
    QVERIFY(!ColorScheme::isDarkTheme(QStringLiteral("my-light-theme")));
    QVERIFY(ColorScheme::isDarkTheme(QStringLiteral("missing-dark-theme")));
}

void TestSyntax::syntaxMetadataAndLanguageRules() {
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString xmlPath = temp.filePath("demo.xml");
    QVERIFY(TestUtils::writeFile(xmlPath,
        R"(<?xml version="1.0"?><language name="Demo Language" section="Test" extensions="*.demo;*.foo;Makefile;CMakeLists.txt;*.bad*"><highlighting/></language>)"));
    const KdeSyntaxMetadata metadata = LexicalHighlighter::inspectSyntaxXml(xmlPath);
    QVERIFY(metadata.valid);
    QCOMPARE(metadata.name, QStringLiteral("Demo Language"));
    QCOMPARE(metadata.section, QStringLiteral("Test"));
    QVERIFY(metadata.extensions.contains(QStringLiteral("demo")));
    QVERIFY(metadata.extensions.contains(QStringLiteral("foo")));
    QVERIFY(metadata.extensions.contains(QStringLiteral("makefile")));
    QVERIFY(metadata.extensions.contains(QStringLiteral("txt")));
    QVERIFY(!metadata.extensions.contains(QStringLiteral("bad*")));
    QVERIFY(!LexicalHighlighter::inspectSyntaxXml(temp.filePath("missing.xml")).valid);

    QTextDocument document;
    LexicalHighlighter highlighter(&document);
    highlighter.setLanguage(QStringLiteral(" PYTHON "));
    QCOMPARE(highlighter.language(), QStringLiteral("python"));
    highlighter.setLanguageByFilePath(QStringLiteral("main.cpp"));
    QCOMPARE(highlighter.language(), QStringLiteral("cpp"));
    highlighter.setLanguage({});
    QCOMPARE(highlighter.language(), QStringLiteral("cpp"));
    const ColorScheme scheme = ColorScheme::defaultDracula();
    highlighter.setColorScheme(scheme);
    QCOMPARE(highlighter.colorScheme().name, scheme.name);
}

void TestSyntax::lexicalFormattingAndMultilineComments() {
    QTextDocument document;
    LexicalHighlighter highlighter(&document);
    highlighter.setColorScheme(ColorScheme::defaultDracula());
    highlighter.setLanguage(QStringLiteral("cpp"));
    document.setPlainText(QStringLiteral("int value = 42; // answer\n/* start\ninside\nend */ int after = 1;"));
    highlighter.rehighlight();
    const QList<QTextLayout::FormatRange> formats = document.firstBlock().layout()->formats();
    QVERIFY(!formats.isEmpty());
    const QColor typeColor = ColorScheme::defaultDracula().formats.value(TokenRole::DataType).foreground().color();
    QVERIFY(std::any_of(formats.cbegin(), formats.cend(), [&](const QTextLayout::FormatRange& range) {
        return range.start == 0 && range.length == 3 && range.format.foreground().color() == typeColor;
    }));
    QTextBlock block = document.firstBlock();
    while (block.isValid() && !block.text().contains(QStringLiteral("inside"))) block = block.next();
    QVERIFY(block.isValid());
    QCOMPARE(block.userState(), 1);

    QTextDocument python;
    LexicalHighlighter pythonHighlighter(&python);
    pythonHighlighter.setColorScheme(ColorScheme::defaultDracula());
    pythonHighlighter.setLanguage(QStringLiteral("python"));
    python.setPlainText(QStringLiteral("def test():\n    return 1 # comment\n"));
    pythonHighlighter.rehighlight();
    QVERIFY(python.firstBlock().next().userState() != 1);
}

void TestSyntax::disabledSyntaxDoesNotHighlight() {
    ConfigManager& config = ConfigManager::instance();
    config.setFileTypeRules({{QStringLiteral("disabled"), QStringLiteral("Disabled"),
                              QStringLiteral("disabled.xml"), {QStringLiteral("disabled")},
                              QStringLiteral("Other"), false}});
    QTextDocument document;
    LexicalHighlighter highlighter(&document);
    highlighter.setLanguage(QStringLiteral("disabled"));
    document.setPlainText(QStringLiteral("int value = 42; // no highlighting"));
    highlighter.rehighlight();
    QVERIFY(document.firstBlock().layout()->formats().isEmpty());
    config.setFileTypeRules({});
}

void TestSyntax::downloadsSyntaxAndRegistersMetadata() {
    FakeLlmServer server;
    QVERIFY(server.start());
    ConfigManager& config = ConfigManager::instance();
    config.setSyntaxBaseUrl(server.baseUrl() + "/syntax");
    FakeHttpResponse valid;
    valid.contentType = "application/xml";
    valid.body = R"(<language name="Downloaded Demo" section="Tests" extensions="*.demo"><highlighting><list name="keywords"><item>demo</item></list></highlighting></language>)";
    server.enqueueResponse(valid);
    FakeHttpResponse missing;
    missing.status = 404;
    missing.body = "missing";
    server.enqueueResponse(missing);
    ThemeAndSyntaxDownloader downloader;
    QSignalSpy progress(&downloader, &ThemeAndSyntaxDownloader::downloadProgress);
    QSignalSpy finished(&downloader, &ThemeAndSyntaxDownloader::allDownloadsFinished);
    downloader.downloadSpecificSyntaxFiles({QStringLiteral("demo.xml"), QStringLiteral("missing.xml")});
    QVERIFY(finished.wait(10000));
    QCOMPARE(progress.size(), 2);
    QCOMPARE(server.requestCount(QStringLiteral("/syntax/demo.xml")), 1);
    QCOMPARE(server.requestCount(QStringLiteral("/syntax/missing.xml")), 1);
    const QString local = config.syntaxDirPath() + "/demo.xml";
    QCOMPARE(TestUtils::readFile(local), valid.body);
    QVERIFY(config.hasFileTypeRule(QStringLiteral("demo")));
    QCOMPARE(config.ruleForLanguage(QStringLiteral("demo")).displayName, QStringLiteral("Downloaded Demo"));
    QCOMPARE(config.ruleForLanguage(QStringLiteral("demo")).category, QStringLiteral("Tests"));
    QVERIFY(config.ruleForLanguage(QStringLiteral("demo")).enabled);
    QVERIFY(config.ruleForLanguage(QStringLiteral("demo")).extensions.contains(QStringLiteral("demo")));
    QVERIFY(!QFileInfo::exists(config.syntaxDirPath() + "/missing.xml"));

    QSignalSpy skipped(&downloader, &ThemeAndSyntaxDownloader::allDownloadsFinished);
    downloader.downloadSpecificSyntaxFiles({QStringLiteral("demo.xml")}, false);
    QCOMPARE(skipped.size(), 1);
    QCOMPARE(server.requestCount(), 2);
}

QTEST_MAIN(TestSyntax)
#include "tst_syntax.moc"
