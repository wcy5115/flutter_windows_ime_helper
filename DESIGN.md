# flutter_windows_ime_helper

> 修复 Flutter Windows 上搜狗等第三方输入法候选框位置严重错误的问题。

---

## 一、问题背景

### 现象

在 Flutter Windows 桌面应用中，使用搜狗输入法、微信输入法等第三方 IME 时，候选词窗口的位置经常出现严重错误——不是跑到屏幕角落，就是停留在上一次光标的位置，完全跟不上实际输入位置。

使用 Windows 自带的微软拼音输入法则基本正常。

### 根本原因

Windows IME 有两种方式获取光标位置：

| 方式 | API | 谁在用 |
|------|-----|--------|
| 路线 A | `ImmSetCandidateWindow` / `SetCaretPos` | 微软拼音（被动接收）|
| 路线 B | `WM_IME_REQUEST + IMR_QUERYCHARPOSITION` | 搜狗、微信输入法（主动查询）|

路线 B 是 Windows 提供的标准精确查询机制：IME 向应用发送 `WM_IME_REQUEST` 消息，`wParam = IMR_QUERYCHARPOSITION`，应用填写 `IMECHARPOSITION` 结构体（包含指定字符的屏幕坐标），返回 `TRUE`。

**Flutter engine 的 `OnImeRequest` 函数是空的：**

```cpp
// flutter/engine: shell/platform/windows/flutter_window.cc
void FlutterWindow::OnImeRequest(UINT const message,
                                 WPARAM const wparam,
                                 LPARAM const lparam) {
  // TODO(cbracken): Handle IMR_RECONVERTSTRING, IMR_DOCUMENTFEED,
  // and IMR_QUERYCHARPOSITION messages.
  // https://github.com/flutter/flutter/issues/74547
}
```

这个 TODO 对应的 issue #74547 已经开了很久，至今未实现。

搜狗收不到任何回答，于是用自己的备用逻辑定位候选框，结果严重错误。

### 为什么不直接修 Flutter engine

正确实现 `IMR_QUERYCHARPOSITION` 需要**同步**返回指定字符的屏幕坐标，但：

- 字符位置由 Dart VM 线程中的 `RenderEditable` 计算
- Win32 消息处理在 Platform 线程
- 两者之间只有异步 Platform Channel

这是架构性冲突。完整修复需要在 Dart 层、Channel 层、C++ 层三处重新设计数据管道，相当于重写整个 Windows 文字输入架构（参考 Chromium 的 `TSFTextStore` + 布局缓存机制）。

---

## 二、解决方案

### 核心思路

**不修改 Flutter engine，从外部劫持 Win32 消息。**

1. 使用 `SetWindowSubclass` API 拦截 Flutter 窗口的 Win32 消息
2. Dart 层每帧将当前光标坐标通过 `MethodChannel` 推给 C++ 插件
3. 插件在 C++ 侧维护坐标缓存，并在组字开始时快照锚点
4. 当 IME 发来 `IMR_QUERYCHARPOSITION` 时，从缓存同步读取并返回

```
Dart 层（每帧回调）
  光标位置 → getLocalRectForCaret → MethodChannel 推送
                                             │
                                             ▼
                                    C++ 插件（char_rect_cache_）
                                             │
                       ┌─────────────────────┤
                       │                     │
              WM_IME_STARTCOMPOSITION   WM_IME_REQUEST (IMR_QUERYCHARPOSITION)
              快照缓存坐标为锚点         组字中 → 返回锚点
              （composing 起始处）       非组字 → 返回缓存/fallback
                       │                     │
                       └──────────┬──────────┘
                                  ▼
                         IME 候选框位置正确 ✓
```

### 为什么这个方案可行

| 约束 | 解法 |
|------|------|
| `IMR_QUERYCHARPOSITION` 需要同步返回 | 查本地内存缓存，无任何 IO |
| 字符坐标在 Dart 层 | Dart **每帧主动推送**，C++ 被动缓存 |
| 不能修改 Flutter engine | `SetWindowSubclass` 从外部无侵入注入 |
| 微软输入法候选框锚点需固定 | `WM_IME_STARTCOMPOSITION` 时快照光标坐标 |

### 为什么不用 `TextEditingValue.composing`

