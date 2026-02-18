#include "flutter_windows_ime_helper_plugin.h"

#include <commctrl.h>
#include <imm.h>
#include <windows.h>

#include <flutter/method_channel.h>
#include <flutter/plugin_registrar_windows.h>
#include <flutter/standard_method_codec.h>

#include <stdexcept>
#include <string>

// 链接所需系统库
#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Imm32.lib")

namespace flutter_windows_ime_helper {

// static
void FlutterWindowsImeHelperPlugin::RegisterWithRegistrar(
    flutter::PluginRegistrarWindows* registrar) {
  // 获取 Flutter 视图的 HWND
  // 这是接收键盘和 IME 消息的子窗口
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

  registrar->AddPlugin(std::move(plugin));
}

FlutterWindowsImeHelperPlugin::FlutterWindowsImeHelperPlugin(HWND hwnd)
    : hwnd_(hwnd) {
  // 将 SubclassProc 插入到 Flutter 窗口的消息处理链中
  // dwRefData 传入 this 指针，SubclassProc 用它访问 char_rect_cache_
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

  if (msg == WM_IME_REQUEST && wp == IMR_QUERYCHARPOSITION) {
    auto* cp = reinterpret_cast<IMECHARPOSITION*>(lp);

    // 检查结构体大小，防止旧版 IME 传入不完整的结构
    if (cp && cp->dwSize >= sizeof(IMECHARPOSITION)) {
      auto it =
          plugin->char_rect_cache_.find(static_cast<int>(cp->dwCharPos));

      if (it != plugin->char_rect_cache_.end()) {
        const RECT& r = it->second;

        // 字符左上角的屏幕绝对坐标
        cp->pt = {r.left, r.top};

        // 行高
        cp->cLineHeight = static_cast<UINT>(r.bottom - r.top);

        // 文档区域：Flutter 窗口整个客户区的屏幕坐标
        // 搜狗用此判断候选框是否超出文档边界
        RECT doc;
        ::GetClientRect(hwnd, &doc);
        ::MapWindowPoints(hwnd, nullptr,
                          reinterpret_cast<LPPOINT>(&doc), 2);
        cp->rcDocument = doc;

        // 返回 TRUE 告知 Windows 此消息已被处理
        return TRUE;
      }
      // 缓存中没有对应字符（通常是第一帧还未建立缓存）
      // 返回 FALSE（通过 DefSubclassProc），让 Flutter 原有逻辑兜底
    }
  }

  // 非 IMR_QUERYCHARPOSITION 消息，或缓存未命中：交给消息链下一个处理者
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
  char_rect_cache_.clear();

  // 当前窗口的 DPI 缩放比
  // 100% 缩放 = 96 DPI，150% = 144 DPI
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

    // 从 map 中读取一个 double 字段，缺失时返回 0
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

    // 步骤一：Flutter 逻辑像素 → 窗口物理像素（乘以 DPI 缩放）
    POINT top_left = {
        static_cast<LONG>(x * scale),
        static_cast<LONG>(y * scale),
    };
    POINT bottom_right = {
        static_cast<LONG>((x + w) * scale),
        static_cast<LONG>((y + h) * scale),
    };

    // 步骤二：窗口客户区坐标 → 屏幕绝对坐标
    ::ClientToScreen(hwnd_, &top_left);
    ::ClientToScreen(hwnd_, &bottom_right);

    char_rect_cache_[idx] = {
        top_left.x,     // left
        top_left.y,     // top
        bottom_right.x, // right
        bottom_right.y, // bottom
    };
  }
}

void FlutterWindowsImeHelperPlugin::ClearCharPositions() {
  char_rect_cache_.clear();
}

}  // namespace flutter_windows_ime_helper
