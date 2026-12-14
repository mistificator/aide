#include <QtTest>
#include <QDir>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include "core/AgentInstructions.h"
#include "core/ConfigManager.h"
#include "core/SkillRegistry.h"
#include "testutils.h"

class TestInstructionsSkills : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void cleanup();
    void instructionHierarchyAndExternalTargets();
    void skillDiscoveryOverrideAndValidation();
    void selectedSkillContextAndMissingWarnings();
private:
    QTemporaryDir m_home;
    static void writeSkill(const QString& root, const QString& name, const QByteArray& contents);
    static void removeTestSkillsInDir(const QString& root);
};

void TestInstructionsSkills::writeSkill(const QString& root, const QString& name, const QByteArray& contents) {
    QVERIFY(TestUtils::writeFile(QDir(root).filePath(name + QStringLiteral("/SKILL.md")), contents));
}

void TestInstructionsSkills::removeTestSkillsInDir(const QString& root) {
    QDir dir(root);
    if (!dir.exists()) return;
    const QFileInfoList entries = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden);
    for (const QFileInfo& info : entries) {
        if (info.fileName().startsWith(QStringLiteral("test-"), Qt::CaseInsensitive)) {
            QDir(info.absoluteFilePath()).removeRecursively();
        }
    }
}

void TestInstructionsSkills::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
}

void TestInstructionsSkills::cleanup() {
    removeTestSkillsInDir(ConfigManager::instance().configDirPath() + QStringLiteral("/skills"));
}

void TestInstructionsSkills::instructionHierarchyAndExternalTargets() {
    QTemporaryDir project;
    QTemporaryDir outside;
    QVERIFY(project.isValid() && outside.isValid());
    QVERIFY(TestUtils::writeFile(AgentInstructions::globalFilePath(), "Global rules"));
    QVERIFY(TestUtils::writeFile(project.filePath("AGENTS.md"), "Root rules"));
    QVERIFY(TestUtils::writeFile(project.filePath("src/AGENTS.md"), "Source rules"));
    QVERIFY(TestUtils::writeFile(project.filePath("src/feature/AGENTS.md"), "Feature rules"));
    QVERIFY(TestUtils::writeFile(project.filePath("other/AGENTS.md"), "Other rules"));
    QVERIFY(TestUtils::writeFile(outside.filePath("AGENTS.md"), "Outside rules"));

    const QString root = AgentInstructions::buildContext(project.path());
    QVERIFY(root.contains(QStringLiteral("Global rules")));
    QVERIFY(root.contains(QStringLiteral("Root rules")));
    QVERIFY(!root.contains(QStringLiteral("Source rules")));
    const QString target = AgentInstructions::buildContext(project.path(), QStringLiteral("src/feature/main.cpp"));
    const int global = target.indexOf(QStringLiteral("Global rules"));
    const int rootIndex = target.indexOf(QStringLiteral("Root rules"));
    const int source = target.indexOf(QStringLiteral("Source rules"));
    const int feature = target.indexOf(QStringLiteral("Feature rules"));
    QVERIFY(global >= 0 && rootIndex > global && source > rootIndex && feature > source);
    QVERIFY(!target.contains(QStringLiteral("Other rules")));
    const QString external = AgentInstructions::buildContext(project.path(), outside.filePath("file.cpp"));
    QVERIFY(external.contains(QStringLiteral("Global rules")));
    QVERIFY(!external.contains(QStringLiteral("Root rules")));
    QVERIFY(!external.contains(QStringLiteral("Outside rules")));
    QVERIFY(AgentInstructions::buildContext({}, QStringLiteral("file.cpp")).contains(QStringLiteral("Global rules")));
}

