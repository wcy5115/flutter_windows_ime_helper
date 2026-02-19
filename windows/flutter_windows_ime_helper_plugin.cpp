#include "flutter_windows_ime_helper_plugin.h"
#include "include/flutter_windows_ime_helper/flutter_windows_ime_helper_plugin.h"

#include <commctrl.h>
#include <imm.h>
#include <windows.h>

#include <flutter/method_channel.h>
#include <flutter/plugin_registrar_windows.h>
#include <flutter/standard_method_codec.h>

#include <stdexcept>
#include <string>
#include <fstream>
#include <sstream>

// Diagnostic log – written to C:\ime_debug.txt
static void ImeLog(const char* fmt, ...) {
  char buf[512];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  std::ofstream f("C:\\Users\\wcy51\\Desktop\\ime_debug.txt", std::ios::app);
  f << buf << "\n";
}

#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Imm32.lib")

namespace flutter_windows_ime_helper {

// static
void FlutterWindowsImeHelperPlugin::RegisterWithRegistrar(
    flutter::PluginRegistrarWindows* registrar) {
  // GetNativeWindow() returns the Flutter child HWND that receives IME messages
  HWND hwnd = registrar->GetView()->GetNativeWindow();

  auto plugin = std::make_unique<FlutterWindowsImeHelperPlugin>(hwnd);

  auto channel =
      std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
          registrar->messenger(),
          "flutter_windows_ime_helper",
          &flutter::StandardMethodCodec::GetInstance());

  auto* plugin_ptr = plugin.get();
  channel->SetMethodCallHandler(
      [plugin_ptr](const auto& call, auto result) {
        plugin_ptr->HandleMethodCall(call, std::move(result));
      });

  // Move channel ownership into the plugin so it stays alive.
  plugin_ptr->channel_ = std::move(channel);

  registrar->AddPlugin(std::move(plugin));
}

FlutterWindowsImeHelperPlugin::FlutterWindowsImeHelperPlugin(HWND hwnd)
    : hwnd_(hwnd) {
  // Insert SubclassProc into the Flutter window's message chain.
  // dwRefData carries `this` so SubclassProc can access char_rect_cache_.
  ::SetWindowSubclass(hwnd_, &FlutterWindowsImeHelperPlugin::SubclassProc,
                      kSubclassId,
                      reinterpret_cast<DWORD_PTR>(this));
}

FlutterWindowsImeHelperPlugin::~FlutterWindowsImeHelperPlugin() {
  if (hwnd_) {
    ::RemoveWindowSubclass(hwnd_,
                           &FlutterWindowsImeHelperPlugin::SubclassProc,
                           kSubclassId);
  }
}

// static
LRESULT CALLBACK FlutterWindowsImeHelperPlugin::SubclassProc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
    UINT_PTR /*uIdSubclass*/, DWORD_PTR dwRefData) {
  auto* plugin =
      reinterpret_cast<FlutterWindowsImeHelperPlugin*>(dwRefData);

  // 组字开始：快照当前缓存中的光标坐标作为锚点。
  // 后续 composing 区扩展时锚点不变，候选框固定在第一个字母处。
  if (msg == WM_IME_STARTCOMPOSITION) {
    plugin->is_composing_ = true;
    if (!plugin->char_rect_cache_.empty()) {
      const RECT& r = plugin->char_rect_cache_.begin()->second;
      plugin->composing_anchor_ = {r.left, r.top};
      ImeLog("WM_IME_STARTCOMPOSITION anchor=(%ld,%ld)", r.left, r.top);
    } else {
      // 缓存还没有数据（极少数情况），用系统光标兜底
      POINT caret = {};
      if (::GetCaretPos(&caret)) {
        ::ClientToScreen(hwnd, &caret);
        plugin->composing_anchor_ = caret;
      }
      ImeLog("WM_IME_STARTCOMPOSITION anchor fallback=(%ld,%ld)",
             plugin->composing_anchor_.x, plugin->composing_anchor_.y);
    }
  }

  // 组字结束：清除锚点
  if (msg == WM_IME_ENDCOMPOSITION) {
    plugin->is_composing_ = false;
    plugin->composing_anchor_ = {};
    ImeLog("WM_IME_ENDCOMPOSITION anchor cleared");
  }

  if (msg == WM_IME_REQUEST && wp == IMR_QUERYCHARPOSITION) {
    auto* cp = reinterpret_cast<IMECHARPOSITION*>(lp);

    // Guard against older IMEs passing an undersized struct
    if (cp && cp->dwSize >= sizeof(IMECHARPOSITION)) {
      // Document area: Flutter window client rect in screen coordinates.
      RECT doc;
      ::GetClientRect(hwnd, &doc);
      ::MapWindowPoints(hwnd, nullptr,
                        reinterpret_cast<LPPOINT>(&doc), 2);

      ImeLog("IMR_QUERYCHARPOSITION dwCharPos=%u cacheSize=%d composing=%d",
             (unsigned)cp->dwCharPos,
             (int)plugin->char_rect_cache_.size(),
             (int)plugin->is_composing_);

      // 组字期间：返回锚点坐标，行高从缓存取。
      // 这样候选框固定在 composing 起始处，不随输入增多而漂移。
      if (plugin->is_composing_ &&
          (plugin->composing_anchor_.x != 0 || plugin->composing_anchor_.y != 0)) {
        UINT lineHeight = 20;
        if (!plugin->char_rect_cache_.empty()) {
          const RECT& r = plugin->char_rect_cache_.begin()->second;
          lineHeight = static_cast<UINT>(r.bottom - r.top);
        }
        cp->pt = plugin->composing_anchor_;
        cp->cLineHeight = lineHeight;
        cp->rcDocument = doc;
        ImeLog("  -> ANCHOR pt=(%ld,%ld) h=%u",
               plugin->composing_anchor_.x, plugin->composing_anchor_.y, lineHeight);
        return TRUE;
      }

      // 非组字期间（或锚点尚未建立）：从缓存查精确位置
      auto it = plugin->char_rect_cache_.find(static_cast<int>(cp->dwCharPos));
      if (it != plugin->char_rect_cache_.end()) {
        const RECT& r = it->second;
        cp->pt = {r.left, r.top};
        cp->cLineHeight = static_cast<UINT>(r.bottom - r.top);
        cp->rcDocument = doc;
        ImeLog("  -> CACHE HIT pt=(%ld,%ld) h=%u", r.left, r.top, cp->cLineHeight);
        return TRUE;
      }

      if (!plugin->char_rect_cache_.empty()) {
        const RECT& latestR = plugin->char_rect_cache_.rbegin()->second;
        cp->pt = {latestR.left, latestR.top};
        cp->cLineHeight = static_cast<UINT>(latestR.bottom - latestR.top);
        cp->rcDocument = doc;
        ImeLog("  -> CACHE LATEST pt=(%ld,%ld)", latestR.left, latestR.top);
        return TRUE;
      }

      POINT caret = {};
      if (::GetCaretPos(&caret)) {
        ::ClientToScreen(hwnd, &caret);
        cp->pt = caret;
        cp->cLineHeight = 20;
        cp->rcDocument = doc;
        ImeLog("  -> CARET FALLBACK pt=(%ld,%ld)", caret.x, caret.y);
        return TRUE;
      }
      ImeLog("  -> NO FALLBACK, pass through");
      // fall through
    }
  }

  // All other messages: pass to the next handler in the subclass chain
  return ::DefSubclassProc(hwnd, msg, wp, lp);
}

