cmake_minimum_required(VERSION 3.25)
project(viewer-svg-viewport LANGUAGES CXX)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 6.11 REQUIRED COMPONENTS Quick Svg Concurrent)
find_package(HolonightImages CONFIG REQUIRED COMPONENTS Isolated)
find_package(HolonightFileBrowser CONFIG REQUIRED COMPONENTS Preview)
# Reproduce the lab against the canvas used during qualification.
find_package(Git REQUIRED)
set(viewer_revision 15ef3afa05243e37f9f3c5566ad1709c7c41e1eb)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/baseline")
set(viewer_archive "${CMAKE_CURRENT_BINARY_DIR}/baseline.tar")
execute_process(
  COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_CURRENT_SOURCE_DIR}/../.." archive
    --output "${viewer_archive}" "${viewer_revision}" apps/viewer
  COMMAND_ERROR_IS_FATAL ANY)
file(ARCHIVE_EXTRACT INPUT "${viewer_archive}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/baseline")
set(viewer "${CMAKE_CURRENT_BINARY_DIR}/baseline/apps/viewer")
add_executable(viewer-svg-viewport lab.cpp
  ${viewer}/image_canvas.cpp ${viewer}/image_canvas.h
  ${viewer}/view_geometry.cpp ${viewer}/images/image_orientation.cpp)
target_include_directories(viewer-svg-viewport PRIVATE ${viewer} ${viewer}/images
  ../../../holonight-images/experiments/svg-viewport)
target_link_libraries(viewer-svg-viewport PRIVATE HolonightImages::Isolated
  HolonightFileBrowser::Preview Qt6::Quick Qt6::Svg Qt6::Concurrent)
target_compile_options(viewer-svg-viewport PRIVATE -Wall -Wextra -Wpedantic)
