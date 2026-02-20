# Flutter Engine Bug: IMR_QUERYCHARPOSITION 未实现导致第三方 IME 候选框位置错误

## 摘要

Flutter Windows 引擎对搜狗等第三方输入法"视而不见"，根因是两处独立缺陷叠加：

1. **直接原因**：`OnImeRequest` 函数体为空（`flutter_window.cc:878`），搜狗发来 `IMR_QUERYCHARPOSITION` 查询光标坐标，引擎回答 FALSE = "不知道"，搜狗只能启用备用定位，位置完全错误。

2. **深层原因**：即便想从 HIMC 读坐标回答搜狗，HIMC 里的数据也是过期的——`MoveImeWindow` 有双重守卫（`GetFocus() != hwnd || !ime_active_`），`WM_IME_ENDCOMPOSITION` 把 `ime_active_` 清 false 后，后续每帧的光标移动都不再写入 HIMC，导致两次组字之间坐标冻结。

两处缺陷缺一不可：单独实现 `IMR_QUERYCHARPOSITION` 但 HIMC 过期，回答的是错误坐标；单独修 HIMC 更新但不回答查询，搜狗仍得到 FALSE。修复方案见 `ENGINE_FIX.md`。

---

## 一、现象

Flutter Windows 桌面应用使用搜狗输入法、微信输入法等第三方 IME 时，候选词窗口的位置严重错误，或停在屏幕左上角，或停在上一次输入的位置，完全无法跟随光标移动。微软拼音输入法基本正常。

---

## 二、根本原因

### 2.1 IME 定位候选框的两条路

Windows IME 有两套机制定位候选框：

| 路线 | 机制 | 谁使用 |
|------|------|--------|
| 路线 A | `ImmSetCandidateWindow` / `SetCaretPos` | 微软拼音（被动读取应用写入的 HIMC） |
| 路线 B | `WM_IME_REQUEST + IMR_QUERYCHARPOSITION` | 搜狗、微信输入法（向应用发消息主动查询） |

路线 B 是 Windows 提供的精确查询协议：IME 向窗口发送 `WM_IME_REQUEST` 消息（`wParam = IMR_QUERYCHARPOSITION`），应用将指定字符位置的屏幕坐标填入 `IMECHARPOSITION` 结构体后返回 `TRUE`。

### 2.2 Flutter engine 的空实现

`shell/platform/windows/flutter_window.cc`，第 878–884 行：

```cpp
void FlutterWindow::OnImeRequest(UINT const message,
                                 WPARAM const wparam,
                                 LPARAM const lparam) {
  // TODO(cbracken): Handle IMR_RECONVERTSTRING, IMR_DOCUMENTFEED,
  // and IMR_QUERYCHARPOSITION messages.
  // https://github.com/flutter/flutter/issues/74547
}
```

函数体为空。调用处（第 735–737 行）：

```cpp
case WM_IME_REQUEST:
  OnImeRequest(message, wparam, lparam);
  break;   // ← break 后交由 DefWindowProc，最终返回 0 = FALSE
```

`OnImeRequest` 是 `void`，调用后 `break` 到 `Win32DefWindowProc`，对 `WM_IME_REQUEST` 返回 0（= FALSE）。等同于告诉搜狗"我不知道光标在哪"。

搜狗收不到答复，启用备用定位逻辑，结果严重错误。