void TestInstructionsSkills::skillDiscoveryOverrideAndValidation() {
    QTemporaryDir project;
    QVERIFY(project.isValid());
    const QString userRoot = ConfigManager::instance().configDirPath() + QStringLiteral("/skills");
    const QString projectRoot = project.filePath(QStringLiteral(".agents/skills"));

    // Объявляем очистку до SkillRegistry, чтобы watcher освободил папки до удаления
    const auto cleanupGuard = qScopeGuard([userRoot, projectRoot]() {
        removeTestSkillsInDir(userRoot);
        removeTestSkillsInDir(projectRoot);
    });

    const QString sharedName = QStringLiteral("test-shared-override-skill");
    const QString userOnlyName = QStringLiteral("test-user-only-guidelines-skill");
    const QString projectOnlyName = QStringLiteral("test-project-only-workflow-skill");

    writeSkill(userRoot, sharedName,
               "---\nname: test-shared-override-skill\ndescription: User version\n---\nUser instructions\n");
    writeSkill(userRoot, userOnlyName,
               "---\nname: \"test-user-only-guidelines-skill\"\ndescription: 'User only'\n---\nOnly user\n");
    writeSkill(userRoot, QStringLiteral("test-bad-name-mismatch-skill"),
               "---\nname: test-another-name-skill\ndescription: Invalid\n---\nInvalid\n");
    writeSkill(userRoot, QStringLiteral("test-no-frontmatter-invalid-skill"), "name: invalid\n");
    writeSkill(userRoot, QStringLiteral("test-empty-body-invalid-skill"),
               "---\nname: test-empty-body-invalid-skill\ndescription: Empty\n---\n");

    writeSkill(projectRoot, sharedName,
               "---\nname: test-shared-override-skill\ndescription: Project version\n---\nProject instructions\n");
    writeSkill(projectRoot, projectOnlyName,
               "---\nname: test-project-only-workflow-skill\ndescription: Project only\n---\nProject feature\n");

    SkillRegistry registry;
    QSignalSpy changed(&registry, &SkillRegistry::skillsChanged);
    registry.setProjectRootPath(project.path());
    QCOMPARE(registry.skills().size(), 3);
    QCOMPARE(changed.size(), 1);
    const auto sharedIt = std::find_if(registry.skills().cbegin(), registry.skills().cend(),
                                       [&sharedName](const SkillDefinition& skill) {
                                           return skill.name == sharedName;
                                       });
    QVERIFY(sharedIt != registry.skills().cend());
    QCOMPARE(sharedIt->scope, SkillScope::Project);
    QCOMPARE(sharedIt->description, QStringLiteral("Project version"));
    QVERIFY(QFileInfo(sharedIt->filePath).absoluteFilePath().startsWith(QDir::cleanPath(project.path()),
                                                                        Qt::CaseInsensitive));
    registry.setProjectRootPath({});
    QCOMPARE(registry.skills().size(), 2);
    for (const SkillDefinition& skill : registry.skills()) QCOMPARE(skill.scope, SkillScope::User);
}

void TestInstructionsSkills::selectedSkillContextAndMissingWarnings() {
    const QString userRoot = ConfigManager::instance().configDirPath() + QStringLiteral("/skills");
    const auto cleanupGuard = qScopeGuard([userRoot]() {
        removeTestSkillsInDir(userRoot);
    });

    const QString alphaName = QStringLiteral("test-alpha-formatting-skill");
    const QString betaName = QStringLiteral("test-beta-architecture-skill");
    const QString missingFirst = QStringLiteral("test-missing-first-skill");
    const QString missingSecond = QStringLiteral("test-missing-second-skill");

    writeSkill(userRoot, alphaName,
               "---\nname: test-alpha-formatting-skill\ndescription: First skill\n---\nAlpha instructions\n");
    writeSkill(userRoot, betaName,
               "---\nname: test-beta-architecture-skill\ndescription: Second skill\n---\nBeta instructions\n");

    SkillRegistry registry;
    const QString context = registry.buildContext({betaName, missingFirst, alphaName});
    QVERIFY(context.indexOf(QStringLiteral("Beta instructions")) < context.indexOf(QStringLiteral("Alpha instructions")));
    QVERIFY(context.contains(QStringLiteral("ACTIVE USER SKILL: ") + betaName));
    QVERIFY(!context.contains(missingFirst));
    QVERIFY(registry.buildContext({}).isEmpty());
    QVERIFY(registry.buildContext({missingFirst}).isEmpty());

    const QStringList missing = registry.missingSkillNames(
        {alphaName.toUpper(), missingFirst, betaName, missingFirst.toUpper(), missingSecond});
    QCOMPARE(missing, (QStringList{missingFirst, missingSecond}));

    const QString warning = SkillRegistry::formatMissingSkillsWarning(missing);
    QVERIFY(warning.contains(missingFirst));
    QVERIFY(warning.contains(missingSecond));
    QVERIFY(SkillRegistry::formatMissingSkillsWarning({}).isEmpty());
}

QTEST_GUILESS_MAIN(TestInstructionsSkills)
#include "tst_instructions_skills.moc"
