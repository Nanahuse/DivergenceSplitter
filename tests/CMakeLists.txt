include(GoogleTest)

add_library(divergencesplitter_test_support INTERFACE)
target_include_directories(divergencesplitter_test_support INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/support"
)

add_executable(divergencesplitter_tests
    capture/camera_tests.cpp
    capture/ndi_tests.cpp
    core/condition_tests.cpp
    core/detector_tests.cpp
    core/frame_cache_tests.cpp
    core/normalizer_tests.cpp
    core/scenario_loader_tests.cpp
    integration/recorded_pipeline_tests.cpp
    runtime/evaluation_history_tests.cpp
    runtime/instance_runtime_tests.cpp
    runtime/logging_tests.cpp
    runtime/configuration_codec_tests.cpp
    runtime/profile_tests.cpp
    runtime/scenario_runtime_tests.cpp
    support/test_support.cpp
)
target_compile_features(divergencesplitter_tests PRIVATE cxx_std_23)
target_include_directories(divergencesplitter_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/libs/capture/src"
)
target_include_directories(divergencesplitter_tests SYSTEM PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/ndi/include"
)
if(WIN32)
    target_compile_definitions(divergencesplitter_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
target_link_libraries(divergencesplitter_tests
    PRIVATE
        divergencesplitter::runtime
        divergencesplitter_test_support
        opencv_videoio
        GTest::gtest_main
)
gtest_discover_tests(divergencesplitter_tests)

# Four groups of five fresh processes cover decoder startup 20 times.
foreach(group RANGE 1 4)
    add_test(NAME recorded_pipeline_repeat_${group} COMMAND "${CMAKE_COMMAND}"
        "-DTEST_EXECUTABLE=$<TARGET_FILE:divergencesplitter_tests>"
        "-DGROUP=${group}"
        -P "${CMAKE_CURRENT_LIST_DIR}/integration/repeat_recorded_pipeline.cmake")
    set_tests_properties(recorded_pipeline_repeat_${group} PROPERTIES
        TIMEOUT 180 LABELS "recording;regression")
endforeach()

add_executable(divergencesplitter_scenario_editor_tests
    scenario-editor/scenario_editor_definition_lifecycle_tests.cpp
    scenario-editor/scenario_editor_definition_usage_tests.cpp
    scenario-editor/scenario_editor_import_export_tests.cpp
    scenario-editor/scenario_editor_limits_tests.cpp
    scenario-editor/scenario_editor_parameter_tests.cpp
    scenario-editor/scenario_editor_rules_tests.cpp
    scenario-editor/scenario_editor_shared_definitions_tests.cpp
    scenario-editor/scenario_editor_state_tests.cpp
)
target_compile_features(divergencesplitter_scenario_editor_tests PRIVATE cxx_std_23)
target_link_libraries(divergencesplitter_scenario_editor_tests
    PRIVATE
        divergencesplitter::scenario_editor
        divergencesplitter_test_support
        GTest::gtest_main
)
gtest_discover_tests(divergencesplitter_scenario_editor_tests)

add_executable(divergencesplitter_scenario_v2_tests core/scenario_v2_tests.cpp)
target_compile_features(divergencesplitter_scenario_v2_tests PRIVATE cxx_std_23)
target_link_libraries(divergencesplitter_scenario_v2_tests
    PRIVATE
        divergencesplitter::core
        divergencesplitter_test_support
        GTest::gtest_main
)
gtest_discover_tests(divergencesplitter_scenario_v2_tests)

add_executable(divergencesplitter_scenario_workspace_tests scenario-editor/scenario_workspace_tests.cpp)
target_compile_features(divergencesplitter_scenario_workspace_tests PRIVATE cxx_std_23)
target_link_libraries(divergencesplitter_scenario_workspace_tests
    PRIVATE
        divergencesplitter::scenario_editor
        divergencesplitter_test_support
        GTest::gtest_main
)
gtest_discover_tests(divergencesplitter_scenario_workspace_tests)

add_executable(divergencesplitter_scenario_builder_tests
    scenario-editor/scenario_builder_application_lifecycle_tests.cpp
    scenario-editor/scenario_builder_bridge_protocol_tests.cpp
    scenario-editor/scenario_builder_workspace_asset_tests.cpp
    ${PROJECT_SOURCE_DIR}/apps/scenario-builder/native/image_data_url.cpp
    ${PROJECT_SOURCE_DIR}/apps/scenario-builder/native/scenario_builder_application.cpp
    ${PROJECT_SOURCE_DIR}/apps/scenario-builder/native/scenario_builder_bridge.cpp
)
target_compile_features(divergencesplitter_scenario_builder_tests PRIVATE cxx_std_23)
target_include_directories(divergencesplitter_scenario_builder_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/apps/scenario-builder/native"
)
target_link_libraries(divergencesplitter_scenario_builder_tests
    PRIVATE
        divergencesplitter::scenario_editor
        divergencesplitter_test_support
        GTest::gtest_main
)
if(WIN32)
    target_link_libraries(divergencesplitter_scenario_builder_tests PRIVATE advapi32)
endif()
gtest_discover_tests(divergencesplitter_scenario_builder_tests)

add_dependencies(divergencesplitter_scenario_editor_tests divergencesplitter_scenario_builder_tests)

add_executable(divergencesplitter_ndi_loopback_tests integration/ndi_loopback_tests.cpp)
target_include_directories(divergencesplitter_ndi_loopback_tests SYSTEM PRIVATE
    "${PROJECT_SOURCE_DIR}/third_party/ndi/include")
target_compile_definitions(divergencesplitter_ndi_loopback_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(divergencesplitter_ndi_loopback_tests PRIVATE divergencesplitter::runtime GTest::gtest_main)
add_test(NAME ndi_sdk_loopback COMMAND divergencesplitter_ndi_loopback_tests)
set_tests_properties(ndi_sdk_loopback PROPERTIES
    TIMEOUT 90
    LABELS "ndi;integration"
    SKIP_REGULAR_EXPRESSION "\\[  SKIPPED \\]"
)

if(DIVERGENCESPLITTER_BUILD_TESTHOST_TESTS)
    add_executable(divergencesplitter_testhost_tests integration/testhost_tests.cpp)
    target_compile_features(divergencesplitter_testhost_tests PRIVATE cxx_std_23)
    target_link_libraries(divergencesplitter_testhost_tests
        PRIVATE
            divergencesplitter::runtime
            opencv_videoio
            GTest::gtest_main
    )
    # tools/run_testhost.py runs this executable with a live TestHost.
endif()

if(DIVERGENCESPLITTER_BUILD_UI)
    add_executable(divergencesplitter_ui_tests
        ui/ui_model_tests.cpp
        ui/history_plot_tests.cpp
        ui/profile_page_tests.cpp
        ui/profile_workflow_tests.cpp
        ui/scoped_imgui_context.hpp
    )
    target_compile_features(divergencesplitter_ui_tests PRIVATE cxx_std_23)
    target_link_libraries(divergencesplitter_ui_tests
        PRIVATE
            divergencesplitter::ui
            divergencesplitter_imgui
            divergencesplitter_implot
            divergencesplitter_test_support
            GTest::gtest_main
    )
    target_include_directories(divergencesplitter_ui_tests PRIVATE "${PROJECT_SOURCE_DIR}/apps/divergencesplitter/src/ui")
    gtest_discover_tests(divergencesplitter_ui_tests)

    add_executable(divergencesplitter_monitor_model_tests
        ui/monitor_model_tests.cpp
    )
    target_compile_features(divergencesplitter_monitor_model_tests PRIVATE cxx_std_23)
    target_link_libraries(divergencesplitter_monitor_model_tests
        PRIVATE
            divergencesplitter::ui
            GTest::gtest_main
    )
    target_include_directories(divergencesplitter_monitor_model_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/apps/divergencesplitter/src/ui")
    gtest_discover_tests(divergencesplitter_monitor_model_tests)

    add_executable(divergencesplitter_history_plot_model_tests
        ui/history_plot_model_tests.cpp
    )
    target_compile_features(divergencesplitter_history_plot_model_tests PRIVATE cxx_std_23)
    target_link_libraries(divergencesplitter_history_plot_model_tests
        PRIVATE
            divergencesplitter::history_plot_model
            GTest::gtest_main
    )
    target_include_directories(divergencesplitter_history_plot_model_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/apps/divergencesplitter/src/ui")
    gtest_discover_tests(divergencesplitter_history_plot_model_tests)
endif()
