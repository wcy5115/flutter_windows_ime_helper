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
  // SetWindowSubclass 的唯一 ID，用 "imeh" 的 ASCII 值拼成
  static constexpr UINT_PTR kSubclassId = 0x696d6568u;

  HWND hwnd_;

  // key: composing 区域内字符偏移（0-based，对应 IMECHARPOSITION.dwCharPos）
  // value: 该字符的屏幕绝对坐标矩形（物理像素）
  std::map<int, RECT> char_rect_cache_;

  // Win32 窗口子类化回调，拦截 WM_IME_REQUEST
  static LRESULT CALLBACK SubclassProc(HWND hwnd, UINT msg, WPARAM wp,
                                       LPARAM lp, UINT_PTR uIdSubclass,
                                       DWORD_PTR dwRefData);

  void HandleMethodCall(
      const flutter::MethodCall<flutter::EncodableValue>& method_call,
      std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result);

  // 接收 Dart 推送的字符坐标，换算后存入 char_rect_cache_
  void UpdateCharPositions(const flutter::EncodableMap& positions);

  // composing 结束时清空缓存
  void ClearCharPositions();
};

}  // namespace flutter_windows_ime_helper

#endif  // FLUTTER_PLUGIN_FLUTTER_WINDOWS_IME_HELPER_PLUGIN_H_
