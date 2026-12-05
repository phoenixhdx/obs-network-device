# Face tracking dependencies, pinned and verified by SHA-256 (nothing is committed to git):
#
#  - ONNX Runtime 1.22.0 (MIT, Microsoft) from the official NuGet package
#    Microsoft.ML.OnnxRuntime: headers (build/native/include) and the CPU runtime library
#    of the target platform. The plugin does not link it: it is loaded at run time from
#    next to the plugin binary (see src/facetrack/face-engine-ort.cpp).
#  - YuNet face detector (MIT, Shiqi Yu) and SFace face recognizer (Apache-2.0, Yaoyao
#    Zhong) from OpenCV Zoo, pinned to commit 48b10fa505aeb51fbd127fc60a5c660040e823b7.
#    Licenses: models/face_detection_yunet/LICENSE and models/face_recognition_sface/LICENSE
#    in that repository.
#
# InsightFace models (SCRFD / ArcFace) are NEVER downloaded or bundled: their pretrained
# weights are licensed for non-commercial research only. Users can point the plugin at
# their own copy in the face tracking settings.
#
# Requires NETDEV_ROOT. Results:
#   NETDEV_ORT_INCLUDE_DIR      ONNX Runtime headers ("" = engine not built)
#   NETDEV_ORT_RUNTIME_FILES    runtime library file(s) to ship next to the plugin
#   NETDEV_FACE_MODEL_FILES     .onnx models to ship in data/models
#   NETDEV_FACE_LICENSE_FILES   third-party license texts to ship
#   NETDEV_FACE_DEPS_DIR        <build>/face-deps (bin/, models/, licenses/) for packaging
#
# Offline builds: -DONNXRUNTIME_ROOT=<folder with include/ or build/native/include/ and the
# runtime library> and -DNETDEV_FACE_MODELS_DIR=<folder with the two .onnx files>, or put
# the downloads in NETDEV_FACE_DEPS_CACHE (default <repo>/.deps/face).

option(NETDEV_FACE_ORT "Build the ONNX Runtime face engine (face tracking)" ON)
option(NETDEV_FETCH_FACE_DEPS "Download the pinned ONNX Runtime package and face models at configure time" ON)
set(ONNXRUNTIME_ROOT "" CACHE PATH "Existing ONNX Runtime (headers + library) instead of the download")
set(NETDEV_FACE_MODELS_DIR "" CACHE PATH "Folder with the YuNet / SFace .onnx files instead of the download")
set(NETDEV_FACE_DEPS_CACHE "${NETDEV_ROOT}/.deps/face" CACHE PATH "Download cache for the face tracking dependencies")

set(NETDEV_ORT_VERSION "1.22.0")
set(NETDEV_ORT_URL
    "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${NETDEV_ORT_VERSION}/microsoft.ml.onnxruntime.${NETDEV_ORT_VERSION}.nupkg")
set(NETDEV_ORT_SHA256 "d571e63a2329baacb713f441e65ad75284de354db6e1ac435fe4bebbb417986a")

set(NETDEV_OPENCV_ZOO_COMMIT "48b10fa505aeb51fbd127fc60a5c660040e823b7")
set(NETDEV_FACE_MODELS
    "face_detection_yunet_2026may.onnx|models/face_detection_yunet/face_detection_yunet_2026may.onnx|ebafce4e3c118d6554634be5c27ab333b4c047a9a8c3faf1d7cf93101c22f0f0"
    "face_recognition_sface_2021dec.onnx|models/face_recognition_sface/face_recognition_sface_2021dec.onnx|0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79")
set(NETDEV_FACE_MODEL_LICENSES
    "LICENSE-YuNet-MIT.txt|models/face_detection_yunet/LICENSE"
    "LICENSE-SFace-Apache-2.0.txt|models/face_recognition_sface/LICENSE")

set(NETDEV_ORT_INCLUDE_DIR "")
set(NETDEV_ORT_RUNTIME_FILES "")
set(NETDEV_FACE_MODEL_FILES "")
set(NETDEV_FACE_LICENSE_FILES "")
set(NETDEV_FACE_DEPS_DIR "${CMAKE_BINARY_DIR}/face-deps")