void FlutterWindowsImeHelperPlugin::HandleMethodCall(
    const flutter::MethodCall<flutter::EncodableValue>& method_call,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  const auto& method = method_call.method_name();

  if (method == "updateCharPositions") {
    const auto* args =
        std::get_if<flutter::EncodableMap>(method_call.arguments());
    if (args) {
      UpdateCharPositions(*args);
      result->Success();
    } else {
      result->Error("INVALID_ARGS", "Expected EncodableMap");
    }
  } else if (method == "clearCharPositions") {
    ClearCharPositions();
    result->Success();
  } else {
    result->NotImplemented();
  }
}

void FlutterWindowsImeHelperPlugin::UpdateCharPositions(
    const flutter::EncodableMap& positions) {
  ImeLog("UpdateCharPositions called, entries=%d", (int)positions.size());
  char_rect_cache_.clear();

  // DPI scale: 100% = 96 DPI, 150% = 144 DPI
  const UINT dpi = ::GetDpiForWindow(hwnd_);
  const float scale = static_cast<float>(dpi) / 96.0f;

  for (const auto& [key, value] : positions) {
    const auto* key_str = std::get_if<std::string>(&key);
    const auto* rect_map = std::get_if<flutter::EncodableMap>(&value);
    if (!key_str || !rect_map) continue;

    int idx = 0;
    try {
      idx = std::stoi(*key_str);
    } catch (const std::exception&) {
      continue;
    }

    auto get_double = [&](const std::string& k) -> double {
      auto it = rect_map->find(flutter::EncodableValue(k));
      if (it == rect_map->end()) return 0.0;
      const auto* v = std::get_if<double>(&it->second);
      return v ? *v : 0.0;
    };

    const double x = get_double("x");
    const double y = get_double("y");
    const double w = get_double("w");
    const double h = get_double("h");

    // Step 1: Flutter logical pixels -> window physical pixels
    POINT top_left     = {static_cast<LONG>(x * scale),
                          static_cast<LONG>(y * scale)};
    POINT bottom_right = {static_cast<LONG>((x + w) * scale),
                          static_cast<LONG>((y + h) * scale)};

    // Step 2: window client coordinates -> screen absolute coordinates
    ::ClientToScreen(hwnd_, &top_left);
    ::ClientToScreen(hwnd_, &bottom_right);

    char_rect_cache_[idx] = {
        top_left.x,      // left
        top_left.y,      // top
        bottom_right.x,  // right
        bottom_right.y,  // bottom
    };
  }
}

void FlutterWindowsImeHelperPlugin::ClearCharPositions() {
  ImeLog("ClearCharPositions called");
  char_rect_cache_.clear();
}

}  // namespace flutter_windows_ime_helper

extern "C" __declspec(dllexport) void FlutterWindowsImeHelperPluginRegisterWithRegistrar(
    FlutterDesktopPluginRegistrarRef registrar) {
  // PluginRegistrarWindows wraps the C registrar ref.
  // It is intentionally leaked: it lives for the application lifetime,
  // holding the plugin instance via AddPlugin().
  auto* registrar_wrapper = new flutter::PluginRegistrarWindows(registrar);
  flutter_windows_ime_helper::FlutterWindowsImeHelperPlugin::
      RegisterWithRegistrar(registrar_wrapper);
}
