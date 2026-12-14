cmake_minimum_required(VERSION 3.22)

project(pkConv VERSION 0.1.1 LANGUAGES C CXX)

enable_testing()
add_subdirectory(../JUCE JUCE)

juce_add_plugin(pkConv
    COMPANY_NAME "pk"
    BUNDLE_ID "com.petekellock.pkconv"
    PLUGIN_VERSION "${PROJECT_VERSION}"
    PLUGIN_MANUFACTURER_CODE Pkll
    PLUGIN_CODE PkC1
    FORMATS VST3
    PRODUCT_NAME "pkConv"
    DESCRIPTION "Twin Convolver"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
)
juce_generate_juce_header(pkConv)

target_compile_features(pkConv PRIVATE cxx_std_17)
target_sources(pkConv PRIVATE PluginProcessor.cpp PluginEditor.cpp)
target_compile_definitions(pkConv PUBLIC JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(pkConv
    PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags
           juce::juce_recommended_warning_flags)

set(PKCONV_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${PKCONV_GENERATED_DIR}")
string(TIMESTAMP PKCONV_BUILD_TIMESTAMP "%Y-%m-%d %H:%M:%S")
configure_file(cmake/BuildTimestamp.h.in "${PKCONV_GENERATED_DIR}/BuildTimestamp.h" @ONLY)
target_include_directories(pkConv PRIVATE "${PKCONV_GENERATED_DIR}")

add_custom_target(pkConv_update_build_timestamp
    COMMAND "${CMAKE_COMMAND}" -E env "TZ=Asia/Singapore"
            "${CMAKE_COMMAND}"
            "-DOUTPUT_FILE=${PKCONV_GENERATED_DIR}/BuildTimestamp.h"
            "-DPROJECT_VERSION=${PROJECT_VERSION}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/UpdateBuildTimestamp.cmake"
    BYPRODUCTS "${PKCONV_GENERATED_DIR}/BuildTimestamp.h" VERBATIM)
add_dependencies(pkConv pkConv_update_build_timestamp)

add_executable(pkConv_processor_tests tests/ProcessorTests.cpp)
target_compile_features(pkConv_processor_tests PRIVATE cxx_std_17)
target_include_directories(pkConv_processor_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}/pkConv_artefacts/JuceLibraryCode")
target_compile_definitions(pkConv_processor_tests PRIVATE
    PKCONV_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-assets")
target_link_libraries(pkConv_processor_tests PRIVATE pkConv juce::juce_audio_utils)
add_dependencies(pkConv_processor_tests pkConv_VST3)
add_test(NAME pkConv_processor_tests COMMAND pkConv_processor_tests)

if(APPLE)
    add_custom_command(TARGET pkConv_VST3 POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:pkConv_VST3>"
        VERBATIM)
endif()