function(_netdev_download url sha256 out)
  if(EXISTS "${out}")
    file(SHA256 "${out}" _ndf_have)
    if(_ndf_have STREQUAL "${sha256}")
      return()
    endif()
    file(REMOVE "${out}")
  endif()
  if(NOT NETDEV_FETCH_FACE_DEPS)
    return()
  endif()
  message(STATUS "face tracking: downloading ${url}")
  get_filename_component(_ndf_dir "${out}" DIRECTORY)
  file(MAKE_DIRECTORY "${_ndf_dir}")
  if(sha256)
    file(DOWNLOAD "${url}" "${out}.part" EXPECTED_HASH SHA256=${sha256} TLS_VERIFY ON STATUS _ndf_st)
  else()
    file(DOWNLOAD "${url}" "${out}.part" TLS_VERIFY ON STATUS _ndf_st)
  endif()
  list(GET _ndf_st 0 _ndf_code)
  if(_ndf_code EQUAL 0)
    file(RENAME "${out}.part" "${out}")
  else()
    file(REMOVE "${out}.part")
    message(WARNING "face tracking: download failed (${_ndf_st}): ${url}")
  endif()
endfunction()

# Runtime identifier of the NuGet package for this target.
if(WIN32)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|arm64|aarch64")
    set(_ort_rid "win-arm64")
  else()
    set(_ort_rid "win-x64")
  endif()
  set(_ort_lib_names "onnxruntime.dll")
