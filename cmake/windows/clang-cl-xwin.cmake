# Cross-compile the Windows x64 plugin on Linux with clang-cl + lld-link against the MSVC
# CRT / Windows SDK splatted by xwin, obs-deps Qt6 (MSVC ABI) and OBS import libraries.
# Everything comes from scripts/deps-windows.sh (make deps-windows):
#
#   cmake -G Ninja -S . -B build_win -DCMAKE_TOOLCHAIN_FILE=cmake/windows/clang-cl-xwin.cmake \
#         -DNETDEV_WIN_DEPS=<deps>/windows

if(NOT NETDEV_WIN_DEPS AND DEFINED ENV{NETDEV_WIN_DEPS})
  set(NETDEV_WIN_DEPS "$ENV{NETDEV_WIN_DEPS}")
endif()
if(NOT NETDEV_WIN_DEPS OR NOT EXISTS "${NETDEV_WIN_DEPS}/xwin")
  message(FATAL_ERROR "NETDEV_WIN_DEPS must point at the folder made by scripts/deps-windows.sh")
endif()
# Visible to try_compile projects too
set(ENV{NETDEV_WIN_DEPS} "${NETDEV_WIN_DEPS}")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES NETDEV_WIN_DEPS)

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_VERSION 10.0)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

set(_xw "${NETDEV_WIN_DEPS}/xwin")
set(_bin "${NETDEV_WIN_DEPS}/llvm/bin")
set(CMAKE_C_COMPILER "${_bin}/clang-cl")
set(CMAKE_CXX_COMPILER "${_bin}/clang-cl")
set(CMAKE_LINKER "${_bin}/lld-link")
set(CMAKE_AR "${_bin}/llvm-lib")
set(CMAKE_RC_COMPILER "${_bin}/llvm-rc")
set(CMAKE_MT "${_bin}/llvm-mt")
set(CMAKE_C_COMPILER_TARGET x86_64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET x86_64-pc-windows-msvc)

# The template's Windows checks expect a Visual Studio SDK version.
file(GLOB _sdk_versions LIST_DIRECTORIES TRUE "${_xw}/Windows Kits/10/Include/10.*")
list(SORT _sdk_versions)
list(GET _sdk_versions -1 _sdk)
get_filename_component(_sdk_version "${_sdk}" NAME)
set(CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION "${_sdk_version}")
set(CMAKE_VS_PLATFORM_NAME x64)
# xwin ships no debug CRT (msvcrtd.lib): compiler checks use the release runtime.
set(CMAKE_TRY_COMPILE_CONFIGURATION Release)

set(_cl_flags "/winsysroot \"${_xw}\" -fms-compatibility-version=19.40")
set(CMAKE_C_FLAGS_INIT "${_cl_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_cl_flags}")
foreach(_k EXE SHARED MODULE)
  set(CMAKE_${_k}_LINKER_FLAGS_INIT "/winsysroot:\"${_xw}\"")
endforeach()
# llvm-rc has no /winsysroot: give it the SDK and CRT headers (winver.h, ...).
file(GLOB _msvc "${_xw}/VC/Tools/MSVC/*")
list(GET _msvc -1 _msvc)
set(CMAKE_RC_FLAGS_INIT
    "/I \"${_sdk}/um\" /I \"${_sdk}/shared\" /I \"${_sdk}/ucrt\" /I \"${_msvc}/include\"")

# Target libraries: OBS SDK, obs-deps, Qt6. Host tools (moc, uic, rcc): Linux Qt of the same version.
set(QT_HOST_PATH "${NETDEV_WIN_DEPS}/qt-host")
set(CMAKE_FIND_ROOT_PATH "${NETDEV_WIN_DEPS}/obs-sdk" "${NETDEV_WIN_DEPS}/obs-deps-qt6" "${NETDEV_WIN_DEPS}/obs-deps")
set(CMAKE_PREFIX_PATH "${NETDEV_WIN_DEPS}/obs-sdk;${NETDEV_WIN_DEPS}/obs-deps-qt6;${NETDEV_WIN_DEPS}/obs-deps")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)

# Dependencies are already in place: the template must not download / build OBS itself.
set(NETDEV_CROSS_DEPS ON)
