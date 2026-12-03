# CMake operating system bootstrap module

include_guard(GLOBAL)

# Cross builds (cmake/windows/clang-cl-xwin.cmake): the toolchain file names the target system,
# and it has to be known here, before project().
if(CMAKE_TOOLCHAIN_FILE AND NOT CMAKE_SYSTEM_NAME)
  include("${CMAKE_TOOLCHAIN_FILE}")
endif()
if(CMAKE_SYSTEM_NAME)
  set(_netdev_target_system "${CMAKE_SYSTEM_NAME}")
else()
  set(_netdev_target_system "${CMAKE_HOST_SYSTEM_NAME}")
endif()

if(_netdev_target_system STREQUAL "Windows")
  set(CMAKE_C_EXTENSIONS FALSE)
  set(CMAKE_CXX_EXTENSIONS FALSE)
  list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake/windows")
  set(OS_WINDOWS TRUE)
elseif(_netdev_target_system STREQUAL "Darwin")
  set(CMAKE_C_EXTENSIONS FALSE)
  set(CMAKE_CXX_EXTENSIONS FALSE)
  list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake/macos")
  set(OS_MACOS TRUE)
elseif(_netdev_target_system MATCHES "Linux|FreeBSD|OpenBSD")
  set(CMAKE_CXX_EXTENSIONS FALSE)
  list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake/linux")
  string(TOUPPER "${_netdev_target_system}" _SYSTEM_NAME_U)
  set(OS_${_SYSTEM_NAME_U} TRUE)
endif()
