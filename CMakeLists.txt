cmake_minimum_required(VERSION 3.22)
project(BreakIt VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 20)

include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 9.0.7
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(BreakIt
    FORMATS VST3
    PRODUCT_NAME "BREAK IT"
    COMPANY_NAME "BreakIt"
    PLUGIN_MANUFACTURER_CODE Brkt
    PLUGIN_CODE Brk1
    VST3_CATEGORIES Fx)

juce_add_binary_data(Skin SOURCES Resources/skin.jpg)
target_sources(BreakIt PRIVATE Source/Plugin.cpp)
target_compile_definitions(BreakIt PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(BreakIt
    PRIVATE Skin juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags)
