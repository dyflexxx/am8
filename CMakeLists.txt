cmake_minimum_required(VERSION 3.22)
project(AM8Vocal VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_OSX_ARCHITECTURES arm64)
set(CMAKE_OSX_DEPLOYMENT_TARGET 11.0)

include(FetchContent)
FetchContent_Declare(JUCE
  GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
  GIT_TAG 8.0.4
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(JUCE)

juce_add_plugin(AM8Vocal
  PRODUCT_NAME "AM8 Vocal"
  PLUGIN_MANUFACTURER_CODE Kyvc
  PLUGIN_CODE Am8v
  FORMATS AU)

target_sources(AM8Vocal PRIVATE Plugin.cpp)
target_compile_definitions(AM8Vocal PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(AM8Vocal
  PRIVATE juce::juce_audio_utils
  PUBLIC juce::juce_recommended_config_flags)
