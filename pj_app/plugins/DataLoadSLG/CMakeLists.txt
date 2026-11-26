# SPDX-License-Identifier: MPL-2.0

find_package(Qt6 REQUIRED COMPONENTS Core)
add_library(DataLoadSLGPlugin SHARED slg_source.cpp)
target_compile_features(DataLoadSLGPlugin PRIVATE cxx_std_20)
target_link_libraries(DataLoadSLGPlugin PRIVATE plotjuggler_sdk::plugin_sdk plotjuggler_sdk::base Qt6::Core)
target_include_directories(DataLoadSLGPlugin PRIVATE
    ${plotjuggler_sdk_INCLUDE_DIRS_RELWITHDEBINFO})
if(DEFINED PJ_WARNING_FLAGS)
    target_compile_options(DataLoadSLGPlugin PRIVATE ${PJ_WARNING_FLAGS})
endif()

pj_configure_plugin(DataLoadSLGPlugin
    FAMILIES data_source
    MANIFEST_FILE manifest.json
    MANIFEST_HEADER slg_plugin_manifest.hpp
    MANIFEST_VAR kSlgManifest
)
set_target_properties(DataLoadSLGPlugin PROPERTIES
    OUTPUT_NAME data_load_slg
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pj4_plugins/$<CONFIG>"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pj4_plugins/$<CONFIG>"
)
# Kept out of the app installer: package and install through Marketplace.
