#ifndef FLUTTER_PLUGIN_FLUTTER_WINDOWS_IME_HELPER_PLUGIN_H_
#define FLUTTER_PLUGIN_FLUTTER_WINDOWS_IME_HELPER_PLUGIN_H_

#include <flutter/method_channel.h>
#include <flutter/plugin_registrar_windows.h>
#include <flutter/standard_method_codec.h>
#include <windows.h>

#include <map>
#include <memory>
#include <string>

namespace flutter_windows_ime_helper {

class FlutterWindowsImeHelperPlugin : public flutter::Plugin {
 public:
  static void RegisterWithRegistrar(
      flutter::PluginRegistrarWindows* registrar);

  explicit FlutterWindowsImeHelperPlugin(HWND hwnd);
  ~FlutterWindowsImeHelperPlugin() override;

  FlutterWindowsImeHelperPlugin(const FlutterWindowsImeHelperPlugin&) = delete;
  FlutterWindowsImeHelperPlugin& operator=(
      const FlutterWindowsImeHelperPlugin&) = delete;

 private:
  // Unique subclass ID, spelled "imeh" in ASCII
  static constexpr UINT_PTR kSubclassId = 0x696d6568u;

  HWND hwnd_;

  // Keeps the MethodChannel alive for the plugin's lifetime.
  // Must outlive all SetMethodCallHandler callbacks.
  std::unique_ptr<flutter::MethodChannel<flutter::EncodableValue>> channel_;

  // key:   character offset within composing range (0-based), maps to
  //        IMECHARPOSITION.dwCharPos
  // value: screen-absolute bounding rect of that character (physical pixels)
  std::map<int, RECT> char_rect_cache_;

  // 组字锚点：WM_IME_STARTCOMPOSITION 时从缓存快照的光标坐标。
  // 用于 IMR_QUERYCHARPOSITION 返回固定锚点，防止候选框随 composing
  // 区增长而右移（微软输入法）。
  bool is_composing_ = false;
  POINT composing_anchor_ = {};

  // Win32 window subclass proc - intercepts WM_IME_REQUEST
  static LRESULT CALLBACK SubclassProc(HWND hwnd, UINT msg, WPARAM wp,
                                       LPARAM lp, UINT_PTR uIdSubclass,
                                       DWORD_PTR dwRefData);

  void HandleMethodCall(
      const flutter::MethodCall<flutter::EncodableValue>& method_call,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);

  // Receives character rects pushed from Dart, converts and caches them
  void UpdateCharPositions(const flutter::EncodableMap& positions);

  // Clears cache when composing ends
  void ClearCharPositions();
};

}  // namespace flutter_windows_ime_helper

#endif  // FLUTTER_PLUGIN_FLUTTER_WINDOWS_IME_HELPER_PLUGIN_H_
