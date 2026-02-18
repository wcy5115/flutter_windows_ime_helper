cmake_minimum_required(VERSION 3.14)
set(PROJECT_NAME "flutter_windows_ime_helper")
project(${PROJECT_NAME} LANGUAGES CXX)

# 强制使用 C++17（需要 std::get_if、结构化绑定等特性）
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

target_include_directories(${PLUGIN_NAME} INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_link_libraries(${PLUGIN_NAME} PRIVATE
  flutter
  flutter_wrapper_plugin
  Comctl32   # SetWindowSubclass / DefSubclassProc / RemoveWindowSubclass
  Imm32      # IME 相关 API（备用）
)

set(flutter_windows_ime_helper_bundled_libraries
  ""
  PARENT_SCOPE
)
