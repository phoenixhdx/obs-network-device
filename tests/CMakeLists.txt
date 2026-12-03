# Stand-alone build of the core library and the unit tests, without libobs / OBS frontend.
# Only Qt6 (Core, Gui, Network, Xml) and a C++17 compiler are needed:
#
#   cmake -S tests -B build-tests && cmake --build build-tests && ctest --test-dir build-tests
#
# The main CMakeLists.txt builds the same tests next to the plugin.
cmake_minimum_required(VERSION 3.16)
project(obs-network-device-core-tests LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Xml)

get_filename_component(NETDEV_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
include("${NETDEV_ROOT}/cmake/core-sources.cmake")

add_library(obs-network-device-core STATIC ${NETDEV_CORE_SOURCES})
target_include_directories(obs-network-device-core PUBLIC "${NETDEV_ROOT}/src")
target_link_libraries(obs-network-device-core PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Xml)

enable_testing()
add_executable(obs-network-device-tests "${NETDEV_ROOT}/tests/test_onvif.cpp")
target_link_libraries(obs-network-device-tests PRIVATE obs-network-device-core)
add_test(NAME OnvifCoreTests COMMAND obs-network-device-tests)

add_executable(obs-network-device-refcam-tests ${NETDEV_REFCAM_TEST_SOURCES})
target_include_directories(obs-network-device-refcam-tests PRIVATE "${NETDEV_ROOT}/tests")
target_link_libraries(obs-network-device-refcam-tests PRIVATE obs-network-device-core)
add_test(NAME RefCamTests COMMAND obs-network-device-refcam-tests)
