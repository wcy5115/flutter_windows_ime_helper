# Flutter Windows IME 候选框定位问题：根因分析与引擎修复方案

> 旧版文档已归档：`archive/ENGINE_BUG.md`（问题分析初稿）、`archive/ENGINE_FIX.md`（已证伪的早期修复方案）

## 摘要

**核心结论：**

- Flutter Windows 引擎对 `WM_IME_REQUEST + IMR_QUERYCHARPOSITION` 的处理函数体为空，导致搜狗等第三方 IME 无法获得光标坐标，候选框位置严重错误。
- 早期方案（`archive/ENGINE_FIX.md`）试图从 HIMC 读坐标回答搜狗——**根本不可行**，因为 HIMC 里的数据在 Windows 平台上永远是文本第一个字符（offset=0）的位置，而非真实光标。
- 正确修复只需一件事：**在 Windows `TextInputPlugin` 里处理 `setCaretRect` 消息，用它回答 `IMR_QUERYCHARPOSITION`**。
- Dart 层每帧已经通过 `setCaretRect` 发送了正确的光标坐标（[Flutter issue #74547](https://github.com/flutter/flutter/issues/74547) 已开放多年），Windows 引擎从未实现接收端。

---

## 一、问题现象与背景

### 1.1 现象

Flutter Windows 桌面应用使用搜狗输入法、微信输入法等第三方 IME 时，候选词窗口的位置严重错误：或停在屏幕左上角，或停在上一次输入的位置，完全无法跟随光标移动。微软拼音输入法基本正常。

**受影响范围：**
- Flutter Windows 所有版本，所有使用搜狗、百度、微信等第三方 IME 的用户
- 不受影响：macOS / Linux / Android / iOS（不同的 IME 架构）
- 不受影响：微软拼音（使用路线 A，不发送 `IMR_QUERYCHARPOSITION`，见 §1.2）

### 1.2 IME 定位候选框的两条路

Windows IME 有两套机制定位候选框：

| 路线 | 机制 | 谁使用 |
|------|------|--------|
| 路线 A | `ImmSetCandidateWindow` / `SetCaretPos`（应用写入 HIMC，IME 被动读取） | 微软拼音 |
| 路线 B | `WM_IME_REQUEST + IMR_QUERYCHARPOSITION`（IME 向应用发消息主动查询） | 搜狗、微信输入法 |

路线 B 是 Windows 的精确查询协议：IME 发送 `WM_IME_REQUEST`（`wParam = IMR_QUERYCHARPOSITION`），应用将指定字符的屏幕坐标填入 `IMECHARPOSITION` 结构体后返回 `TRUE`。Flutter 的 `OnImeRequest()` 函数体为空（`flutter_window.cc:878`，含 TODO 注释），等于告诉搜狗"不知道光标在哪"。

这解释了为什么**微软拼音正常而搜狗不行**：微软拼音走路线 A（读 HIMC），搜狗走路线 B（主动查询），而 Flutter 对路线 B 的回答是空实现。

### 1.3 本插件的工作方式

`flutter_windows_ime_helper` 通过以下路径修复搜狗候选框位置：

```
Dart 层（每帧，用户手动插入调用）:
  renderEditable.getLocalRectForCaret(TextPosition(offset: cursorOffset))
    → 光标字符矩形（RenderEditable 局部坐标，逻辑像素）
  renderEditable.getTransformTo(null)
    → 变换矩阵（局部 → Flutter 根坐标系）
  MethodChannel 推送 {'0': {x, y, w, h}}

C++ 层:
  逻辑像素 × (DPI/96) → 物理像素（窗口客户区）
  ClientToScreen → 屏幕绝对坐标
  存入 char_rect_cache_[0]

SubclassProc 拦截 WM_IME_REQUEST + IMR_QUERYCHARPOSITION:
  WM_IME_STARTCOMPOSITION → 快照 composing_anchor_
  IMR_QUERYCHARPOSITION → 返回锚点坐标，return TRUE
```

**插件工作，但有局限**：需要用户手动在自定义 `EditableText` 中插入调用，官方 `TextField` 无法受益。

### 1.4 早期修复方案（已证伪，见 archive/ENGINE_FIX.md）

早期方案提出两步修复：

1. **修改一**：去掉 `MoveImeWindow` 中的 `!ime_active_` 守卫，让 HIMC 在两次组字之间也保持更新。
2. **修改二**：在 `WM_IME_REQUEST` case 里读取 HIMC，填写 `IMECHARPOSITION`，返回 `TRUE`。

该方案认为去掉守卫后 HIMC 就能保持准确的光标坐标——**这个前提是错的**。

---

## 二、ENGINE_FIX.md 为何不可行（源码证明）

### 2.1 caret_rect_ 的真实数据来源

`caret_rect_` 并非来自光标位置，而是来自组字区域（composing rect）。

**调用链（经源码验证）：**

```
Dart: _updateComposingRectIfNeeded()
  → _textInputConnection!.setComposingRect(composingRect)
    → channel 方法名 "TextInput.setMarkedTextRect"（Dart API 叫 setComposingRect，channel 上叫 setMarkedTextRect）
    → C++: TextInputPlugin::HandleMethodCall (kSetMarkedTextRect)
      → composing_rect_ = {x, y, width, height}
      → GetCursorRect()  ← 用 composing_rect_ 乘以 transform 矩阵
      → view->OnCursorRectUpdated(transformed_rect)
        → FlutterWindow::OnCursorRectUpdated()
          → 逻辑像素 × DPI scale → 物理像素
          → UpdateCursorRect(rect)
            → text_input_manager_->UpdateCaretRect(rect)
              → caret_rect_ = rect   ← 最终存这里
              → MoveImeWindow() → ImmSetCandidateWindow() → 写入 HIMC
```

**源码位置（均已验证）：**

| 文件 | 行号 | 内容 |
|------|------|------|
| `shell/platform/windows/text_input_plugin.cc` | 366–370 | 接收 `setMarkedTextRect`（Dart API 叫 `setComposingRect`），调用 `GetCursorRect()` |
| `shell/platform/windows/text_input_plugin.cc` | 413–422 | `GetCursorRect()`：用 `composing_rect_` × transform |
| `shell/platform/windows/flutter_window.cc` | 259–264 | `OnCursorRectUpdated()`：逻辑像素 → 物理像素 |
| `shell/platform/windows/flutter_window.cc` | 890–892 | `UpdateCursorRect()` → `UpdateCaretRect()` |
| `shell/platform/windows/text_input_manager.cc` | 91–102 | `UpdateCaretRect()`：存入 `caret_rect_`，调用 `MoveImeWindow` |

**GetCursorRect() 的实现：**

```cpp
// text_input_plugin.cc:413
Rect TextInputPlugin::GetCursorRect() const {
  Point transformed_point = {
      composing_rect_.left() * editabletext_transform_[0][0] +
          composing_rect_.top() * editabletext_transform_[1][0] +
          editabletext_transform_[3][0],
      composing_rect_.left() * editabletext_transform_[0][1] +
          composing_rect_.top() * editabletext_transform_[1][1] +
          editabletext_transform_[3][1]};
  return {transformed_point, composing_rect_.size()};
}
```

完全依赖 `composing_rect_`，而非光标位置。

### 2.2 Windows 平台上 composing_rect_ 永远是 offset=0

Dart 层 `_updateComposingRectIfNeeded` 的逻辑（`editable_text.dart:4911`）：

```dart
void _updateComposingRectIfNeeded() {
    final TextRange composingRange = _value.composing;
    // Windows 上 _value.composing 永远是 TextRange(-1, -1)

    Rect? composingRect = renderEditable.getRectForComposingRange(composingRange);
    // composingRange 无效 → getRectForComposingRange 返回 null

    if (composingRect == null) {
        final int offset = composingRange.isValid ? composingRange.start : 0;
        //                  Windows 上永远 false          → offset 永远 = 0
        composingRect = renderEditable.getLocalRectForCaret(TextPosition(offset: 0));
        // 始终取文本第一个字符的位置！
    }
    _textInputConnection!.setComposingRect(composingRect);
}
```

**为什么 Windows 上 `_value.composing` 永远是 `(-1,-1)`？**

Windows 的 IME 组字由 Win32 系统原生管理（通过 `WM_IME_*` 消息），引擎从不将组字范围回传给 Dart 层。Android/iOS 平台的 IME 与 Dart 层有完整的双向通信，会设置 `composing` 字段。Windows 平台没有实现这个回传。

### 2.3 结论

```
caret_rect_ = composing_rect_ 经变换后的结果
composing_rect_ = getLocalRectForCaret(TextPosition(offset: 0))  （Windows 上）
                = 文本最左边第一个字符的位置
HIMC = 基于 caret_rect_ 写入 = 始终是文本最左边
```

**ENGINE_FIX.md 的 Fix #1（去掉守卫）只是让 HIMC 更频繁地更新错误数据。**
**ENGINE_FIX.md 的 Fix #2（从 HIMC 读取）读出的永远是文本最左边的坐标。**

这正好解释了用户观察到的现象：*"无论打多少字，搜狗候选框始终在最左边。"*

---

## 三、正确修复方案

### 3.1 Flutter 早已设计了正确的接口

Dart 层每帧实际上发送了**两份坐标数据**：

| 函数 | Channel 方法 | 发送内容 | 设计用途 |
|------|-------------|---------|---------|
| `_updateComposingRectIfNeeded` | `setComposingRect` | composing 区域包围矩形 | 定位内联组字窗口（组字文字显示位置） |
| `_updateCaretRectIfNeeded` | `setCaretRect` | `getLocalRectForCaret(selection.start)` | **定位 IME 候选框** |

`_updateCaretRectIfNeeded` 的注释原文（`editable_text.dart:4923`）：

```
// Sends the current caret rect to the embedder's text input plugin.
//
// The position of the caret rect is updated periodically such that if the
// user initiates composing input, the current cursor rect can be used for
// the first character until the composing rect can be sent.
//
// On selection changes, the start of the selection is used. This ensures
// that regardless of the direction the selection was created, the cursor is
// set to the position where next text input occurs.
// This position is used to position the IME's candidate selection menu.  ← 明确说明用途
```

**Flutter 设计者已经为候选框定位提供了正确的数据接口，只是 Windows 引擎从未实现接收端。**

### 3.2 setCaretRect 与插件的数据等价性证明

**结论：两者最终产生完全相同的屏幕绝对坐标，但坐标变换发生在不同的位置（一个在 Dart 侧，一个应在 C++ 侧）。这是理解引擎修复实现的关键。**

#### 3.2.1 起点相同：都调用同一个函数取同一个值

```dart
// ── A：Flutter 框架（editable_text.dart:4941，每帧自动调用）──────────────────
void _updateCaretRectIfNeeded() {
    final Rect caretRect = renderEditable.getLocalRectForCaret(
        TextPosition(offset: selection.start)   // selection.start == selection.baseOffset
    );
    _textInputConnection!.setCaretRect(caretRect);
    // text_input.dart:2527 发送 {x: rect.left, y: rect.top, width, height}
    // 坐标系：RenderEditable 局部坐标（逻辑像素）——未做任何变换
}

// ── B：本插件（flutter_windows_ime_helper.dart:57，用户手动插入）─────────────
final Rect caretRect = renderEditable.getLocalRectForCaret(
    TextPosition(offset: cursorOffset)          // cursorOffset == selection.baseOffset
);
// ↑ 到这里，A 和 B 的 caretRect 值完全相同。
```

#### 3.2.2 关键分歧：变换在哪侧完成

```dart
// ── A：setCaretRect ──────────────────────────────────────────────────────────
// 不做任何变换，直接发送 RenderEditable 局部坐标
_textInputConnection!.setCaretRect(caretRect);
//   channel 上传输的 {x, y} = caretRect.left, caretRect.top
//   坐标系：RenderEditable 局部坐标（逻辑像素）

// ── B：本插件 ────────────────────────────────────────────────────────────────
// 在 Dart 侧应用变换，转换为 Flutter 窗口根坐标
final Matrix4 transform = renderEditable.getTransformTo(null);  // 取变换矩阵
final Offset topLeft = MatrixUtils.transformPoint(transform, caretRect.topLeft);
// 发送的 {x, y} = topLeft.dx, topLeft.dy
// 坐标系：Flutter 窗口根坐标（逻辑像素，以窗口左上角为原点）
```

两者发送的 `{x, y}` **数值不同**——坐标系不同。

#### 3.2.3 证明：editabletext_transform_ 与插件用的 transform 是同一个矩阵

`setEditableSizeAndTransform` 在 `editable_text.dart:4810–4813`：

```dart
void _updateSizeAndTransform() {
    final Size size = renderEditable.size;
    final Matrix4 transform = renderEditable.getTransformTo(null);   // ← 完全相同的调用
    _textInputConnection!.setEditableSizeAndTransform(size, transform);
}
```

引擎 C++ 侧（`text_input_plugin.cc:393–400`）将此矩阵存入：

```cpp
for (auto& entry : transform->value.GetArray()) {
    editabletext_transform_[i / 4][i % 4] = entry.GetDouble();
    ++i;
}
```

因此：

```
editabletext_transform_  ≡  renderEditable.getTransformTo(null)  ≡  插件用的 transform
```

三者是同一个矩阵，在同一帧内取值。

#### 3.2.4 数学等价证明

设：
- `T` = `editabletext_transform_`（= `getTransformTo(null)`）
- `p` = `caretRect.topLeft`（RenderEditable 局部坐标）
- `scale` = `GetDpiScale()`（逻辑像素 → 物理像素）

**插件的完整路径：**

```
Dart:   topLeft     = T × p                （Dart 侧变换到窗口根坐标）
C++:    pt_phys     = topLeft × scale      （逻辑像素 → 物理像素）
        pt_screen   = ClientToScreen(pt_phys)
```

**引擎修复的完整路径（正确实现）：**

```
C++:    topLeft     = T × p                （C++ 侧用 editabletext_transform_ 变换）
        pt_phys     = topLeft × scale      （逻辑像素 → 物理像素）
        pt_screen   = ClientToScreen(pt_phys)
```

两者数学完全等价，最终给搜狗的屏幕绝对坐标**完全相同**。

#### 3.2.5 ⚠️ 关键警告：引擎修复必须包含 transform 步骤

`setCaretRect` 发来的是 **RenderEditable 局部坐标**，**不是**窗口根坐标。

C++ 实现必须像 `GetCursorRect()`（`text_input_plugin.cc:413`）处理 `composing_rect_` 那样，先对 `cursor_rect_` 应用 `editabletext_transform_`，再交给 `flutter_window.cc` 做 DPI 缩放和 `ClientToScreen`。

如果跳过这一步，直接对 `cursor_rect_.left()` 做 DPI 缩放，结果会是错误的局部坐标，候选框位置与不加插件时一样错误。

参照 `GetCursorRect()` 的正确写法见 §3.4 Step 3b。

### 3.3 Windows 引擎未处理 setCaretRect 的证据

在 `D:/flutter/engine/src/flutter/shell/platform/windows/` 目录下搜索 `setCaretRect`、`kSetCaretRect`、`caretRect`：**零结果**。

`setCaretRect` 在 Windows 引擎里被完全忽略，Dart 每帧发来的正确坐标就这样被丢弃。

### 3.4 正确的修复步骤

涉及 9 个文件（见 §四），核心改动在 `text_input_plugin.cc`，增加对 `setCaretRect` 的处理：

#### Step 1：在 `text_input_plugin.h` 增加成员变量

```cpp
// 光标位置矩形（来自 Dart setCaretRect，始终跟随真实光标）
Rect cursor_rect_ = {};
bool cursor_rect_valid_ = false;
```

同时在 `flutter_window.h` 增加成员变量和方法声明：

```cpp
// 来自 setCaretRect 的光标矩形，已经过 DPI 缩放，坐标系：物理像素（窗口客户区）
// 由 OnCaretRectForImeUpdated() 写入，WM_IME_REQUEST 时直接读取
//
// ⚠️ 注意：flutter_window.h 已有一个 RECT cursor_rect_（Win32 RECT 类型，第 330 行），
// 由 UpdateCursorRect() 写入，供 text_input_manager_->UpdateCaretRect() / HIMC 使用。
// 两者用途不同，不要混淆：
//   - cursor_rect_（RECT）：给微软拼音等路线 A 的 IME（通过 HIMC）
//   - ime_caret_rect_（Rect）：给搜狗等路线 B 的 IME（通过 IMR_QUERYCHARPOSITION）
Rect ime_caret_rect_ = {};

// WindowBindingHandler 接口实现：接收来自 TextInputPlugin 的光标矩形推送
void OnCaretRectForImeUpdated(const Rect& rect) override;
```

#### Step 2：在 `text_input_plugin.cc` 增加方法名常量

```cpp
static constexpr char kSetCaretRect[] = "TextInput.setCaretRect";
```

#### Step 3a：在 `HandleMethodCall` 中增加接收分支

在处理 `kSetMarkedTextRect` 的 `else if` 之后添加：

```cpp
} else if (method.compare(kSetCaretRect) == 0) {
    if (!method_call.arguments() || method_call.arguments()->IsNull()) {
        result->Error(kBadArgumentError, "Method invoked without args");
        return;
    }
    const rapidjson::Document& args = *method_call.arguments();
    auto x      = args.FindMember(kXKey);
    auto y      = args.FindMember(kYKey);
    auto width  = args.FindMember(kWidthKey);
    auto height = args.FindMember(kHeightKey);
    if (x != args.MemberEnd() && !x->value.IsNull() &&
        y != args.MemberEnd() && !y->value.IsNull() &&
        width  != args.MemberEnd() && !width->value.IsNull()  &&
        height != args.MemberEnd() && !height->value.IsNull()) {
        // ⚠️ 注意：此处存储的是 RenderEditable 局部坐标（逻辑像素），
        //    不是窗口根坐标。读取时必须先乘以 editabletext_transform_。
        cursor_rect_ = {{x->value.GetDouble(), y->value.GetDouble()},
                        {width->value.GetDouble(), height->value.GetDouble()}};
        cursor_rect_valid_ = true;
        // 与 setMarkedTextRect 的处理模式相同：变换后立即推送给 FlutterWindow 存储。
        // FlutterWindow 持有已缩放的 ime_caret_rect_，WM_IME_REQUEST 时直接读取，
        // 无需在消息处理时再跨层访问 TextInputPlugin。
        FlutterWindowsView* view = engine_->view(view_id_);
        if (view) {
            view->OnCaretRectForImeUpdated(GetCaretCursorRect());
        }
    }
    result->Success();
```

#### Step 3b：在 `text_input_plugin.cc` 增加 `GetCaretCursorRect()` 方法

**这是整个引擎修复中最关键的一步。** 参照现有的 `GetCursorRect()`（第 413 行，处理 `composing_rect_`），对 `cursor_rect_` 做同样的变换：

```cpp
// text_input_plugin.cc，紧接 GetCursorRect() 之后添加
// GetCursorRect()  处理 composing_rect_（局部坐标 → 窗口根坐标）
// GetCaretCursorRect() 处理 cursor_rect_（同样的变换，用于 IMR_QUERYCHARPOSITION）
Rect TextInputPlugin::GetCaretCursorRect() const {
    // cursor_rect_ 来自 setCaretRect，坐标系：RenderEditable 局部坐标（逻辑像素）
    // editabletext_transform_ 来自 setEditableSizeAndTransform，
    //   = renderEditable.getTransformTo(null)
    //   = RenderEditable 局部坐标 → Flutter 窗口根坐标 的变换矩阵
    //
    // 与 Dart 插件的等价关系（见 §3.2.4）：
    //   Dart: topLeft = MatrixUtils.transformPoint(getTransformTo(null), caretRect.topLeft)
    //   此处: topLeft = editabletext_transform_ × cursor_rect_.topLeft
    //   两者数学等价，editabletext_transform_ == getTransformTo(null)。
    Point transformed_point = {
        cursor_rect_.left() * editabletext_transform_[0][0] +
            cursor_rect_.top() * editabletext_transform_[1][0] +
            editabletext_transform_[3][0],
        cursor_rect_.left() * editabletext_transform_[0][1] +
            cursor_rect_.top() * editabletext_transform_[1][1] +
            editabletext_transform_[3][1]};
    return {transformed_point, cursor_rect_.size()};
    // 返回值坐标系：Flutter 窗口根坐标（逻辑像素）
    // 与 Dart 插件发送的 {x: topLeft.dx, y: topLeft.dy} 数值相同
}
```

在 `text_input_plugin.h` 中声明：

```cpp
// 光标矩形（来自 setCaretRect），变换到窗口根坐标后供 IMR_QUERYCHARPOSITION 使用
Rect GetCaretCursorRect() const;
```

#### Step 3c：实现 Push 机制（与 `setMarkedTextRect` 模式完全一致）

**背景**：`FlutterWindow`（处理 `WM_IME_REQUEST` 的地方）无法直接访问 `TextInputPlugin`。引擎里所有类似需求都遵循同一模式：`TextInputPlugin` 处理完后主动推送给 `FlutterWindowsView`，再由 `FlutterWindowsView` 转发给 `FlutterWindow`。Step 3a 末尾已调用 `view->OnCaretRectForImeUpdated(GetCaretCursorRect())`，以下是该调用链的完整实现。

**`window_binding_handler.h`**（在现有 `OnCursorRectUpdated` 附近添加）：

```cpp
// 接收来自 TextInputPlugin 的 setCaretRect 推送（已经过 editabletext_transform_ 变换）。
// rect 坐标系：Flutter 窗口根坐标（逻辑像素）。
// 与 OnCursorRectUpdated 的模式相同，由 FlutterWindow 实现 DPI 缩放后存储。
virtual void OnCaretRectForImeUpdated(const Rect& rect) {}
```

**`flutter_windows_view.h`**（声明 override）：

```cpp
void OnCaretRectForImeUpdated(const Rect& rect) override;
```

**`flutter_windows_view.cc`**（实现转发，与 `OnCursorRectUpdated` 完全对称）：

```cpp
void FlutterWindowsView::OnCaretRectForImeUpdated(const Rect& rect) {
    binding_handler_->OnCaretRectForImeUpdated(rect);
}
```

**`flutter_window.cc`**（实现 DPI 缩放并存储，与 `OnCursorRectUpdated` 逻辑完全相同）：

```cpp
void FlutterWindow::OnCaretRectForImeUpdated(const Rect& rect) {
    // 逻辑像素 → 物理像素（窗口客户区坐标），与 OnCursorRectUpdated() 处理方式一致
    auto scale = GetDpiScale();
    Point origin(rect.left() * scale, rect.top() * scale);
    Size size(rect.width() * scale, rect.height() * scale);
    ime_caret_rect_ = Rect(origin, size);
}
```

经过这一步，`ime_caret_rect_` 已存储**物理像素（窗口客户区坐标）**的光标矩形，等待 `WM_IME_REQUEST` 读取。

#### Step 4：在 `flutter_window.cc` 的 `WM_IME_REQUEST` 处实现 IMR_QUERYCHARPOSITION

`ime_caret_rect_` 已经是物理像素（窗口客户区坐标），只需 `ClientToScreen` 即可回答搜狗。
`FlutterWindow` 内部完全自给自足，不跨任何层访问 `TextInputPlugin`。

```cpp
case WM_IME_REQUEST:
    if (wparam == IMR_QUERYCHARPOSITION) {
        auto* cp = reinterpret_cast<IMECHARPOSITION*>(lparam);
        if (cp && cp->dwSize >= sizeof(IMECHARPOSITION)) {
            // ime_caret_rect_ 是 FlutterWindow 自己的成员（Step 1 新增）。
            // 由 OnCaretRectForImeUpdated() 在收到 setCaretRect 时写入，
            // 已是物理像素（窗口客户区坐标）。未初始化时高度为 0，直接跳过。
            if (ime_caret_rect_.height() > 0) {
                POINT pt = {
                    static_cast<LONG>(ime_caret_rect_.left()),
                    static_cast<LONG>(ime_caret_rect_.top())
                };
                // 窗口客户区坐标 → 屏幕绝对坐标
                // 与插件 C++ 侧 ClientToScreen(hwnd_, &top_left) 完全相同
                ::ClientToScreen(window_handle_, &pt);
                RECT doc = {};
                ::GetClientRect(window_handle_, &doc);
                ::MapWindowPoints(window_handle_, nullptr,
                                  reinterpret_cast<LPPOINT>(&doc), 2);
                cp->pt          = pt;
                cp->cLineHeight = static_cast<UINT>(ime_caret_rect_.height());
                cp->rcDocument  = doc;
                return TRUE;
            }
        }
        return FALSE;
    }
    OnImeRequest(message, wparam, lparam);
    return 0;
```

#### Step 5：组字锚点，防止候选框右漂

##### 5.1 为什么会右漂

组字期间，Flutter 每帧仍然执行 `_updateCaretRectIfNeeded()`，向引擎发送最新的 `setCaretRect`：

```
用户按下 "w"  → OnComposeChange("w", 0) → Flutter 重绘 → setCaretRect 发 x=10（"w" 之后）
用户按下 "o"  → OnComposeChange("wo", 0) → Flutter 重绘 → setCaretRect 发 x=18（"wo" 之后）
用户按下 "s"  → ...                                      → setCaretRect 发 x=26（"wos" 之后）
```

每次 `setCaretRect` 到来，Step 3a 都会更新 `ime_caret_rect_`。搜狗等 IME 在组字期间持续发送 `IMR_QUERYCHARPOSITION`，若每次都读实时的 `ime_caret_rect_`，候选框就会随每个字母向右漂移。

##### 5.2 本插件的解法（已验证可行）

插件在 `SubclassProc`（`flutter_windows_ime_helper_plugin.cpp:72–84`）中实现了完全相同的锚点机制：

```cpp
// WM_IME_STARTCOMPOSITION：快照当前坐标
if (msg == WM_IME_STARTCOMPOSITION) {
    plugin->is_composing_ = true;
    const RECT& r = plugin->char_rect_cache_.begin()->second;
    plugin->composing_anchor_ = {r.left, r.top};  // ← 屏幕绝对坐标
}

// IMR_QUERYCHARPOSITION：组字期间固定返回锚点
if (plugin->is_composing_ && /* anchor valid */) {
    cp->pt = plugin->composing_anchor_;  // 直接用，已是屏幕绝对坐标
    return TRUE;
}

// WM_IME_ENDCOMPOSITION：清除
if (msg == WM_IME_ENDCOMPOSITION) {
    plugin->is_composing_ = false;
    plugin->composing_anchor_ = {};
}
```

**关键：`char_rect_cache_` 里存的是屏幕绝对坐标**（`UpdateCharPositions` 在存入前已调用 `ClientToScreen`），所以快照和回答时都不需要再做坐标转换。

##### 5.3 引擎修复的对应实现

引擎修复与插件的逻辑完全相同，但有一处坐标系差异：

**`ime_caret_rect_` 存的是窗口客户区物理像素坐标**（Step 3c 中 `OnCaretRectForImeUpdated()` 只做了 DPI 缩放，未做 `ClientToScreen`），因此：

- 插件：**快照时已是屏幕坐标**，回答时直接用
- 引擎：**快照时是客户区坐标**，回答时才调用 `ClientToScreen`

两者结果等价——`ClientToScreen` 只是在不同时机调用。引擎的做法在极端情况下（组字期间窗口移动）甚至更准确，因为 `ClientToScreen` 使用的是回答时的窗口位置。

**`flutter_window.h`**（在 `ime_caret_rect_` 附近添加）：

```cpp
// 组字锚点：WM_IME_STARTCOMPOSITION 时快照 ime_caret_rect_（窗口客户区物理像素）。
// 组字期间 IMR_QUERYCHARPOSITION 固定返回此快照（回答时做 ClientToScreen），
// 防止候选框随每次按键向右漂移。对应插件的 is_composing_ + composing_anchor_。
bool ime_is_composing_ = false;
Rect ime_composing_anchor_ = {};
```

**`flutter_window.cc`**（修改现有的 `OnImeStartComposition()`，`flutter_window.cc:829`）：

```cpp
void FlutterWindow::OnImeStartComposition(UINT const message,
                                          WPARAM const wparam,
                                          LPARAM const lparam) {
  text_input_manager_->CreateImeWindow();
  // 快照此刻的光标位置（窗口客户区物理像素），组字期间固定返回此值。
  // 对应插件：plugin->composing_anchor_ = char_rect_cache_.begin()->second
  // 差异：插件存屏幕坐标（已 ClientToScreen），此处存客户区坐标（回答时再转换）。
  ime_is_composing_ = true;
  ime_composing_anchor_ = ime_caret_rect_;
  OnComposeBegin();
}
```

**`flutter_window.cc`**（修改现有的 `OnImeEndComposition()`，`flutter_window.cc:871`）：

```cpp
void FlutterWindow::OnImeEndComposition(UINT const message,
                                        WPARAM const wparam,
                                        LPARAM const lparam) {
  text_input_manager_->DestroyImeWindow();
  ime_is_composing_ = false;
  ime_composing_anchor_ = {};  // 对应插件：composing_anchor_ = {}
  OnComposeEnd();
}
```

**`flutter_window.cc`**（Step 4 的 `WM_IME_REQUEST` handler 改为读锚点，替换 Step 4 中的原版本）：

```cpp
case WM_IME_REQUEST:
    if (wparam == IMR_QUERYCHARPOSITION) {
        auto* cp = reinterpret_cast<IMECHARPOSITION*>(lparam);
        if (cp && cp->dwSize >= sizeof(IMECHARPOSITION)) {
            // 组字期间用锚点（防右漂），否则用实时光标位置。
            // 对应插件：is_composing_ ? composing_anchor_ : char_rect_cache_[dwCharPos]
            // 差异：插件的 composing_anchor_ 已是屏幕坐标（直接用）；
            //       此处的 ime_composing_anchor_ 是客户区坐标（下面 ClientToScreen 统一转换）。
            const Rect& ref = (ime_is_composing_ &&
                               ime_composing_anchor_.height() > 0)
                                  ? ime_composing_anchor_
                                  : ime_caret_rect_;
            if (ref.height() > 0) {
                POINT pt = {
                    static_cast<LONG>(ref.left()),
                    static_cast<LONG>(ref.top())
                };
                // 窗口客户区坐标 → 屏幕绝对坐标（对应插件 UpdateCharPositions 中的 ClientToScreen）
                ::ClientToScreen(window_handle_, &pt);
                RECT doc = {};
                ::GetClientRect(window_handle_, &doc);
                ::MapWindowPoints(window_handle_, nullptr,
                                  reinterpret_cast<LPPOINT>(&doc), 2);
                cp->pt          = pt;
                cp->cLineHeight = static_cast<UINT>(ref.height());
                cp->rcDocument  = doc;
                return TRUE;
            }
        }
        return FALSE;
    }
    OnImeRequest(message, wparam, lparam);
    return 0;
```

---

## 四、修改规模估算

| 文件 | 改动内容 | 行数 |
|------|---------|------|
| `text_input_plugin.h` | 新增 `cursor_rect_`、`cursor_rect_valid_` 成员；声明 `GetCaretCursorRect()` | ~6 行 |
| `text_input_plugin.cc` | 新增 `setCaretRect` 接收分支 + 末尾 Push 调用（Step 3a） | ~22 行 |
| `text_input_plugin.cc` | 新增 `GetCaretCursorRect()` 方法（Step 3b，含 transform）| ~12 行 |
| `window_binding_handler.h` | 新增 `OnCaretRectForImeUpdated` 纯虚方法（Step 3c） | ~2 行 |
| `flutter_windows_view.h` | 声明 `OnCaretRectForImeUpdated` override（Step 3c） | ~1 行 |
| `flutter_windows_view.cc` | 实现转发（Step 3c） | ~3 行 |
| `flutter_window.h` | 新增 `ime_caret_rect_` 成员；声明 `OnCaretRectForImeUpdated` override（Step 1、3c） | ~4 行 |
| `flutter_window.cc` | 实现 `OnCaretRectForImeUpdated()`（DPI 缩放 + 存储，Step 3c） | ~6 行 |
| `flutter_window.cc` | `WM_IME_REQUEST` case 实现 `IMR_QUERYCHARPOSITION`（Step 4） | ~22 行 |
| `flutter_window.h` | 可选：新增 `is_composing_`、`composing_anchor_` 成员 | ~4 行 |
| `flutter_window.cc` | 可选：`OnImeStartComposition` / `OnImeEndComposition` 快照锚点 | ~10 行 |

**总计约 92 行（含可选），不改任何函数签名，不改 Dart 层。**

---

## 五、与 ENGINE_FIX.md 的对比

| | archive/ENGINE_FIX.md（错误） | ENGINE_FIX_V2.md（正确） |
|---|---|---|
| 数据来源 | HIMC（基于 `setMarkedTextRect` → offset=0，永远错误） | `setCaretRect`（真实光标位置，每帧准确） |
| 需要 Fix #1（去守卫） | 是（但治标不治本） | **否** |
| 修改 `text_input_manager.cc` | 是 | **否** |
| 修改 `text_input_plugin.cc` | 否 | **是**（增加 `setCaretRect` 处理） |
| 修改 `flutter_window.cc` | 是 | 是（同样实现 `IMR_QUERYCHARPOSITION`） |
| 能否正确定位候选框 | **否**（坐标永远是文本最左边） | **是** |

---

## 六、与本插件的关系

本插件和引擎修复的计算路径对比（见 §3.2.4）：

| 步骤 | 本插件 | 引擎修复 |
|------|--------|---------|
| ① 取光标矩形 | Dart: `getLocalRectForCaret(selection.baseOffset)` → 局部坐标 | Dart: `getLocalRectForCaret(selection.start)` → 局部坐标（同上） |
| ② 应用变换矩阵 | Dart: `getTransformTo(null)` → 窗口根坐标 | C++: `GetCaretCursorRect()` 用 `editabletext_transform_` → 窗口根坐标 |
| ③ 逻辑 → 物理像素 | C++: `× GetDpiForWindow()/96` | C++: `× GetDpiScale()` |
| ④ 窗口 → 屏幕坐标 | C++: `ClientToScreen` | C++: `ClientToScreen` |
| ⑤ 回答搜狗 | `SubclassProc` 返回 `IMECHARPOSITION` + `TRUE` | `HandleMessage` 返回 `IMECHARPOSITION` + `TRUE` |

步骤 ① 的输入（`selection.baseOffset` == `selection.start`）相同，步骤 ③④⑤ 完全相同；步骤 ② 的变换矩阵也相同（`getTransformTo(null)` == `editabletext_transform_`），只是一个在 Dart 侧算、一个在 C++ 侧算。**最终给搜狗的坐标完全一致**（见 §3.2.4 数学等价证明）。

区别仅在于触发方式：
- 插件需要用户在每个自定义 `EditableText` 中手动插入调用
- 引擎修复由 Flutter 框架每帧自动触发 `setCaretRect`，零用户代码

**引擎修复合并后，本插件可以弃用。**

---

## 七、关键源码文件与行号

| 文件 | 关键位置 | 内容 |
|------|---------|------|
| `packages/flutter/lib/src/widgets/editable_text.dart` | 4810–4813 | `_updateSizeAndTransform()`：发送 `editabletext_transform_ = getTransformTo(null)` |
| `packages/flutter/lib/src/widgets/editable_text.dart` | 4911–4921 | `_updateComposingRectIfNeeded`：Windows 上发 offset=0 的局部坐标 |
| `packages/flutter/lib/src/widgets/editable_text.dart` | 4935–4943 | `_updateCaretRectIfNeeded`：每帧发真实光标**局部坐标**（未做变换） |
| `packages/flutter/lib/src/services/text_input.dart` | 2526–2533 | `setCaretRect` 实现：直接发送局部坐标 `{x, y, width, height}` |
| `lib/flutter_windows_ime_helper.dart` | 57–63 | 插件 Dart 侧：取同样的局部坐标后**先做 `getTransformTo(null)` 变换**再发送 |
| `shell/platform/windows/text_input_plugin.cc` | 349–370 | 接收 `setMarkedTextRect`（Dart API 叫 `setComposingRect`），调用 `GetCursorRect()` |
| `shell/platform/windows/text_input_plugin.cc` | 371–403 | 接收 `setEditableSizeAndTransform`，存入 `editabletext_transform_` |
| `shell/platform/windows/text_input_plugin.cc` | 413–422 | `GetCursorRect()`：对 `composing_rect_` 应用 `editabletext_transform_`（引擎修复的 `GetCaretCursorRect()` 须照此实现） |
| `shell/platform/windows/flutter_window.cc` | 259–264 | `OnCursorRectUpdated()`：逻辑 → 物理像素（Step 3c 的 `OnCaretRectForImeUpdated()` 采用同样方式） |
| `shell/platform/windows/flutter_window.cc` | 735–737 | `WM_IME_REQUEST` case，当前空调用后 break（Step 4 修改此处） |
| `shell/platform/windows/flutter_window.cc` | 890–892 | `UpdateCursorRect()` → `UpdateCaretRect()` |
| `shell/platform/windows/text_input_manager.cc` | 166–184 | `MoveImeWindow()`：写 HIMC（数据来源有误，不依赖此处） |
| `windows/flutter_windows_ime_helper_plugin.cpp` | 175–224 | 插件 C++：`UpdateCharPositions()`，接收已变换坐标，做 DPI 缩放和 `ClientToScreen` |

---

## 八、参考资料

- [Flutter issue #74547](https://github.com/flutter/flutter/issues/74547) — IMR_QUERYCHARPOSITION 未实现
- [MSDN: WM_IME_REQUEST](https://learn.microsoft.com/en-us/windows/win32/intl/wm-ime-request)
- [MSDN: IMECHARPOSITION](https://learn.microsoft.com/en-us/windows/win32/api/imm/ns-imm-imecharposition)
- `archive/ENGINE_BUG.md` — Flutter Windows IME bug 的原始分析（已归档）
- `archive/ENGINE_FIX.md` — 已证伪的早期修复方案（已归档）
