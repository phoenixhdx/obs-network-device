cmake_minimum_required(VERSION 3.28...3.31)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/common/bootstrap.cmake" NO_POLICY_SCOPE)

project(${_name} VERSION ${_version})

option(ENABLE_FRONTEND_API "Use obs-frontend-api for UI functionality" ON)
option(ENABLE_QT "Use Qt functionality" ON)
option(BUILD_TESTS "Build unit test suite" ON)

include(compilerconfig)
include(defaults)
include(helpers)

find_package(libobs REQUIRED)
if(ENABLE_FRONTEND_API)
  find_package(obs-frontend-api REQUIRED)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network Xml)

# Core ONVIF & device-provider static library (no libobs runtime dependency so tests link cleanly).
# The source list is shared with the stand-alone test build (tests/CMakeLists.txt).
set(NETDEV_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/core-sources.cmake")
add_library(obs-network-device-core STATIC ${NETDEV_CORE_SOURCES})

set_target_properties(obs-network-device-core PROPERTIES
  AUTOMOC ON
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED ON
)

target_include_directories(obs-network-device-core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(obs-network-device-core PUBLIC
  Qt6::Core
  Qt6::Gui
  Qt6::Network
  Qt6::Xml
)

if(OS_LINUX OR OS_FREEBSD OR OS_OPENBSD)
  set_property(TARGET obs-network-device-core PROPERTY POSITION_INDEPENDENT_CODE ON)
endif()

# OBS Studio Plugin Module
add_library(${CMAKE_PROJECT_NAME} MODULE
  src/plugin-main.cpp
  src/core/http-snapshot-streamer.hpp
  src/core/http-snapshot-streamer.cpp
  src/core/obs-frame-capture.hpp
  src/core/obs-frame-capture.cpp
  src/core/panorama-scanner.hpp
  src/core/panorama-scanner.cpp
  src/input/joystick-controller.hpp
  src/input/joystick-controller.cpp
  src/source/network-device-source.hpp
  src/source/network-device-source.cpp
  src/ui/device-explorer-dialog.hpp
  src/ui/device-explorer-dialog.cpp
  src/ui/panorama-scan-dialog.hpp
  src/ui/panorama-scan-dialog.cpp
  src/ui/panorama-view-widget.hpp
  src/ui/panorama-view-widget.cpp
  src/ui/ptz-dock.hpp
  src/ui/ptz-dock.cpp
  src/ui/virtual-joystick-widget.hpp
  src/ui/virtual-joystick-widget.cpp
  src/ui/obs-source-helpers.hpp
  src/ui/obs-source-helpers.cpp
  src/ui/refcam-text.hpp
  src/ui/reference-view-widget.hpp
  src/ui/reference-view-widget.cpp
  src/ui/reference-setup-dialog.hpp
  src/ui/reference-setup-dialog.cpp
  src/ui/reference-calibration-wizard.hpp
  src/ui/reference-calibration-wizard.cpp
  src/ui/reference-dock.hpp
  src/ui/reference-dock.cpp
)

set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES
  AUTOMOC ON
  AUTOUIC ON
  AUTORCC ON
  CXX_STANDARD 17
  CXX_STANDARD_REQUIRED ON
)

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE
  obs-network-device-core
  OBS::libobs
  $<$<BOOL:${ENABLE_FRONTEND_API}>:OBS::obs-frontend-api>
  Qt6::Widgets
  $<$<BOOL:${OS_WINDOWS}>:winmm>
)

target_compile_options(${CMAKE_PROJECT_NAME} PRIVATE
  $<$<C_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header -Wno-comma>
)

set_target_properties_plugin(${CMAKE_PROJECT_NAME} PROPERTIES OUTPUT_NAME ${_name})

if(BUILD_TESTS)
  enable_testing()
  add_executable(obs-network-device-tests
    tests/test_onvif.cpp
  )
  set_target_properties(obs-network-device-tests PROPERTIES
    AUTOMOC ON
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
  )
  target_link_libraries(obs-network-device-tests PRIVATE
    obs-network-device-core
  )
  add_test(NAME OnvifCoreTests COMMAND obs-network-device-tests)

  # Reference camera / PTZ calibration tests driven by the simulator in tests/sim
  add_executable(obs-network-device-refcam-tests ${NETDEV_REFCAM_TEST_SOURCES})
  set_target_properties(obs-network-device-refcam-tests PROPERTIES
    AUTOMOC ON
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
  )
  target_include_directories(obs-network-device-refcam-tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_link_libraries(obs-network-device-refcam-tests PRIVATE
    obs-network-device-core
  )
  add_test(NAME RefCamTests COMMAND obs-network-device-refcam-tests)

  find_package(Qt6 QUIET COMPONENTS Test)
  if(Qt6Test_FOUND)
    add_executable(obs-network-device-widget-tests
      tests/test_refcam_widgets.cpp
      src/ui/reference-view-widget.hpp
      src/ui/reference-view-widget.cpp
    )
    set_target_properties(obs-network-device-widget-tests PROPERTIES
      AUTOMOC ON
      CXX_STANDARD 17
      CXX_STANDARD_REQUIRED ON
    )
    target_link_libraries(obs-network-device-widget-tests PRIVATE
      obs-network-device-core
      Qt6::Widgets
      Qt6::Test
    )
    add_test(NAME RefCamWidgetTests COMMAND obs-network-device-widget-tests)
    set_tests_properties(RefCamWidgetTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  endif()

  if(OS_WINDOWS)
    # Locate Qt6 DLLs for test runner (from obs-deps-qt6)
    get_target_property(_qt6_core_loc Qt6::Core IMPORTED_LOCATION_RELEASE)
    if(NOT _qt6_core_loc)
      get_target_property(_qt6_core_loc Qt6::Core IMPORTED_LOCATION_RELWITHDEBINFO)
    endif()
    if(NOT _qt6_core_loc)
      get_target_property(_qt6_core_loc Qt6::Core IMPORTED_LOCATION_DEBUG)
    endif()
    if(NOT _qt6_core_loc)
      get_target_property(_qt6_core_loc Qt6::Core LOCATION)
    endif()
    if(_qt6_core_loc AND _qt6_core_loc MATCHES "\\.dll$")
      get_filename_component(_qt6_bin_dir "${_qt6_core_loc}" DIRECTORY)
    elseif(Qt6_DIR)
      get_filename_component(_qt6_bin_dir "${Qt6_DIR}/../../../bin" ABSOLUTE)
    endif()
    if(_qt6_bin_dir AND EXISTS "${_qt6_bin_dir}")
      set(_qt6_env "PATH=path_list_prepend:${_qt6_bin_dir}")
      get_filename_component(_qt6_plugins_dir "${_qt6_bin_dir}/../plugins" ABSOLUTE)
      if(EXISTS "${_qt6_plugins_dir}")
        list(APPEND _qt6_env "QT_PLUGIN_PATH=path_list_prepend:${_qt6_plugins_dir}")
      endif()
      set_tests_properties(OnvifCoreTests RefCamTests PROPERTIES
        ENVIRONMENT_MODIFICATION "${_qt6_env}"
      )
    endif()
  endif()
endif()
