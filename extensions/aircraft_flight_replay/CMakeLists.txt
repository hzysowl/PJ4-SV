cmake_minimum_required(VERSION 3.25)
project(aircraft_flight_replay LANGUAGES CXX)
set(FLIGHT_URDF_INPUT ${CMAKE_CURRENT_SOURCE_DIR}/resources/aircraft_parts/aircraft.urdf)
set(FLIGHT_USER_ASSETS
  ${CMAKE_CURRENT_SOURCE_DIR}/resources/aircraft_parts/aircraft.urdf
  ${CMAKE_CURRENT_SOURCE_DIR}/resources/aircraft_parts/meshes/base_link.stl
)
if(NOT COMMAND pj_configure_plugin OR NOT TARGET plotjuggler_sdk::plugin_sdk)
  find_package(plotjuggler_sdk 1.2.0 EXACT CONFIG REQUIRED COMPONENTS plugin_sdk)
endif()
find_package(nlohmann_json CONFIG REQUIRED)
set(FLIGHT_NATIVE_URDF_HEADER ${CMAKE_CURRENT_BINARY_DIR}/generated/aircraft_urdf.hpp)
add_library(aircraft_flight_replay SHARED src/plugin.cpp src/replay.cpp src/geometry.cpp src/mapping_v2.cpp)
target_compile_features(aircraft_flight_replay PRIVATE cxx_std_20)
target_link_libraries(aircraft_flight_replay PRIVATE plotjuggler_sdk::plugin_sdk nlohmann_json::nlohmann_json)
target_include_directories(aircraft_flight_replay PRIVATE include)
set_target_properties(aircraft_flight_replay PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pj4_plugins/$<CONFIG>"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pj4_plugins/$<CONFIG>")
if(MSVC)
  target_compile_options(aircraft_flight_replay PRIVATE /utf-8 /EHsc)
endif()
pj_embed_file(aircraft_flight_replay FILE "${CMAKE_CURRENT_SOURCE_DIR}/replay.ui"
  HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/replay_ui.hpp" VAR_NAME kReplayUi)
pj_embed_file(aircraft_flight_replay FILE "${FLIGHT_URDF_INPUT}"
  HEADER "${FLIGHT_NATIVE_URDF_HEADER}" VAR_NAME kAircraftUrdf)
pj_embed_file(aircraft_flight_replay FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/aircraft_parts/parts.json"
  HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/aircraft_parts_json.hpp" VAR_NAME kAircraftPartsJson)
pj_embed_file(aircraft_flight_replay FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/aircraft_parts/meshes/base_link.stl"
  HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/aircraft_base_link_stl.hpp" VAR_NAME kAircraftBaseLinkStl)
pj_embed_file(aircraft_flight_replay FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/aircraft_parts/meshes/motor_1.stl"
  HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/aircraft_motor_stl.hpp" VAR_NAME kAircraftMotorStl)
pj_embed_file(aircraft_flight_replay FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/aircraft_parts/meshes/battery_1.stl"
  HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/aircraft_battery_stl.hpp" VAR_NAME kAircraftBatteryStl)
pj_embed_file(aircraft_flight_replay FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/aircraft_parts/meshes/elevator.stl"
  HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/aircraft_elevator_stl.hpp" VAR_NAME kAircraftElevatorStl)
pj_configure_plugin(aircraft_flight_replay FAMILIES toolbox dialog
  MANIFEST_FILE "${CMAKE_CURRENT_SOURCE_DIR}/manifest.json"
  MANIFEST_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/replay_manifest.hpp" MANIFEST_VAR kReplayManifest)
include(GNUInstallDirs)
set(FLIGHT_PROBE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/resources/aircraft_parts/aircraft.urdf)
install(DIRECTORY resources/aircraft_parts DESTINATION ${CMAKE_INSTALL_LIBDIR}/aircraft_flight_replay)
install(DIRECTORY resources/models DESTINATION ${CMAKE_INSTALL_LIBDIR}/aircraft_flight_replay)
install(TARGETS aircraft_flight_replay LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}" RUNTIME DESTINATION "${CMAKE_INSTALL_LIBDIR}")
option(FLIGHT_REPLAY_BUILD_TESTS "Build the flight replay fixture runner" OFF)
if(FLIGHT_REPLAY_BUILD_TESTS)
  enable_testing()
  add_executable(flight_replay_check tests/check.cpp src/replay.cpp src/geometry.cpp src/mapping_v2.cpp)
  target_include_directories(flight_replay_check PRIVATE include "${CMAKE_CURRENT_BINARY_DIR}/generated")
  target_compile_features(flight_replay_check PRIVATE cxx_std_20)
  target_link_libraries(flight_replay_check PRIVATE plotjuggler_sdk::plugin_sdk nlohmann_json::nlohmann_json)
  add_dependencies(flight_replay_check aircraft_flight_replay)
  add_test(NAME flight_replay_fixture COMMAND flight_replay_check "${CMAKE_CURRENT_SOURCE_DIR}/examples")
endif()
