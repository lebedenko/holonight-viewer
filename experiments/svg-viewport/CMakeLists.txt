cmake_minimum_required(VERSION 3.25)
project(viewer-svg-viewport LANGUAGES CXX)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 6.11 REQUIRED COMPONENTS Quick Svg Concurrent)
find_package(HolonightImages CONFIG REQUIRED COMPONENTS Isolated)
find_package(HolonightFileBrowser CONFIG REQUIRED COMPONENTS Preview)
set(viewer ../../apps/viewer)
add_executable(viewer-svg-viewport lab.cpp
  ${viewer}/image_canvas.cpp ${viewer}/image_canvas.h
  ${viewer}/view_geometry.cpp ${viewer}/images/image_orientation.cpp)
target_include_directories(viewer-svg-viewport PRIVATE ${viewer} ${viewer}/images
  ../../../holonight-images/experiments/svg-viewport)
target_link_libraries(viewer-svg-viewport PRIVATE HolonightImages::Isolated
  HolonightFileBrowser::Preview Qt6::Quick Qt6::Svg Qt6::Concurrent)
target_compile_options(viewer-svg-viewport PRIVATE -Wall -Wextra -Wpedantic)
