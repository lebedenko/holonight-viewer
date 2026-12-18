add_viewer_application(viewer-smoke smoke.cpp viewer_controller_test.cpp release_formats_test.cpp accessibility_test.cpp release_performance_test.cpp static_workflow_test.cpp folder_browsing_test.cpp image_document_test.cpp frame_source_test.cpp animation_controller_test.cpp animation_ui_test.cpp view_geometry_test.cpp image_inspection_test.cpp exif_metadata_test.cpp footer_key_hints_test.cpp image_information_popup_test.cpp menu_layout_test.cpp header_title_test.cpp shortcut_help_popup_test.cpp empty_state_test.cpp transient_overlay_test.cpp portal_request_builder_test.cpp mock_portal.cpp portal_file_chooser_test.cpp grid_navigation_test.cpp thumbnail_cache_test.cpp thumbnail_decoder_test.cpp thumbnail_provider_test.cpp thumbnail_grid_test.cpp grid_mode_test.cpp)
target_link_libraries(viewer-smoke PRIVATE Qt6::Test GTest::gtest)
target_sources(viewer-smoke PRIVATE isolated_viewport_test.cpp isolated_decoder_test.cpp viewer_preferences_test.cpp svg_clipboard_test.cpp loading_indicator_test.cpp image_loader_test.cpp)
target_compile_definitions(viewer-smoke PRIVATE
  VIEWER_SVG_GENERATION_STAGER="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/stage-svg-generations.py")
# The pixel matrix below exercises hairlines with the production RHI renderer.
# Every viewer-smoke run gets a private bus with no service directories, so the Open flow can
# only reach the mock portal and never activates the desktop's real one.
find_program(VIEWER_DBUS_RUN_SESSION dbus-run-session REQUIRED)
set(viewer_bus_runner "${VIEWER_DBUS_RUN_SESSION}" "--config-file=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/dbus-session.conf" --)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME viewer-smoke COMMAND ${Python3_EXECUTABLE} "${PROJECT_SOURCE_DIR}/scripts/test-lane.py"
  --framework gtest --inventory "${CMAKE_CURRENT_SOURCE_DIR}/lanes.json" --lane portable --
  ${viewer_bus_runner} $<TARGET_FILE:viewer-smoke>)
