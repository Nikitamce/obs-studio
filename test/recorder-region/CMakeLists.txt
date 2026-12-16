# Isolated test of the actual selector/overlay without an OBS installation or a real display.
# cmake -S test/recorder-region -B build-region && cmake --build build-region
# ctest --test-dir build-region --output-on-failure
cmake_minimum_required(VERSION 3.22)
project(recorder-region-tests LANGUAGES CXX)
if(WIN32)
  message(
    FATAL_ERROR
    "Run this offscreen suite on Linux. Native WinAPI capture exclusion requires the OBS Windows app."
  )
endif()
find_package(Qt6 6.8 REQUIRED COMPONENTS Widgets Test)
set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)
set(widgets "${CMAKE_CURRENT_SOURCE_DIR}/../../frontend/widgets")
add_executable(
  recorder-region-test
  region-overlay-test.cpp
  "${widgets}/BandicamRegionOverlay.cpp"
  "${widgets}/BandicamRegionOverlay.hpp"
)
target_include_directories(recorder-region-test PRIVATE "${widgets}")
target_link_libraries(recorder-region-test PRIVATE Qt6::Widgets Qt6::Test)
enable_testing()
add_test(
  NAME recorder-region
  COMMAND recorder-region-test -platform "offscreen:configfile=${CMAKE_CURRENT_SOURCE_DIR}/screens.json"
)