Flutter Windows 平台上，`TextEditingValue.composing` 始终为 `TextRange(-1, -1)`。Flutter 的 Windows 文字输入插件不向 Dart 层传递组字范围，只更新文本内容和光标位置。因此无法依赖 `composing` 字段，改为每帧直接推送光标位置。

---

## 三、数据流详解

### 3.1 Dart 层：计算并推送光标坐标

**触发时机**：每帧（`_schedulePeriodicPostFrameCallbacks`），有文字输入连接时执行。

**计算过程**：

```
RenderEditable.getLocalRectForCaret(TextPosition(offset: cursorOffset))
  → 返回光标所在位置的 Rect（RenderEditable 局部坐标系，逻辑像素）

RenderEditable.getTransformTo(null)
  → 返回从 RenderEditable 局部坐标到 Flutter 根坐标的 Matrix4

MatrixUtils.transformPoint(transform, rect.topLeft)
  → 得到光标在 Flutter 根坐标系的坐标
  → 单位：逻辑像素，原点：Flutter 窗口左上角
```

通过 `MethodChannel('flutter_windows_ime_helper')` 发送：

```dart
{
  "0": {"x": 100.0, "y": 200.0, "w": 2.0, "h": 20.0},
  // 只有 key="0"，表示光标位置
  // C++ 的 CACHE LATEST 逻辑保证任意 dwCharPos 查询都能命中
}
```

### 3.2 C++ 层：坐标换算

收到 Dart 推送后，进行两步换算：

```
Flutter 根坐标（逻辑像素，窗口相对）
        × GetDpiForWindow(hwnd) / 96.0f
─────────────────────────────────────→
物理像素（窗口客户区相对）
        ClientToScreen(hwnd, &point)
─────────────────────────────────────→
物理像素（屏幕绝对坐标）  ← IMECHARPOSITION.pt 需要的格式
```

存入 `std::map<int, RECT> char_rect_cache_`，key 为字符在 composing 区域内的偏移（0-based），与 `IMECHARPOSITION.dwCharPos` 直接对应。

### 3.3 SubclassProc：拦截并回答

拦截三类消息：

```cpp
// 组字开始：快照当前缓存坐标为锚点
if (msg == WM_IME_STARTCOMPOSITION) {
    is_composing_ = true;
    // char_rect_cache_["0"] 是 Dart 上一帧推来的光标位置
    // 此时 composing 尚未扩展，即为组字起始坐标
    composing_anchor_ = {char_rect_cache_[0].left, char_rect_cache_[0].top};
}

// 组字结束：清除锚点
if (msg == WM_IME_ENDCOMPOSITION) {
    is_composing_ = false;
    composing_anchor_ = {};
}

// IME 查询字符位置
if (msg == WM_IME_REQUEST && wp == IMR_QUERYCHARPOSITION) {
    if (is_composing_ && anchor有效) {
        // 返回锚点：候选框固定在 composing 起始处，不随输入右移
        cp->pt = composing_anchor_;
        return TRUE;
    }
    // 非组字：从缓存返回光标位置
    auto it = char_rect_cache_.find(cp->dwCharPos);
    if (it != char_rect_cache_.end()) {
        cp->pt = {it->second.left, it->second.top};
        return TRUE;
    }
    // CACHE LATEST：返回缓存中最后一条（任意 dwCharPos 都能命中光标位置）
    // fallback：GetCaretPos
}
```

---

## 四、边界情况

### 4.1 第一帧延迟

用户刚开始输入第一个字符时，Dart 侧还未渲染完毕，缓存为空。此时 `SubclassProc` 返回 `DefSubclassProc`（即 FALSE），搜狗回退到 `ImmSetCandidateWindow` 结果（Flutter 已有实现，位置可能略有偏差但不会严重错误）。一帧（约 16ms）后缓存建立，后续查询全部正确。

### 4.2 线程安全

`UpdateCharPositions`（MethodChannel 回调）和 `SubclassProc`（Win32 消息处理）都在 Platform 线程执行，天然串行，无需加锁。

### 4.3 缓存清理时机

Dart 层在文字输入连接关闭时（失焦）调用 `clearPositions()`，通知 C++ 清空 `char_rect_cache_`。组字锚点在每次 `WM_IME_ENDCOMPOSITION` 时自动清除，不依赖 Dart 主动通知。

### 4.4 DPI 变化（多显示器）

