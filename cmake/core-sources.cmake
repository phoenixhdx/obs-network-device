# Sources of the libobs-independent core library (shared by the plugin build and the
# stand-alone test build in tests/CMakeLists.txt). Requires NETDEV_ROOT.
set(NETDEV_CORE_SOURCES
  ${NETDEV_ROOT}/src/core/device-types.hpp
  ${NETDEV_ROOT}/src/core/device-provider.hpp
  ${NETDEV_ROOT}/src/core/device-registry.hpp
  ${NETDEV_ROOT}/src/core/device-registry.cpp
  ${NETDEV_ROOT}/src/core/stream-options.hpp
  ${NETDEV_ROOT}/src/core/stream-options.cpp
  ${NETDEV_ROOT}/src/core/panorama-builder.hpp
  ${NETDEV_ROOT}/src/core/panorama-builder.cpp
  ${NETDEV_ROOT}/src/core/panorama-store.hpp
  ${NETDEV_ROOT}/src/core/panorama-store.cpp
  ${NETDEV_ROOT}/src/core/fisheye-stitcher.hpp
  ${NETDEV_ROOT}/src/core/fisheye-stitcher.cpp
  ${NETDEV_ROOT}/src/core/kandao-client.hpp
  ${NETDEV_ROOT}/src/core/kandao-client.cpp
  ${NETDEV_ROOT}/src/core/kandao-panorama-hub.hpp
  ${NETDEV_ROOT}/src/core/kandao-panorama-hub.cpp
  ${NETDEV_ROOT}/src/onvif/onvif-auth.hpp
  ${NETDEV_ROOT}/src/onvif/onvif-auth.cpp
  ${NETDEV_ROOT}/src/onvif/ws-discovery.hpp
  ${NETDEV_ROOT}/src/onvif/ws-discovery.cpp
  ${NETDEV_ROOT}/src/onvif/onvif-client.hpp
  ${NETDEV_ROOT}/src/onvif/onvif-client.cpp
  ${NETDEV_ROOT}/src/onvif/onvif-provider.hpp
  ${NETDEV_ROOT}/src/onvif/onvif-provider.cpp
  # Reference camera: plain C++ math (no Qt)
  ${NETDEV_ROOT}/src/refcam/refcam-types.hpp
  ${NETDEV_ROOT}/src/refcam/image-ops.hpp
  ${NETDEV_ROOT}/src/refcam/image-ops.cpp
  ${NETDEV_ROOT}/src/refcam/fov-model.hpp
  ${NETDEV_ROOT}/src/refcam/fov-model.cpp
  ${NETDEV_ROOT}/src/refcam/mapping-model.hpp
  ${NETDEV_ROOT}/src/refcam/mapping-model.cpp
  ${NETDEV_ROOT}/src/refcam/ptz-process.hpp
  ${NETDEV_ROOT}/src/refcam/ptz-process.cpp
  ${NETDEV_ROOT}/src/refcam/ptz-selection.hpp
  ${NETDEV_ROOT}/src/refcam/ptz-selection.cpp
  ${NETDEV_ROOT}/src/refcam/view-geometry.hpp
  # Reference camera: Qt-based glue (no libobs)
  ${NETDEV_ROOT}/src/refcam/qimage-gray.hpp
  ${NETDEV_ROOT}/src/refcam/qimage-gray.cpp
  ${NETDEV_ROOT}/src/refcam/ptz-process-runner.hpp
  ${NETDEV_ROOT}/src/refcam/ptz-process-runner.cpp
  ${NETDEV_ROOT}/src/refcam/reference-store.hpp
  ${NETDEV_ROOT}/src/refcam/reference-store.cpp
  # Face selection + PTZ face tracking: plain C++ (no Qt) ...
  ${NETDEV_ROOT}/src/facetrack/face-types.hpp
  ${NETDEV_ROOT}/src/facetrack/face-image.hpp
  ${NETDEV_ROOT}/src/facetrack/face-image.cpp
  ${NETDEV_ROOT}/src/facetrack/face-decoders.hpp
  ${NETDEV_ROOT}/src/facetrack/face-decoders.cpp
  ${NETDEV_ROOT}/src/facetrack/face-engine.hpp
  ${NETDEV_ROOT}/src/facetrack/face-engine-ort.cpp
  ${NETDEV_ROOT}/src/facetrack/face-tracker.hpp
  ${NETDEV_ROOT}/src/facetrack/face-tracker.cpp
  ${NETDEV_ROOT}/src/facetrack/face-framing.hpp
  ${NETDEV_ROOT}/src/facetrack/face-framing.cpp
  ${NETDEV_ROOT}/src/facetrack/ptz-face-controller.hpp
  ${NETDEV_ROOT}/src/facetrack/ptz-face-controller.cpp
  ${NETDEV_ROOT}/src/facetrack/face-track-session.hpp
  ${NETDEV_ROOT}/src/facetrack/face-track-session.cpp
  ${NETDEV_ROOT}/src/facetrack/face-worker.hpp
  ${NETDEV_ROOT}/src/facetrack/face-worker.cpp
  # ... and its Qt glue (no libobs)
  ${NETDEV_ROOT}/src/facetrack/qimage-rgb.hpp
  ${NETDEV_ROOT}/src/facetrack/qimage-rgb.cpp
  ${NETDEV_ROOT}/src/facetrack/face-settings.hpp
  ${NETDEV_ROOT}/src/facetrack/face-settings.cpp
)

set(NETDEV_REFCAM_TEST_SOURCES
  ${NETDEV_ROOT}/tests/test_refcam.cpp
  ${NETDEV_ROOT}/tests/test_refcam_extras.cpp
  ${NETDEV_ROOT}/tests/test-extras.hpp
  ${NETDEV_ROOT}/tests/sim/ptz-sim.hpp
  ${NETDEV_ROOT}/tests/sim/ptz-sim.cpp
)

set(NETDEV_FACE_TEST_SOURCES
  ${NETDEV_ROOT}/tests/test_facetrack.cpp
  ${NETDEV_ROOT}/tests/sim/ptz-sim.hpp
  ${NETDEV_ROOT}/tests/sim/ptz-sim.cpp
  ${NETDEV_ROOT}/tests/sim/face-sim.hpp
  ${NETDEV_ROOT}/tests/sim/face-sim.cpp
)
