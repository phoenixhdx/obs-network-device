# Stand-alone build of the core library and the unit tests, without libobs / OBS frontend.
# Only Qt6 (Core, Gui, Network, Xml) and a C++17 compiler are needed:
#
#   cmake -S tests -B build-tests && cmake --build build-tests && ctest --test-dir build-tests
#
# The main CMakeLists.txt builds the same tests next to the plugin.
cmake_minimum_required(VERSION 3.21)
project(obs-network-device-core-tests LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Xml)

get_filename_component(NETDEV_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
include("${NETDEV_ROOT}/cmake/core-sources.cmake")
include("${NETDEV_ROOT}/cmake/face-deps.cmake")

add_library(obs-network-device-core STATIC ${NETDEV_CORE_SOURCES})
target_include_directories(obs-network-device-core PUBLIC "${NETDEV_ROOT}/src")
target_link_libraries(obs-network-device-core PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Xml)
netdev_enable_face_engine(obs-network-device-core)

enable_testing()
add_executable(obs-network-device-tests "${NETDEV_ROOT}/tests/test_onvif.cpp")
target_link_libraries(obs-network-device-tests PRIVATE obs-network-device-core)
add_test(NAME OnvifCoreTests COMMAND obs-network-device-tests)

add_executable(obs-network-device-refcam-tests ${NETDEV_REFCAM_TEST_SOURCES})
target_include_directories(obs-network-device-refcam-tests PRIVATE "${NETDEV_ROOT}/tests")
target_link_libraries(obs-network-device-refcam-tests PRIVATE obs-network-device-core)
add_test(NAME RefCamTests COMMAND obs-network-device-refcam-tests)

add_executable(obs-network-device-face-tests ${NETDEV_FACE_TEST_SOURCES})
target_include_directories(obs-network-device-face-tests PRIVATE "${NETDEV_ROOT}/tests")
target_link_libraries(obs-network-device-face-tests PRIVATE obs-network-device-core)
netdev_face_test_definitions(obs-network-device-face-tests)
add_test(NAME FaceTrackingTests COMMAND obs-network-device-face-tests)

# Optional offscreen widget test (needs Qt6 Widgets + Test)
find_package(Qt6 QUIET COMPONENTS Widgets Test)
if(Qt6Widgets_FOUND AND Qt6Test_FOUND)
  add_executable(obs-network-device-widget-tests
    "${NETDEV_ROOT}/tests/test_refcam_widgets.cpp"
    "${NETDEV_ROOT}/src/ui/reference-view-widget.hpp"
    "${NETDEV_ROOT}/src/ui/reference-view-widget.cpp"
  )
  target_link_libraries(obs-network-device-widget-tests PRIVATE obs-network-device-core Qt6::Widgets Qt6::Test)
  add_test(NAME RefCamWidgetTests COMMAND obs-network-device-widget-tests)
  set_tests_properties(RefCamWidgetTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