窗口在不同 DPI 的显示器之间移动时，`GetDpiForWindow` 会返回新值。由于每次 `UpdateCharPositions` 都重新调用 `GetDpiForWindow`，DPI 切换后第一次推送即自动适配，无需额外处理。

### 4.5 与其他 SubclassProc 共存

`SetWindowSubclass` 是链式结构，多个插件可以同时 subclass 同一个窗口，互不干扰。本插件只处理 `WM_IME_REQUEST + IMR_QUERYCHARPOSITION`，其余消息一律 `DefSubclassProc` 放行。

---

## 五、文件结构

```
flutter_windows_ime_helper/
│
├── DESIGN.md                          ← 本文档
├── README.md                          ← 使用说明（待写）
├── pubspec.yaml
│
├── lib/
│   └── flutter_windows_ime_helper.dart
│       ├── FlutterWindowsImeHelper    ← 插件入口
│       └── ImeAwareEditableText       ← 可选：封装好的 EditableText 替代品
│           （内部自动调用 _updateWindowsImeCharPositions）
│
└── windows/
    ├── CMakeLists.txt
    └── flutter_windows_ime_helper_plugin.cpp
        ├── RegisterWithRegistrar()    ← 获取 HWND，挂 SubclassProc
        ├── SubclassProc()             ← 拦截 WM_IME_REQUEST
        └── UpdateCharPositions()      ← 接收 Dart 坐标，换算后存缓存
```

---

## 六、使用方式（设计目标）

### 方式 A：直接替换 EditableText（最简单）

```dart
// pubspec.yaml
dependencies:
  flutter_windows_ime_helper: ^0.1.0

// 用法：把 TextField 替换成 ImeAwareTextField
// 或把 EditableText 替换成 ImeAwareEditableText
// 其余参数完全相同
import 'package:flutter_windows_ime_helper/flutter_windows_ime_helper.dart';

ImeAwareTextField(
  controller: _controller,
  maxLines: null,
  // ... 其他参数和 TextField 完全一致
)
```

### 方式 B：手动集成（用于自定义 EditableText）

```dart
// 在 _updateComposingRectIfNeeded 末尾添加
void _updateComposingRectIfNeeded() {
  // ... 原有逻辑 ...

  if (_value.selection.isValid) {
    FlutterWindowsImeHelper.updateCursorPosition(
      renderEditable,
      _value.selection.baseOffset.clamp(0, _value.text.length),
    );
  }
}

// 在 _closeInputConnectionIfNeeded 中添加清理
void _closeInputConnectionIfNeeded() {
  if (_hasInputConnection) {
    _textInputConnection!.close();
    // ...
    FlutterWindowsImeHelper.clearPositions();
  }
}
```

---

## 七、不在范围内的问题

以下问题**不**在本插件的修复范围内：

- `IMR_RECONVERTSTRING`：允许 IME 重新转换已确认的文字（较少见）
- `IMR_DOCUMENTFEED`：IME 请求周围文字上下文（部分 IME 用于预测）
- Linux / macOS IME 问题（完全不同的 IME 架构）
- Android / iOS IME 问题（Flutter 在移动端 IME 支持较完善）

---

## 八、参考资料

- [Flutter issue #74547](https://github.com/flutter/flutter/issues/74547) — IMR_QUERYCHARPOSITION 未实现
- [Flutter engine: flutter_window.cc](https://github.com/flutter/engine/blob/main/shell/platform/windows/flutter_window.cc) — OnImeRequest 空函数
- [Flutter engine: text_input_manager.cc](https://github.com/flutter/engine/blob/main/shell/platform/windows/text_input_manager.cc) — MoveImeWindow 现有实现
- [MSDN: WM_IME_REQUEST](https://learn.microsoft.com/en-us/windows/win32/intl/wm-ime-request)
- [MSDN: IMECHARPOSITION](https://learn.microsoft.com/en-us/windows/win32/api/imm/ns-imm-imecharposition)
- [MSDN: SetWindowSubclass](https://learn.microsoft.com/en-us/windows/win32/api/commctrl/nf-commctrl-setwindowsubclass)
- [Chromium TSFTextStore](https://source.chromium.org/chromium/chromium/src/+/main:ui/base/ime/win/tsf_text_store.cc) — Chrome 的完整 TSF 实现参考
