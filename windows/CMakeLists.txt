cmake_minimum_required(VERSION 3.14)
set(PROJECT_NAME "flutter_windows_ime_helper")
project(${PROJECT_NAME} LANGUAGES CXX)

# Require C++17 for std::get_if, structured bindings, etc.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(PLUGIN_NAME "flutter_windows_ime_helper_plugin")

add_library(${PLUGIN_NAME} SHARED
  "flutter_windows_ime_helper_plugin.cpp"
)

apply_standard_settings(${PLUGIN_NAME})

set_target_properties(${PLUGIN_NAME} PROPERTIES
  CXX_VISIBILITY_PRESET hidden
)

target_compile_definitions(${PLUGIN_NAME} PRIVATE FLUTTER_PLUGIN_IMPL)

# Tell MSVC to read source files as UTF-8
target_compile_options(${PLUGIN_NAME} PRIVATE /utf-8)

target_include_directories(${PLUGIN_NAME} INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(${PLUGIN_NAME} PRIVATE
  flutter
  flutter_wrapper_plugin
  Comctl32
  Imm32
)

set(flutter_windows_ime_helper_bundled_libraries
  ""
  PARENT_SCOPE
)