elseif(APPLE)
  set(_ort_universal OFF)
  if(CMAKE_OSX_ARCHITECTURES MATCHES "arm64" AND CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
    # Universal plugin: merge osx-arm64 + osx-x64 into one fat libonnxruntime.dylib below.
    set(_ort_universal ON)
    set(_ort_rid "osx-arm64")
  elseif(CMAKE_OSX_ARCHITECTURES MATCHES "x86_64" OR (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64"))
    set(_ort_rid "osx-x64")
  else()
    set(_ort_rid "osx-arm64")
  endif()
  set(_ort_lib_names "libonnxruntime.dylib")
else()
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(_ort_rid "linux-arm64")
  else()
    set(_ort_rid "linux-x64")
  endif()
  set(_ort_lib_names "libonnxruntime.so")
endif()

if(NETDEV_FACE_ORT)
  if(ONNXRUNTIME_ROOT)
    foreach(_ndf_inc "${ONNXRUNTIME_ROOT}/include" "${ONNXRUNTIME_ROOT}/build/native/include" "${ONNXRUNTIME_ROOT}/include/onnxruntime")
      if(EXISTS "${_ndf_inc}/onnxruntime_cxx_api.h")
        set(NETDEV_ORT_INCLUDE_DIR "${_ndf_inc}")
        break()
      endif()
    endforeach()
    foreach(_ndf_n IN LISTS _ort_lib_names)
      file(GLOB_RECURSE _ndf_found "${ONNXRUNTIME_ROOT}/${_ndf_n}" "${ONNXRUNTIME_ROOT}/*/${_ndf_n}")
      if(_ndf_found)
        list(GET _ndf_found 0 _ndf_f)
        list(APPEND NETDEV_ORT_RUNTIME_FILES "${_ndf_f}")
      endif()
    endforeach()
  else()
    set(_ndf_pkg "${NETDEV_FACE_DEPS_CACHE}/microsoft.ml.onnxruntime.${NETDEV_ORT_VERSION}.nupkg")
    _netdev_download("${NETDEV_ORT_URL}" "${NETDEV_ORT_SHA256}" "${_ndf_pkg}")
    set(_ort_dir "${NETDEV_FACE_DEPS_CACHE}/onnxruntime-${NETDEV_ORT_VERSION}")
    if(EXISTS "${_ndf_pkg}" AND NOT EXISTS "${_ort_dir}/runtimes/${_ort_rid}/native")
      file(ARCHIVE_EXTRACT INPUT "${_ndf_pkg}" DESTINATION "${_ort_dir}"
           PATTERNS "build/native/include/*" "runtimes/${_ort_rid}/native/*" "LICENSE" "ThirdPartyNotices.txt")
    endif()
    if(APPLE AND _ort_universal)
      if(EXISTS "${_ndf_pkg}" AND NOT EXISTS "${_ort_dir}/runtimes/osx-x64/native")
        file(ARCHIVE_EXTRACT INPUT "${_ndf_pkg}" DESTINATION "${_ort_dir}" PATTERNS "runtimes/osx-x64/native/*")
      endif()
      set(_ort_fat "${_ort_dir}/runtimes/osx-universal/native/libonnxruntime.dylib")
      if(NOT EXISTS "${_ort_fat}"
         AND EXISTS "${_ort_dir}/runtimes/osx-arm64/native/libonnxruntime.dylib"
         AND EXISTS "${_ort_dir}/runtimes/osx-x64/native/libonnxruntime.dylib")
        file(MAKE_DIRECTORY "${_ort_dir}/runtimes/osx-universal/native")
        execute_process(
          COMMAND lipo -create
                  "${_ort_dir}/runtimes/osx-arm64/native/libonnxruntime.dylib"
                  "${_ort_dir}/runtimes/osx-x64/native/libonnxruntime.dylib"
                  -output "${_ort_fat}"
          RESULT_VARIABLE _ort_lipo_rc)
        if(NOT _ort_lipo_rc EQUAL 0)
          message(WARNING "face tracking: lipo could not merge the universal ONNX Runtime (${_ort_lipo_rc})")
        endif()
      endif()
      if(EXISTS "${_ort_fat}")
        set(_ort_rid "osx-universal")
      endif()
    endif()
    if(EXISTS "${_ort_dir}/build/native/include/onnxruntime_cxx_api.h")
      set(NETDEV_ORT_INCLUDE_DIR "${_ort_dir}/build/native/include")
      foreach(_ndf_n IN LISTS _ort_lib_names)
        if(EXISTS "${_ort_dir}/runtimes/${_ort_rid}/native/${_ndf_n}")
          list(APPEND NETDEV_ORT_RUNTIME_FILES "${_ort_dir}/runtimes/${_ort_rid}/native/${_ndf_n}")
        endif()
      endforeach()
      list(APPEND NETDEV_FACE_LICENSE_FILES "${_ort_dir}/LICENSE" "${_ort_dir}/ThirdPartyNotices.txt")
    endif()
  endif()
endif()

# Models
foreach(_ndf_m IN LISTS NETDEV_FACE_MODELS)
  string(REPLACE "|" ";" _ndf_parts "${_ndf_m}")
  list(GET _ndf_parts 0 _ndf_name)
  list(GET _ndf_parts 1 _ndf_path)
  list(GET _ndf_parts 2 _ndf_sha)
  if(NETDEV_FACE_MODELS_DIR AND EXISTS "${NETDEV_FACE_MODELS_DIR}/${_ndf_name}")
    list(APPEND NETDEV_FACE_MODEL_FILES "${NETDEV_FACE_MODELS_DIR}/${_ndf_name}")
  else()
    set(_ndf_out "${NETDEV_FACE_DEPS_CACHE}/models/${_ndf_name}")
    _netdev_download("https://github.com/opencv/opencv_zoo/raw/${NETDEV_OPENCV_ZOO_COMMIT}/${_ndf_path}" "${_ndf_sha}" "${_ndf_out}")
    if(EXISTS "${_ndf_out}")
      list(APPEND NETDEV_FACE_MODEL_FILES "${_ndf_out}")
    endif()
  endif()
endforeach()
foreach(_ndf_l IN LISTS NETDEV_FACE_MODEL_LICENSES)
  string(REPLACE "|" ";" _ndf_parts "${_ndf_l}")
  list(GET _ndf_parts 0 _ndf_name)
  list(GET _ndf_parts 1 _ndf_path)
  set(_ndf_out "${NETDEV_FACE_DEPS_CACHE}/licenses/${_ndf_name}")
  if(NOT EXISTS "${_ndf_out}")
    _netdev_download("https://raw.githubusercontent.com/opencv/opencv_zoo/${NETDEV_OPENCV_ZOO_COMMIT}/${_ndf_path}" "" "${_ndf_out}")
  endif()
  if(EXISTS "${_ndf_out}")
    list(APPEND NETDEV_FACE_LICENSE_FILES "${_ndf_out}")
  endif()
endforeach()

# Staging folder used by scripts/package.ps1 / install.ps1 and by the tests.
file(MAKE_DIRECTORY "${NETDEV_FACE_DEPS_DIR}/bin" "${NETDEV_FACE_DEPS_DIR}/models" "${NETDEV_FACE_DEPS_DIR}/licenses")
foreach(_ndf_f IN LISTS NETDEV_ORT_RUNTIME_FILES)
  file(COPY "${_ndf_f}" DESTINATION "${NETDEV_FACE_DEPS_DIR}/bin")
endforeach()
if(NOT WIN32 AND NOT APPLE AND EXISTS "${NETDEV_FACE_DEPS_DIR}/bin/libonnxruntime.so")
  # The library's SONAME is libonnxruntime.so.1.
  file(COPY_FILE "${NETDEV_FACE_DEPS_DIR}/bin/libonnxruntime.so" "${NETDEV_FACE_DEPS_DIR}/bin/libonnxruntime.so.1")
endif()
foreach(_ndf_f IN LISTS NETDEV_FACE_MODEL_FILES)
  file(COPY "${_ndf_f}" DESTINATION "${NETDEV_FACE_DEPS_DIR}/models")
endforeach()
foreach(_ndf_f IN LISTS NETDEV_FACE_LICENSE_FILES)
  get_filename_component(_ndf_n "${_ndf_f}" NAME)
  if(_ndf_n STREQUAL "LICENSE")
    set(_ndf_n "LICENSE-ONNXRuntime-MIT.txt")
  elseif(_ndf_n STREQUAL "ThirdPartyNotices.txt")
    set(_ndf_n "ThirdPartyNotices-ONNXRuntime.txt")
  endif()
  file(COPY_FILE "${_ndf_f}" "${NETDEV_FACE_DEPS_DIR}/licenses/${_ndf_n}")
endforeach()

if(NETDEV_ORT_INCLUDE_DIR)
  message(STATUS "face tracking: ONNX Runtime ${NETDEV_ORT_VERSION} headers in ${NETDEV_ORT_INCLUDE_DIR}")
else()
  message(STATUS "face tracking: ONNX Runtime not available - the plugin is built without the face engine")
endif()
list(LENGTH NETDEV_FACE_MODEL_FILES _ndf_nm)
message(STATUS "face tracking: ${_ndf_nm} of 2 default models available")

# Adds the engine to a target that compiles src/facetrack/face-engine-ort.cpp.
function(netdev_enable_face_engine target)
  if(NETDEV_ORT_INCLUDE_DIR)
    target_compile_definitions(${target} PRIVATE NETDEV_HAVE_ORT=1)
    target_include_directories(${target} SYSTEM PRIVATE "${NETDEV_ORT_INCLUDE_DIR}")
    target_link_libraries(${target} PUBLIC ${CMAKE_DL_LIBS})
  endif()
endfunction()

# Paths of the real models / runtime / photos for tests/test_facetrack.cpp.
function(netdev_face_test_definitions target)
  set(_ndf_lib "")
  if(NETDEV_ORT_RUNTIME_FILES)
    list(GET NETDEV_ORT_RUNTIME_FILES 0 _ndf_first)
    get_filename_component(_ndf_n "${_ndf_first}" NAME)
    set(_ndf_lib "${NETDEV_FACE_DEPS_DIR}/bin/${_ndf_n}")
  endif()
  target_compile_definitions(${target} PRIVATE
    NETDEV_TEST_DATA_DIR="${NETDEV_ROOT}/tests/data/faces"
    NETDEV_TEST_MODELS_DIR="${NETDEV_FACE_DEPS_DIR}/models"
    NETDEV_TEST_ORT_LIB="${_ndf_lib}")
endfunction()
