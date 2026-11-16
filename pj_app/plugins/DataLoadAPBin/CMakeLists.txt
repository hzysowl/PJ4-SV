# Copyright 2026 Davide Faconti
# SPDX-License-Identifier: MPL-2.0

find_package(Qt6 REQUIRED COMPONENTS Core)

add_library(DataLoadAPBinPlugin SHARED
    apbin_dialog.ui
    apm_bin_log.cpp
    apm_bin_log.h
    apm_markers.cpp
    apm_markers.h
    apm_bin_source.cpp
    apm_bin_source.h
    apm_parameter_metadata.cpp
    apm_parameter_metadata.h
    apm_semantic_resolver.cpp
    apm_semantic_resolver.h
    logformat.h
)

target_compile_features(DataLoadAPBinPlugin PRIVATE cxx_std_20)
target_link_libraries(DataLoadAPBinPlugin PRIVATE
    plotjuggler_sdk::plugin_sdk
    plotjuggler_sdk::base
    Qt6::Core
)

# This DSO uses only the header-only SDK surface, so it must also compile in
# Debug/Release even though the host's Conan graph was resolved for
# RelWithDebInfo. The imported target's include directories are config-gated;
# the package's direct include trees are not.
if(DEFINED plotjuggler_sdk_INCLUDE_DIRS_RELWITHDEBINFO)
    target_include_directories(DataLoadAPBinPlugin PRIVATE ${plotjuggler_sdk_INCLUDE_DIRS_RELWITHDEBINFO})
endif()
if(DEFINED nlohmann_json_INCLUDE_DIRS_RELWITHDEBINFO)
    target_include_directories(DataLoadAPBinPlugin PRIVATE ${nlohmann_json_INCLUDE_DIRS_RELWITHDEBINFO})
endif()

if(DEFINED PJ_WARNING_FLAGS)
    target_compile_options(DataLoadAPBinPlugin PRIVATE ${PJ_WARNING_FLAGS})
endif()

qt_add_resources(DataLoadAPBinPlugin "apbin_resources"
    PREFIX "/DataLoadAPBin"
    FILES
        ParameterMetadata/Copter.xml
        ParameterMetadata/Plane.xml
        LogMessageDescriptions/Copter.xml
        LogMessageDescriptions/Plane.xml
)

pj_embed_file(DataLoadAPBinPlugin
    FILE "${CMAKE_CURRENT_SOURCE_DIR}/apbin_dialog.ui"
    HEADER "${CMAKE_CURRENT_BINARY_DIR}/apbin_dialog_ui.hpp"
    VAR_NAME kApmBinDialogUi
)

pj_configure_plugin(DataLoadAPBinPlugin
    FAMILIES data_source dialog
    MANIFEST_FILE manifest.json
    MANIFEST_HEADER plugin_manifest.hpp
    MANIFEST_VAR kPluginManifest
)

set_target_properties(DataLoadAPBinPlugin PROPERTIES
    OUTPUT_NAME data_load_apbin
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pj4_plugins/$<CONFIG>"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pj4_plugins/$<CONFIG>"
)

install(TARGETS DataLoadAPBinPlugin
    RUNTIME DESTINATION lib/plotjuggler/plugins
    LIBRARY DESTINATION lib/plotjuggler/plugins
)

if(PJ_BUILD_TESTS)
    add_executable(apm_bin_log_test
        tests/apm_bin_log_test.cpp
        apm_bin_log.cpp
        apm_bin_log.h
        apm_markers.cpp
        apm_markers.h
        apm_parameter_metadata.cpp
        apm_parameter_metadata.h
        apm_semantic_resolver.cpp
        apm_semantic_resolver.h
        logformat.h
    )
    target_compile_features(apm_bin_log_test PRIVATE cxx_std_20)
    target_include_directories(apm_bin_log_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(apm_bin_log_test PRIVATE
        plotjuggler_sdk::base
        Qt6::Core
        GTest::gtest_main
    )
    qt_add_resources(apm_bin_log_test "apbin_test_resources"
        PREFIX "/DataLoadAPBin"
        FILES
            ParameterMetadata/Copter.xml
            ParameterMetadata/Plane.xml
            LogMessageDescriptions/Copter.xml
            LogMessageDescriptions/Plane.xml
    )
    if(DEFINED PJ_WARNING_FLAGS)
        target_compile_options(apm_bin_log_test PRIVATE ${PJ_WARNING_FLAGS})
    endif()
    add_test(NAME DataLoadAPBinParserTest COMMAND apm_bin_log_test)
endif()
