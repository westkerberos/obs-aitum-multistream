# --- Detect if the plugin is build out of tree or not ---
if(CMAKE_PROJECT_NAME STREQUAL "obs-studio")
  set(BUILD_OUT_OF_TREE OFF)
else()
  set(BUILD_OUT_OF_TREE ON)
  cmake_minimum_required(VERSION 3.28...3.30)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})
# WEST build identity: retain the upstream semantic version and add immutable
# source/build identifiers for installed-binary diagnostics.
set(WEST_BUILD_COMMIT "$ENV{GITHUB_SHA}")
if(WEST_BUILD_COMMIT STREQUAL "")
  execute_process(
    COMMAND git rev-parse HEAD
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    OUTPUT_VARIABLE WEST_BUILD_COMMIT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
endif()
if(WEST_BUILD_COMMIT STREQUAL "")
  set(WEST_BUILD_COMMIT "unknown")
endif()
set(WEST_BUILD_COMMIT_SHORT "${WEST_BUILD_COMMIT}")
if(WEST_BUILD_COMMIT MATCHES "^[0-9a-fA-F]+$")
  string(LENGTH "${WEST_BUILD_COMMIT}" WEST_BUILD_COMMIT_LENGTH)
  if(WEST_BUILD_COMMIT_LENGTH GREATER_EQUAL 12)
    string(SUBSTRING "${WEST_BUILD_COMMIT}" 0 12 WEST_BUILD_COMMIT_SHORT)
  endif()
else()
  set(WEST_BUILD_COMMIT_SHORT "unknown")
endif()

set(WEST_BUILD_RUN_ID "$ENV{GITHUB_RUN_ID}")
if(NOT WEST_BUILD_RUN_ID STREQUAL "")
  set(WEST_BUILD_RUN_TAG "run${WEST_BUILD_RUN_ID}")
else()
  string(TIMESTAMP WEST_BUILD_RUN_TAG "%Y%m%dT%H%M%SZ" UTC)
endif()
set(WEST_BUILD_ID "${WEST_BUILD_COMMIT_SHORT}-${WEST_BUILD_RUN_TAG}")


include(compilerconfig)
include(defaults)
include(helpers)

add_library(${PROJECT_NAME} MODULE)

target_link_libraries(${PROJECT_NAME} PRIVATE OBS::libobs)

if(BUILD_OUT_OF_TREE)
  find_package(libobs REQUIRED)
  find_package(obs-frontend-api REQUIRED)
  target_link_libraries(${PROJECT_NAME} PRIVATE OBS::obs-frontend-api)
else()
  target_link_libraries(${PROJECT_NAME} PRIVATE OBS::frontend-api)
endif()

find_package(Qt6 COMPONENTS Widgets Core)
target_link_libraries(${PROJECT_NAME} PRIVATE Qt6::Core Qt6::Widgets)
if((OS_LINUX OR OS_FREEBSD OR OS_OPENBSD) AND Qt6_VERSION VERSION_LESS "6.9.0")
	find_package(Qt6 COMPONENTS GuiPrivate)
	target_link_libraries(${PROJECT_NAME} PRIVATE Qt::GuiPrivate)
endif()

target_compile_options(
${PROJECT_NAME} PRIVATE $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header
                                -Wno-comma>)
set_target_properties(${PROJECT_NAME} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set_target_properties(
${PROJECT_NAME}
PROPERTIES AUTOMOC ON
            AUTOUIC ON
            AUTORCC ON)

if(BUILD_OUT_OF_TREE)
  find_package(CURL REQUIRED)
endif()
target_link_libraries(${PROJECT_NAME} PRIVATE CURL::libcurl)
if(OS_WINDOWS)
  target_link_libraries(${PROJECT_NAME} PRIVATE dxgi)
endif()

configure_file(${CMAKE_CURRENT_SOURCE_DIR}/version.h.in ${CMAKE_CURRENT_SOURCE_DIR}/version.h)

if(OS_WINDOWS)
  configure_file(cmake/windows/resources/installer-Windows.iss.in "${CMAKE_CURRENT_BINARY_DIR}/installer-Windows.generated.iss")
endif()

target_sources(${PROJECT_NAME} PRIVATE
  config-dialog.cpp
  config-utils.cpp
  output-dialog.cpp
  stream-key-input.cpp
  multistream.cpp
  twitch-ebc.cpp
  file-updater.c
	resources.qrc
	config-dialog.hpp
	config-utils.hpp
	output-dialog.hpp
	stream-key-input.hpp
    multistream.hpp
  twitch-ebc.hpp
	file-updater.h)

if(BUILD_OUT_OF_TREE)
	set_target_properties_plugin(${PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})
else()
	set_target_properties_obs(${PROJECT_NAME} PROPERTIES FOLDER "plugins/aitum" PREFIX "")
endif()
