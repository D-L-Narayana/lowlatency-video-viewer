cmake_minimum_required(VERSION 3.21)
project(lowlatency_video_viewer VERSION 1.0.0 LANGUAGES CXX
        DESCRIPTION "Low-latency RTP/H.264 viewer (UDP and RTSP) in Qt 6 / QML and GStreamer that measures its own latency")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(VIEWER_BUILD_TESTS "Build the unit tests" ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0>=1.18 gstreamer-app-1.0 gstreamer-video-1.0)
pkg_check_modules(GST_RTSP_SERVER IMPORTED_TARGET gstreamer-rtsp-server-1.0)

if(NOT MSVC)
  add_compile_options(-Wall -Wextra)
endif()

# ---- video-sender: the test source (GStreamer only, no Qt) ------------------------------------------
add_executable(video-sender tools/sender.cpp)
target_include_directories(video-sender PRIVATE src)
target_link_libraries(video-sender PRIVATE PkgConfig::GST)
if(GST_RTSP_SERVER_FOUND)
  target_link_libraries(video-sender PRIVATE PkgConfig::GST_RTSP_SERVER)
  target_compile_definitions(video-sender PRIVATE HAVE_RTSP_SERVER)
else()
  message(STATUS "gst-rtsp-server not found: video-sender is built without --rtsp")
endif()

# ---- video-viewer -----------------------------------------------------------------------------------
# Qt 6.8 is the first release in which QAbstractVideoBuffer is public API; it is what lets a decoded
# GStreamer buffer be handed to Qt Quick without a copy.
find_package(Qt6 6.8 COMPONENTS Quick Multimedia)
if(Qt6_FOUND)
  qt_standard_project_setup(REQUIRES 6.8)
  qt_add_executable(video-viewer
    src/main.cpp
    src/VideoReceiver.h src/VideoReceiver.cpp
    src/StripChart.h src/StripChart.cpp
    src/stamp.hpp src/latency_stats.hpp
  )
  qt_add_qml_module(video-viewer
    URI VideoViewer
    VERSION 1.0
    QML_FILES qml/Main.qml qml/Chip.qml qml/Stat.qml
    RESOURCES
      assets/fonts/Inter-Regular.otf
      assets/fonts/Inter-Medium.otf
      assets/fonts/Inter-SemiBold.otf
  )
  target_include_directories(video-viewer PRIVATE src)
  target_link_libraries(video-viewer PRIVATE Qt6::Quick Qt6::Multimedia PkgConfig::GST)
  target_compile_definitions(video-viewer PRIVATE VIEWER_VERSION="${PROJECT_VERSION}")
  install(TARGETS video-viewer RUNTIME DESTINATION bin)
else()
  message(WARNING "Qt 6.8+ (Quick, Multimedia) not found: building only video-sender and the tests")
endif()

install(TARGETS video-sender RUNTIME DESTINATION bin)

# ---- tests ------------------------------------------------------------------------------------------
if(VIEWER_BUILD_TESTS)
  enable_testing()
  add_executable(test_stamp tests/test_stamp.cpp)
  target_include_directories(test_stamp PRIVATE src)
  add_test(NAME stamp COMMAND test_stamp)
  if(TARGET video-viewer AND UNIX)
    # End to end over the loopback interface: encode, send, receive, decode, read the timestamps.
    add_test(NAME loopback
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/loopback.sh $<TARGET_FILE:video-sender> $<TARGET_FILE:video-viewer>)
    set_tests_properties(loopback PROPERTIES TIMEOUT 90)
  endif()
endif()
