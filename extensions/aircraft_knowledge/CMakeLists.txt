# Copyright 2026
# SPDX-License-Identifier: MPL-2.0

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets)

add_library(aircraft_knowledge_core STATIC
    src/analysis_record.cpp
    src/analysis_record.h
    src/analysis_runner.cpp
    src/analysis_runner.h
    src/project_store.cpp
    src/project_store.h
)
set_target_properties(aircraft_knowledge_core PROPERTIES AUTOMOC ON)
target_compile_features(aircraft_knowledge_core PUBLIC cxx_std_20)
target_include_directories(aircraft_knowledge_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)
target_link_libraries(aircraft_knowledge_core PUBLIC Qt6::Core)
if(DEFINED PJ_WARNING_FLAGS)
    target_compile_options(aircraft_knowledge_core PRIVATE ${PJ_WARNING_FLAGS})
endif()

add_library(AircraftKnowledgePlugin SHARED
    src/aircraft_knowledge_plugin.cpp
    src/aircraft_knowledge_widget.cpp
    src/aircraft_knowledge_widget.h
    src/aircraft_knowledge_widget.ui
    src/issue_dialog.cpp
    src/issue_dialog.h
    src/issue_dialog.ui
    src/log_dialog.cpp
    src/log_dialog.h
    src/log_dialog.ui
    resources/resources.qrc
)
target_compile_features(AircraftKnowledgePlugin PRIVATE cxx_std_20)
set_target_properties(AircraftKnowledgePlugin PROPERTIES
    AUTOMOC ON
    AUTORCC ON
    AUTOUIC ON
    AUTOUIC_SEARCH_PATHS "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(AircraftKnowledgePlugin PRIVATE
    aircraft_knowledge_core
    plotjuggler_sdk::plugin_sdk
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
)

# The imported SDK include dirs are config-gated. The package's direct include
# tree is not, so this also allows Release/Debug builds from the same pinned SDK.
if(DEFINED plotjuggler_sdk_INCLUDE_DIRS_RELWITHDEBINFO)
    target_include_directories(AircraftKnowledgePlugin PRIVATE
        ${plotjuggler_sdk_INCLUDE_DIRS_RELWITHDEBINFO})
endif()
if(DEFINED PJ_WARNING_FLAGS)
    target_compile_options(AircraftKnowledgePlugin PRIVATE ${PJ_WARNING_FLAGS})
endif()

pj_configure_plugin(AircraftKnowledgePlugin
    FAMILIES widget
    MANIFEST_FILE manifest.json
    MANIFEST_HEADER plugin_manifest.hpp
    MANIFEST_VAR kAircraftKnowledgeManifest
)

set_target_properties(AircraftKnowledgePlugin PROPERTIES
    OUTPUT_NAME aircraft_knowledge
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pj4_plugins/$<CONFIG>"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pj4_plugins/$<CONFIG>"
)

install(TARGETS AircraftKnowledgePlugin
    RUNTIME DESTINATION lib/plotjuggler/plugins
    LIBRARY DESTINATION lib/plotjuggler/plugins
)

if(PJ_BUILD_TESTS)
    add_executable(aircraft_knowledge_project_store_test
        tests/project_store_test.cpp
        src/project_store.cpp
        src/project_store.h
    )
    target_compile_features(aircraft_knowledge_project_store_test PRIVATE cxx_std_20)
    target_include_directories(aircraft_knowledge_project_store_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(aircraft_knowledge_project_store_test PRIVATE
        Qt6::Core
        GTest::gtest_main
    )
    if(DEFINED PJ_WARNING_FLAGS)
        target_compile_options(aircraft_knowledge_project_store_test PRIVATE ${PJ_WARNING_FLAGS})
    endif()
    add_test(NAME AircraftKnowledgeProjectStoreTest
        COMMAND aircraft_knowledge_project_store_test)

    pj_add_test_runner(aircraft_knowledge_analysis_runner_tests
        MAIN core
        WARNINGS
        SOURCES
            tests/analysis_runner_test.cpp
            tests/analysis_record_test.cpp
            resources/resources.qrc
        LIBS
            aircraft_knowledge_core
    )
    set_target_properties(aircraft_knowledge_analysis_runner_tests PROPERTIES AUTORCC ON)

    pj_add_test_runner(aircraft_knowledge_widget_tests
        MAIN gui
        WARNINGS
        SOURCES
            tests/aircraft_knowledge_widget_test.cpp
            src/aircraft_knowledge_widget.cpp
            src/aircraft_knowledge_widget.h
            src/aircraft_knowledge_widget.ui
            src/issue_dialog.cpp
            src/issue_dialog.h
            src/issue_dialog.ui
            src/log_dialog.cpp
            src/log_dialog.h
            src/log_dialog.ui
            resources/resources.qrc
        LIBS
            aircraft_knowledge_core
            Qt6::Widgets
        PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    )
    target_include_directories(aircraft_knowledge_widget_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    set_target_properties(aircraft_knowledge_widget_tests PROPERTIES
        AUTOMOC ON
        AUTORCC ON
        AUTOUIC ON
        AUTOUIC_SEARCH_PATHS "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
endif()
