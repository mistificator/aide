function(aide_add_qt_test target)
    add_executable(${target} ${ARGN})
    target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(${target} PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME ${target} COMMAND ${target})
    set_tests_properties(${target} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;NO_PROXY=localhost,127.0.0.1,::1;no_proxy=localhost,127.0.0.1,::1"
    )
    if(WIN32)
        set_property(TEST ${target} APPEND PROPERTY ENVIRONMENT
            "PATH=$<TARGET_FILE_DIR:Qt6::Core>\\;$ENV{PATH}"
        )
    endif()
endfunction()

set(AIDE_CONFIG_TEST_SOURCES
    "${CMAKE_SOURCE_DIR}/src/core/ConfigManager.cpp"
    "${CMAKE_SOURCE_DIR}/src/syntax/LexicalHighlighter.cpp"
    "${CMAKE_SOURCE_DIR}/src/syntax/ColorScheme.cpp"
)

set(AIDE_FAKE_SERVER_SOURCES
    fakellmserver.cpp
    fakellmserver.h
)

add_library(aide_test_support STATIC
    ${CMAKE_SOURCE_DIR}/src/core/ConfigManager.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ModelPresets.cpp
    ${CMAKE_SOURCE_DIR}/src/core/AgentInstructions.cpp
    ${CMAKE_SOURCE_DIR}/src/core/SkillRegistry.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ProjectManager.cpp
    ${CMAKE_SOURCE_DIR}/src/syntax/ColorScheme.cpp
    ${CMAKE_SOURCE_DIR}/src/syntax/LexicalHighlighter.cpp
    ${CMAKE_SOURCE_DIR}/src/syntax/ThemeAndSyntaxDownloader.cpp
    ${CMAKE_SOURCE_DIR}/src/editor/SafeTextEdit.cpp
    ${CMAKE_SOURCE_DIR}/src/editor/CodeEditor.cpp
    ${CMAKE_SOURCE_DIR}/src/editor/EditorTabWidget.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/SkillSelectionComboBox.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/MarkdownRenderer.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/ProjectPromptResultDialog.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/PromptEnhancer.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/DiffViewerDialog.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/AgentTaskWizard.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/RecursiveSummaryDialog.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/AiProvider.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/ContextBroker.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/AiTaskQueue.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/SummaryChunker.cpp
    ${CMAKE_SOURCE_DIR}/src/ai/SummaryWorker.cpp
    ${CMAKE_SOURCE_DIR}/src/agent/WorkspaceTools.cpp
    ${CMAKE_SOURCE_DIR}/src/agent/AgentTaskTemplates.cpp
    ${CMAKE_SOURCE_DIR}/src/agent/AgentContextBuilder.cpp
    ${CMAKE_SOURCE_DIR}/src/agent/AgentSession.cpp
    ${CMAKE_SOURCE_DIR}/src/agent/AgentSessionStorage.cpp
    ${CMAKE_SOURCE_DIR}/src/agent/WorkspaceSearch.cpp
    ${CMAKE_SOURCE_DIR}/src/agent/WebSearchTool.cpp
    ${CMAKE_SOURCE_DIR}/src/web/WebSearchManager.cpp
    ${CMAKE_SOURCE_DIR}/src/web/WebPageFetcher.cpp
    ${CMAKE_SOURCE_DIR}/src/web/WebContextBuilder.cpp
    ${CMAKE_SOURCE_DIR}/src/web/WebPromptCoordinator.cpp
    ${CMAKE_SOURCE_DIR}/src/web/providers/SearXngProvider.cpp
    ${CMAKE_SOURCE_DIR}/src/web/providers/BraveSearchProvider.cpp
    ${CMAKE_SOURCE_DIR}/src/web/providers/TavilyProvider.cpp
)
target_include_directories(aide_test_support PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(aide_test_support PUBLIC Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Svg Qt6::SvgWidgets)
if(WIN32)
    target_link_libraries(aide_test_support PUBLIC Advapi32)
endif()

aide_add_qt_test(tst_contextbroker
    tst_contextbroker.cpp
    "${CMAKE_SOURCE_DIR}/src/ai/ContextBroker.cpp"
)

aide_add_qt_test(tst_modelpresets
    tst_modelpresets.cpp
    "${CMAKE_SOURCE_DIR}/src/core/ModelPresets.cpp"
)

aide_add_qt_test(tst_tasktemplates
    tst_tasktemplates.cpp
    "${CMAKE_SOURCE_DIR}/src/agent/AgentTaskTemplates.cpp"
    ${AIDE_CONFIG_TEST_SOURCES}
)
target_link_libraries(tst_tasktemplates PRIVATE Qt6::Gui Qt6::Widgets)

aide_add_qt_test(tst_summarychunker
    tst_summarychunker.cpp
    "${CMAKE_SOURCE_DIR}/src/ai/SummaryChunker.cpp"
    "${CMAKE_SOURCE_DIR}/src/ai/ContextBroker.cpp"
)

aide_add_qt_test(tst_agentcontext
    tst_agentcontext.cpp
    "${CMAKE_SOURCE_DIR}/src/agent/AgentContextBuilder.cpp"
    "${CMAKE_SOURCE_DIR}/src/ai/ContextBroker.cpp"
)

aide_add_qt_test(tst_gitrepository
    tst_gitrepository.cpp
    "${CMAKE_SOURCE_DIR}/src/core/GitRepository.cpp"
)

aide_add_qt_test(tst_configmanager
    tst_configmanager.cpp
    ${AIDE_CONFIG_TEST_SOURCES}
)
target_link_libraries(tst_configmanager PRIVATE Qt6::Gui Qt6::Widgets)

aide_add_qt_test(tst_projectmanager
    tst_projectmanager.cpp
    ${AIDE_CONFIG_TEST_SOURCES}
    "${CMAKE_SOURCE_DIR}/src/core/ProjectManager.cpp"
    "${CMAKE_SOURCE_DIR}/src/core/AgentInstructions.cpp"
)
target_link_libraries(tst_projectmanager PRIVATE Qt6::Gui Qt6::Widgets)

aide_add_qt_test(tst_instructions_skills
    tst_instructions_skills.cpp
    ${AIDE_CONFIG_TEST_SOURCES}
    "${CMAKE_SOURCE_DIR}/src/core/AgentInstructions.cpp"
    "${CMAKE_SOURCE_DIR}/src/core/SkillRegistry.cpp"
)
target_link_libraries(tst_instructions_skills PRIVATE Qt6::Gui Qt6::Widgets)

aide_add_qt_test(tst_systemproxy
    tst_systemproxy.cpp
    "${CMAKE_SOURCE_DIR}/src/core/SystemProxyManager.cpp"
)
target_link_libraries(tst_systemproxy PRIVATE Qt6::Network)

aide_add_qt_test(tst_aiprovider
    tst_aiprovider.cpp
    ${AIDE_CONFIG_TEST_SOURCES}
    ${AIDE_FAKE_SERVER_SOURCES}
    "${CMAKE_SOURCE_DIR}/src/core/ModelPresets.cpp"
    "${CMAKE_SOURCE_DIR}/src/ai/AiProvider.cpp"
)
target_link_libraries(tst_aiprovider PRIVATE Qt6::Gui Qt6::Widgets Qt6::Network)

aide_add_qt_test(tst_aitaskqueue
    tst_aitaskqueue.cpp
    ${AIDE_FAKE_SERVER_SOURCES}
    "${CMAKE_SOURCE_DIR}/src/ui/AiTaskQueueDock.cpp"
)
target_link_libraries(tst_aitaskqueue PRIVATE aide_test_support)

aide_add_qt_test(tst_summaryworker
    tst_summaryworker.cpp
    ${AIDE_FAKE_SERVER_SOURCES}
)
target_link_libraries(tst_summaryworker PRIVATE aide_test_support)

aide_add_qt_test(tst_workspacetools
    tst_workspacetools.cpp
)
target_link_libraries(tst_workspacetools PRIVATE aide_test_support)

aide_add_qt_test(tst_agentsession
    tst_agentsession.cpp
    ${AIDE_FAKE_SERVER_SOURCES}
)
target_link_libraries(tst_agentsession PRIVATE aide_test_support)

aide_add_qt_test(tst_websearch
    tst_websearch.cpp
    ${AIDE_FAKE_SERVER_SOURCES}
)
target_link_libraries(tst_websearch PRIVATE aide_test_support)

aide_add_qt_test(tst_codeeditor
    tst_codeeditor.cpp
)
target_link_libraries(tst_codeeditor PRIVATE aide_test_support)

aide_add_qt_test(tst_editortabs
    tst_editortabs.cpp
)
target_link_libraries(tst_editortabs PRIVATE aide_test_support)

aide_add_qt_test(tst_syntax
    tst_syntax.cpp
    ${AIDE_FAKE_SERVER_SOURCES}
)
target_link_libraries(tst_syntax PRIVATE aide_test_support)

aide_add_qt_test(tst_editorpreferences
    tst_editorpreferences.cpp
    "${CMAKE_SOURCE_DIR}/src/ui/EditorPreferencesDialog.cpp"
)
target_link_libraries(tst_editorpreferences PRIVATE aide_test_support)

aide_add_qt_test(tst_uihelpers
    tst_uihelpers.cpp
    "${CMAKE_SOURCE_DIR}/src/ui/FindReplaceDialog.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/AppIcon.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/AgentDock.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/AiPreferencesDialog.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/WebSearchSettingsWidget.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/AgentSessionBrowserDialog.cpp"
    "${CMAKE_SOURCE_DIR}/src/ui/PromptHistoryDock.cpp"
)
target_link_libraries(tst_uihelpers PRIVATE aide_test_support)