option(VIEWER_HOST_RUNTIME_TESTS "Register required host isolated runtime acceptance" OFF)
set(VIEWER_TEST_RUNTIME "" CACHE PATH "Explicit host-native Images runtime bundle")
if(VIEWER_HOST_RUNTIME_TESTS)
  add_test(NAME viewer-host-runtime COMMAND ${Python3_EXECUTABLE} "${PROJECT_SOURCE_DIR}/scripts/test-lane.py"
    --framework gtest --inventory "${CMAKE_CURRENT_SOURCE_DIR}/lanes.json" --lane host
    --runtime "${VIEWER_TEST_RUNTIME}" -- $<TARGET_FILE:viewer-smoke>)
  set_tests_properties(viewer-host-runtime PROPERTIES LABELS host-runtime TIMEOUT 1800 ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QML_IMPORT_PATH=${VIEWER_RUNTIME_QML_PATH}")
endif()
set_tests_properties(viewer-smoke PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QML_IMPORT_PATH=${VIEWER_RUNTIME_QML_PATH}")
add_test(NAME viewer-help COMMAND holonight-viewer --help)
add_test(NAME viewer-version COMMAND holonight-viewer --version)
add_test(NAME viewer-reject-file COMMAND holonight-viewer one.png two.png)
set_tests_properties(viewer-help viewer-version viewer-reject-file PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
set_tests_properties(viewer-reject-file PROPERTIES WILL_FAIL TRUE)

# Shadow the installed module with an invalid provider to exercise startup failure.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/invalid-import/Holonight/Controls/qmldir"
  "module Holonight.Controls\nHnApplicationWindow 1.0 Missing.qml\n")
add_test(NAME viewer-qml-failure COMMAND ${CMAKE_COMMAND} -E env
  "QT_QPA_PLATFORM=offscreen"
  "QML_IMPORT_PATH=${CMAKE_CURRENT_BINARY_DIR}/invalid-import:${VIEWER_RUNTIME_QML_PATH}"
  $<TARGET_FILE:holonight-viewer>)
set_tests_properties(viewer-qml-failure PROPERTIES WILL_FAIL TRUE TIMEOUT 5)

target_compile_definitions(viewer-smoke PRIVATE VIEWER_FIXTURE_DIR="${CMAKE_CURRENT_BINARY_DIR}/fixtures/images")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME viewer-metadata-contract COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/check-metadata.py")
add_test(NAME viewer-performance-runner COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/check-measure-release.py")
add_test(NAME viewer-tiff-fixtures-deterministic COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/format-fixtures.py" --self-check)
add_test(NAME viewer-uninstall-policy COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/check-uninstall.py")
add_test(NAME viewer-qml-format-discovery COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/check-qml-format-discovery.py")
add_test(NAME viewer-thumbnail-constant COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/check-thumbnail-constant.py")
if(VIEWER_HOST_RUNTIME_TESTS)
add_test(NAME viewer-opening COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/check-opening.py" $<TARGET_FILE:holonight-viewer> "${CMAKE_CURRENT_BINARY_DIR}" "${VIEWER_TEST_RUNTIME}")
set_tests_properties(viewer-opening PROPERTIES TIMEOUT 30 ENVIRONMENT
  "QML_IMPORT_PATH=${VIEWER_RUNTIME_QML_PATH}")
endif()
set_tests_properties(viewer-smoke PROPERTIES TIMEOUT 180)

qt_add_executable(clipboard-probe clipboard_probe.cpp)
target_link_libraries(clipboard-probe PRIVATE Qt6::Quick)
viewer_warnings(clipboard-probe)
target_compile_definitions(viewer-smoke PRIVATE VIEWER_CLIPBOARD_PROBE="$<TARGET_FILE:clipboard-probe>")
add_dependencies(viewer-smoke clipboard-probe)

add_custom_target(release-fixtures
  COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/format-fixtures.py" "${CMAKE_CURRENT_BINARY_DIR}/release-fixtures")
add_dependencies(viewer-smoke release-fixtures)
target_compile_definitions(viewer-smoke PRIVATE RELEASE_FIXTURE_DIR="${CMAKE_CURRENT_BINARY_DIR}/release-fixtures")

add_viewer_application(installed-runtime-probe installed_runtime.cpp)
install(TARGETS installed-runtime-probe RUNTIME DESTINATION libexec/holonight-viewer
  COMPONENT qualification EXCLUDE_FROM_ALL)

add_dependencies(installed-runtime-probe release-fixtures)
if(VIEWER_HOST_RUNTIME_TESTS)
add_test(NAME viewer-runtime-probe COMMAND installed-runtime-probe "${CMAKE_CURRENT_BINARY_DIR}/release-fixtures" "${VIEWER_TEST_RUNTIME}")
set_tests_properties(viewer-runtime-probe PROPERTIES TIMEOUT 150 ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QML_IMPORT_PATH=${VIEWER_RUNTIME_QML_PATH}")

endif()

# Separate processes are required because Qt fixes the display scale at startup.
# CI provides Xvfb for offscreen OpenGL; local runs can use their existing display.
# The basic render loop retains Qt scene graph allocations under LeakSanitizer.
# The threaded loop preserves OpenGL rendering and releases those allocations.
find_program(VIEWER_XVFB_RUN xvfb-run)
set(separator_runner)
if(VIEWER_XVFB_RUN)
  list(APPEND separator_runner "${VIEWER_XVFB_RUN}" -a)
endif()
foreach(theme dark light)
  foreach(scale 1 1.25 1.5 1.75 2)
    set(separator_test "viewer-menu-separators-${theme}-${scale}")
    add_test(NAME "${separator_test}" COMMAND ${separator_runner} ${viewer_bus_runner} $<TARGET_FILE:viewer-smoke>
      --gtest_filter=MenuLayout.SeparatorsRenderAsPhysicalHairlines)
    set_tests_properties("${separator_test}" PROPERTIES TIMEOUT 30 ENVIRONMENT
      "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=rhi;QSG_RHI_BACKEND=opengl;QSG_RENDER_LOOP=threaded;LIBGL_ALWAYS_SOFTWARE=1;QT_SCALE_FACTOR=${scale};HOLONIGHT_APPEARANCE_FILE=${CMAKE_SOURCE_DIR}/tests/fixtures/${theme}.toml;QML_IMPORT_PATH=${VIEWER_RUNTIME_QML_PATH};VIEWER_CAPTURE_PREFIX=${CMAKE_CURRENT_BINARY_DIR}/${separator_test}")
  endforeach()
endforeach()

if(VIEWER_HOST_RUNTIME_TESTS)
add_test(NAME viewer-fusion-controls COMMAND $<TARGET_FILE:viewer-smoke> --image-runtime "${VIEWER_TEST_RUNTIME}"
  --gtest_filter=Viewer.EmbeddedStyleSelection:Viewer.WindowAndKeyboard:MenuLayout.OrderLabelsShortcutsAndDisabledColors:ShortcutHelpPopup.*:ImageInformationPopup.*)
set_tests_properties(viewer-fusion-controls PROPERTIES TIMEOUT 60 ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QT_QUICK_CONTROLS_STYLE=Fusion;QML_IMPORT_PATH=${VIEWER_RUNTIME_QML_PATH}")

endif()

add_test(NAME viewer-clipboard-persistence-runner COMMAND ${Python3_EXECUTABLE}
  "${CMAKE_SOURCE_DIR}/scripts/check-clipboard-persistence.py")

add_test(NAME viewer-performance-comparison COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/check-compare-performance.py")

if(VIEWER_ENABLE_SANITIZERS)
  get_property(viewer_tests DIRECTORY PROPERTY TESTS)
  foreach(test IN LISTS viewer_tests)
    get_property(timeout TEST "${test}" PROPERTY TIMEOUT)
    if(timeout)
      math(EXPR timeout "${timeout} * 3")
      set_tests_properties("${test}" PROPERTIES TIMEOUT "${timeout}")
    endif()
  endforeach()
endif()

if(VIEWER_HOST_RUNTIME_TESTS)
add_test(NAME viewer-header-title COMMAND $<TARGET_FILE:viewer-smoke> --image-runtime "${VIEWER_TEST_RUNTIME}"
  --gtest_filter=ViewerHeader.*:ViewerPreferences.*)
set_tests_properties(viewer-header-title PROPERTIES TIMEOUT 30 ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QML_IMPORT_PATH=${VIEWER_RUNTIME_QML_PATH}")

endif()

add_test(NAME viewer-test-lanes COMMAND ${Python3_EXECUTABLE} "${PROJECT_SOURCE_DIR}/scripts/check-test-lane.py")