对应 issue：[flutter/flutter#74547](https://github.com/flutter/flutter/issues/74547)（已开放多年，至今未实现）。

---

## 三、为什么不能直接从 HIMC 回答

### 3.1 Flutter engine 写 HIMC 的路径

`text_input_manager.cc` 第 166–183 行，`MoveImeWindow()` 的**实际代码**：

```cpp
void TextInputManager::MoveImeWindow(HIMC imm_context) {
  if (GetFocus() != window_handle_ || !ime_active_) {
    return;   // ← 双重守卫：未聚焦 OR 未在组字状态，直接返回
  }
  LONG left   = caret_rect_.left();
  LONG top    = caret_rect_.top();
  LONG right  = caret_rect_.right();
  LONG bottom = caret_rect_.bottom();
  ::SetCaretPos(left, bottom);

  // 写入组字窗口位置
  COMPOSITIONFORM composition_form = {CFS_POINT, {left, top}};
  ::ImmSetCompositionWindow(imm_context, &composition_form);

  // 写入候选框位置（这是搜狗等 IME 读取的数据）
  CANDIDATEFORM candidate_form = {
      0, CFS_EXCLUDE, {left, bottom}, {left, top, right, bottom}};
  //                  ^^^^^^^^^^^^ ptCurrentPos = 光标左下角（client 坐标）
  //                                              rcArea = 光标完整矩形
  ::ImmSetCandidateWindow(imm_context, &candidate_form);
}
```

`MoveImeWindow` 由 `UpdateCaretRect` 触发（第 91–101 行）：

```cpp
void TextInputManager::UpdateCaretRect(const Rect& rect) {
  caret_rect_ = rect;   // 成员变量始终更新
  // ...
  ImmContext imm_context(window_handle_);
  if (imm_context.IsValid()) {
    MoveImeWindow(imm_context.get());   // ← 写 HIMC，但受双重守卫约束
  }
}
```

`UpdateCaretRect` 由 `FlutterWindow::UpdateCursorRect` 调用（flutter_window.cc 第 890–892 行），后者在 Dart 每帧通过 `setEditableSizeAndTransform` 下发光标矩形时触发。

**结论**：`caret_rect_` 本身每帧都更新，但 HIMC 的写入受 `!ime_active_` 守卫约束，组字结束后不再写入。

### 3.2 ime_active_ 的精确生命周期

`text_input_manager.cc` 第 51–78 行：

```cpp
// CreateImeWindow（由 WM_IME_SETCONTEXT 和 WM_IME_STARTCOMPOSITION 触发）
void TextInputManager::CreateImeWindow() {
  if (!ime_active_) {
    ::CreateCaret(window_handle_, nullptr, 1, 1);  // 创建系统插入符
  }
  ime_active_ = true;          // ← 先置 true
  UpdateImeWindow();           // ← 再写 HIMC（此时守卫已解除）
}

// DestroyImeWindow（由 WM_IME_ENDCOMPOSITION 触发）
void TextInputManager::DestroyImeWindow() {
  if (ime_active_) {
    ::DestroyCaret();
  }
  ime_active_ = false;         // ← 清 false，HIMC 停止更新
}
```

`flutter_window.h` 第 97 行声明：
```cpp
bool ime_active_ = false;   // 初始为 false
```

生命周期时序（以两次连续组字为例）：

```
[窗口获得焦点]
WM_IME_SETCONTEXT (wparam=1)
  → OnImeSetContext() → CreateImeWindow() → ime_active_=true → HIMC 首次写入

[组字 #1 开始]
WM_IME_STARTCOMPOSITION
  → OnImeStartComposition() → CreateImeWindow() → ime_active_ 已为 true（无变化）
  → UpdateImeWindow() → MoveImeWindow() → HIMC 写入当前光标坐标 ✓

[组字 #1 进行中]
每帧 UpdateCaretRect() → MoveImeWindow() → HIMC 持续更新 ✓

[组字 #1 结束]
WM_IME_ENDCOMPOSITION
  → OnImeEndComposition() → DestroyImeWindow() → ime_active_=false
  → HIMC 在此后不再更新 ← 关键！

[两次组字之间]
Dart 提交文字，光标右移（例如从 x=40 移到 x=55）
每帧 UpdateCaretRect() → caret_rect_ 已更新 → MoveImeWindow() 被调用
  → 守卫：GetFocus()==window_handle_ ✓ 但 !ime_active_ → return 直接返回
  → HIMC 仍冻结在旧坐标

[组字 #2 开始]
WM_IME_STARTCOMPOSITION
  → CreateImeWindow() → ime_active_=true → UpdateImeWindow() → HIMC 写入
  → 问题：此时 caret_rect_ 是否已更新？存在竞争窗口
  → 实测：Dart 的 caret_rect_ 更新通常晚于 WM_IME_STARTCOMPOSITION 到达
  → 结果：HIMC 写入的是"差一帧"的旧位置
```

### 3.3 实测日志验证

以下是在真实应用中抓取的调试日志（搜狗输入法，输入两个中文字符）：

```
[STARTCOMPOSITION #1]
  HIMC: ptCurrentPos=(40,240) rcArea=(40,180,45,240) h=60
  → screen pt=(81,277)  ← 正确！第一次候选框在正确位置

[ENDCOMPOSITION #1]
  ime_active_ = false，HIMC 冻结在 rcArea=(40,180,45,240)

... 用户光标已移动到 x≈55，每帧 MoveImeWindow 被调用但因 ime_active_=false 直接 return ...
... HIMC 不更新 ...

[STARTCOMPOSITION #2]
  HIMC: ptCurrentPos=(41,240) rcArea=(41,180,46,240) h=60
  → screen pt=(82,277)  ← 错误！x 仅移动了 1px（应移动约 15px）
```

结论：两次组字之间 HIMC 的 `caret_rect_` 没有及时反映提交后的光标位置，导致第二次组字的候选框显示在错误位置（实际上几乎与第一次重叠）。

### 3.4 caret_rect_ 本身是准确的

`TextInputManager::UpdateCaretRect` 每帧都被调用，`caret_rect_` 成员变量始终是准确的。问题在于：这个准确的值在 `ime_active_=false` 期间不会被写入 HIMC。

这是 bug 的核心：**数据准确，但因守卫逻辑未写入 HIMC；而 HIMC 正是搜狗向应用查询时读取的数据来源。**

---

## 四、为什么插件方案可以工作（但有局限）

本插件（`flutter_windows_ime_helper`）的 Dart 层每帧主动调用 `FlutterWindowsImeHelper.updateCursorPosition(renderEditable, offset)`，将光标坐标从渲染树直接通过 `MethodChannel` 推送给 C++ 层，**完全绕开了 `ime_active_` 守卫**。

优点：坐标来源直接、准确，不受 `ime_active_` 影响。
局限：需要在每个自定义 `EditableText` 中手动插入 API 调用，无法对官方 `TextField` 生效。

---

## 五、受影响的范围

- **Flutter Windows**: 所有版本，所有使用搜狗、百度、微信等依赖 `IMR_QUERYCHARPOSITION` 的输入法的用户
- **不受影响**: macOS / Linux / Android / iOS（不同的 IME 架构）
- **不受影响**: 微软拼音（使用路线 A，不发送 `IMR_QUERYCHARPOSITION`）

---

## 六、相关文件（Flutter engine）及关键行号

| 文件 | 关键行号 | 内容 |
|------|---------|------|
| `shell/platform/windows/flutter_window.cc` | 735–737 | `WM_IME_REQUEST` case，调用空的 `OnImeRequest` 后 `break` |
| `shell/platform/windows/flutter_window.cc` | 878–884 | `OnImeRequest` 空函数，含 TODO 注释 |
| `shell/platform/windows/flutter_window.cc` | 829–834 | `OnImeStartComposition`，调用 `CreateImeWindow` |
| `shell/platform/windows/flutter_window.cc` | 871–876 | `OnImeEndComposition`，调用 `DestroyImeWindow` |
| `shell/platform/windows/flutter_window.cc` | 890–892 | `UpdateCursorRect`，调用 `text_input_manager_->UpdateCaretRect` |
| `shell/platform/windows/text_input_manager.cc` | 51–66 | `CreateImeWindow`，设置 `ime_active_=true` |
| `shell/platform/windows/text_input_manager.cc` | 68–78 | `DestroyImeWindow`，设置 `ime_active_=false` |
| `shell/platform/windows/text_input_manager.cc` | 91–102 | `UpdateCaretRect`，更新 `caret_rect_`，调用 `MoveImeWindow` |
| `shell/platform/windows/text_input_manager.cc` | 166–183 | `MoveImeWindow`，含双重守卫，写 `ImmSetCandidateWindow` |
| `shell/platform/windows/text_input_manager.h` | 97 | `bool ime_active_ = false;` 成员变量声明 |
| `shell/platform/windows/text_input_manager.h` | 100 | `Rect caret_rect_` 成员变量声明 |

---

## 七、参考资料

- [Flutter issue #74547](https://github.com/flutter/flutter/issues/74547)
- [MSDN: WM_IME_REQUEST](https://learn.microsoft.com/en-us/windows/win32/intl/wm-ime-request)
- [MSDN: IMECHARPOSITION](https://learn.microsoft.com/en-us/windows/win32/api/imm/ns-imm-imecharposition)
- [MSDN: ImmGetCandidateWindow](https://learn.microsoft.com/en-us/windows/win32/api/imm/nf-imm-immgetcandidatewindow)
- [MSDN: CANDIDATEFORM](https://learn.microsoft.com/en-us/windows/win32/api/imm/ns-imm-candidateform)
