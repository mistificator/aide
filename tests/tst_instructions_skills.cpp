#include <QtTest>
#include <QTemporaryDir>
#include "core/AgentInstructions.h"
#include "core/ConfigManager.h"
#include "core/SkillRegistry.h"
#include "testutils.h"

class TestInstructionsSkills : public QObject {
    Q_OBJECT
private slots:
    void initTestCase();
    void instructionHierarchyAndExternalTargets();
    void skillDiscoveryOverrideAndValidation();
    void selectedSkillContext();
private:
    QTemporaryDir m_home;
    static void writeSkill(const QString& root, const QString& name, const QByteArray& contents);
};

void TestInstructionsSkills::writeSkill(const QString& root, const QString& name, const QByteArray& contents) {
    QVERIFY(TestUtils::writeFile(QDir(root).filePath(name + "/SKILL.md"), contents));
}

void TestInstructionsSkills::initTestCase() {
    QVERIFY(m_home.isValid());
    TestUtils::setIsolatedHome(m_home.path());
    QVERIFY(ConfigManager::instance().initializeStorage());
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
    const QString userRoot = ConfigManager::instance().configDirPath() + "/skills";
    writeSkill(userRoot, QStringLiteral("shared"),
               "---\nname: shared\ndescription: User version\n---\nUser instructions\n");
    writeSkill(userRoot, QStringLiteral("user-only"),
               "---\nname: \"user-only\"\ndescription: 'User only'\n---\nOnly user\n");
    writeSkill(userRoot, QStringLiteral("bad-name"),
               "---\nname: another\ndescription: Invalid\n---\nInvalid\n");
    writeSkill(userRoot, QStringLiteral("no-frontmatter"), "name: invalid\n");
    writeSkill(userRoot, QStringLiteral("empty-body"), "---\nname: empty-body\ndescription: Empty\n---\n");

    const QString projectRoot = project.filePath(".agents/skills");
    writeSkill(projectRoot, QStringLiteral("shared"),
               "---\nname: shared\ndescription: Project version\n---\nProject instructions\n");
    writeSkill(projectRoot, QStringLiteral("project-only"),
               "---\nname: project-only\ndescription: Project only\n---\nProject feature\n");

    SkillRegistry registry;
    QSignalSpy changed(&registry, &SkillRegistry::skillsChanged);
    registry.setProjectRootPath(project.path());
    QCOMPARE(registry.skills().size(), 3);
    QCOMPARE(changed.size(), 1);
    const SkillDefinition shared = *std::find_if(registry.skills().cbegin(), registry.skills().cend(),
                                                  [](const SkillDefinition& skill) {
                                                      return skill.name == QStringLiteral("shared");
                                                  });
    QCOMPARE(shared.scope, SkillScope::Project);
    QCOMPARE(shared.description, QStringLiteral("Project version"));
    QVERIFY(QFileInfo(shared.filePath).absoluteFilePath().startsWith(QDir::cleanPath(project.path()),
                                                                     Qt::CaseInsensitive));
    registry.setProjectRootPath({});
    QCOMPARE(registry.skills().size(), 2);
    for (const SkillDefinition& skill : registry.skills()) QCOMPARE(skill.scope, SkillScope::User);
}

void TestInstructionsSkills::selectedSkillContext() {
    const QString userRoot = ConfigManager::instance().configDirPath() + "/skills";
    writeSkill(userRoot, QStringLiteral("alpha"),
               "---\nname: alpha\ndescription: First skill\n---\nAlpha instructions\n");
    writeSkill(userRoot, QStringLiteral("beta"),
               "---\nname: beta\ndescription: Second skill\n---\nBeta instructions\n");
    SkillRegistry registry;
    const QString context = registry.buildContext({QStringLiteral("beta"), QStringLiteral("unknown"),
                                                   QStringLiteral("alpha")});
    QVERIFY(context.indexOf(QStringLiteral("Beta instructions")) < context.indexOf(QStringLiteral("Alpha instructions")));
    QVERIFY(context.contains(QStringLiteral("ACTIVE USER SKILL: beta")));
    QVERIFY(!context.contains(QStringLiteral("unknown")));
    QVERIFY(registry.buildContext({}).isEmpty());
    QVERIFY(registry.buildContext({QStringLiteral("unknown")}).isEmpty());
}

QTEST_GUILESS_MAIN(TestInstructionsSkills)
#include "tst_instructions_skills.moc"
