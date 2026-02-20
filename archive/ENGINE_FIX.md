# Flutter Engine Fix: 实现 IMR_QUERYCHARPOSITION

## 摘要

**引擎修复 = 把 `flutter_windows_ime_helper` 插件的逻辑直接嵌入引擎内部，两处 bug 各打一个补丁。**

1. **修改一**（`text_input_manager.cc:167`）：把守卫从整体 `return` 拆分——`ImmSetCandidateWindow` 不受 `!ime_active_` 约束，始终写 HIMC；`ImmSetCompositionWindow` 保留守卫（最小改动）。

2. **修改二**（`flutter_window.cc:735`）：在 `WM_IME_REQUEST` 的 case 里，遇到 `IMR_QUERYCHARPOSITION` 时内联读 HIMC、填 `IMECHARPOSITION` 结构体、返回 `TRUE`——不改 `OnImeRequest` 签名，逻辑和插件的 `SubclassProc` 几乎一字不差。

3. **可选优化**：组字锚点（`is_composing_` + `composing_anchor_`），防止候选框在输入过程中随 composing region 扩展右漂。

改动规模 60 行以内，不改任何函数签名，不改 Dart 层，不加 Channel。问题背景见 `ENGINE_BUG.md`。

---

## 一、方案概述

**本质：把本插件（`flutter_windows_ime_helper`）的逻辑嵌入 Flutter engine 内部。**

本插件通过 `SetWindowSubclass` 从外部拦截 `WM_IME_REQUEST`，读取 HIMC 坐标后回答搜狗。
引擎修复做的事情完全相同，只是在 `HandleMessage` 内部直接处理，并顺手去掉导致 HIMC 过期的 `ime_active_` 守卫。

两步缺一不可：

| 步骤 | 作用 |
|------|------|
| 去掉 `ImmSetCandidateWindow` 前的 `!ime_active_` 守卫 | 让 HIMC 在两次组字之间也保持最新坐标 |
| 实现 `IMR_QUERYCHARPOSITION` 处理 | 读 HIMC，填 `IMECHARPOSITION`，返回 `TRUE` |

不需要改任何函数签名，不需要新增 Channel，不需要改 Dart 层。

---

## 二、修改 1：去掉 `ime_active_` 守卫

**文件**：`shell/platform/windows/text_input_manager.cc`，第 166–183 行

`MoveImeWindow` 中对 `ImmSetCandidateWindow` 的调用被 `ime_active_` 守卫拦截，导致两次组字之间 HIMC 不更新（详见 `ENGINE_BUG.md` 第三节）。

**当前代码**（`text_input_manager.cc:166`）：

```cpp
void TextInputManager::MoveImeWindow(HIMC imm_context) {
  if (GetFocus() != window_handle_ || !ime_active_) {
    return;   // ← !ime_active_ 导致组字结束后 HIMC 冻结
  }
  LONG left   = caret_rect_.left();
  LONG top    = caret_rect_.top();
  LONG right  = caret_rect_.right();
  LONG bottom = caret_rect_.bottom();
  ::SetCaretPos(left, bottom);

  COMPOSITIONFORM composition_form = {CFS_POINT, {left, top}};
  ::ImmSetCompositionWindow(imm_context, &composition_form);

  CANDIDATEFORM candidate_form = {
      0, CFS_EXCLUDE, {left, bottom}, {left, top, right, bottom}};
  ::ImmSetCandidateWindow(imm_context, &candidate_form);
}
```

**修改后（推荐方案：仅对 `ImmSetCandidateWindow` 去掉 `!ime_active_` 限制）**：

```cpp
void TextInputManager::MoveImeWindow(HIMC imm_context) {
  if (GetFocus() != window_handle_) {
    return;   // 保留：窗口未聚焦时不更新
  }
  LONG left   = caret_rect_.left();
  LONG top    = caret_rect_.top();
  LONG right  = caret_rect_.right();
  LONG bottom = caret_rect_.bottom();

  // 候选框位置：始终更新，供 IMR_QUERYCHARPOSITION 读取
  CANDIDATEFORM candidate_form = {
      0, CFS_EXCLUDE, {left, bottom}, {left, top, right, bottom}};
  ::ImmSetCandidateWindow(imm_context, &candidate_form);

  if (ime_active_) {
    // 组字窗口和系统插入符：仅在组字期间更新（保守，最小改动）
    ::SetCaretPos(left, bottom);
    COMPOSITIONFORM composition_form = {CFS_POINT, {left, top}};
    ::ImmSetCompositionWindow(imm_context, &composition_form);
  }
}
```

此方案只解除对 `ImmSetCandidateWindow` 的 `!ime_active_` 限制，保留了 `GetFocus()` 检查和组字窗口的原有守卫，对现有行为改动最小。

---

## 三、修改 2：实现 `IMR_QUERYCHARPOSITION` 处理

**文件**：`shell/platform/windows/flutter_window.cc`，第 735–737 行

在 `WM_IME_REQUEST` 的消息分发处，对 `IMR_QUERYCHARPOSITION` 内联处理，**不改 `OnImeRequest` 签名**。

**当前代码**（`flutter_window.cc:735`）：

```cpp
case WM_IME_REQUEST:
  OnImeRequest(message, wparam, lparam);
  break;   // → 落入 Win32DefWindowProc，返回 0 = FALSE（等于告诉搜狗"不知道"）
```

**修改后**：

```cpp
case WM_IME_REQUEST:
  if (wparam == IMR_QUERYCHARPOSITION) {
    auto* cp = reinterpret_cast<IMECHARPOSITION*>(lparam);
    if (cp && cp->dwSize >= sizeof(IMECHARPOSITION)) {
      HIMC himc = ::ImmGetContext(window_handle_);
      if (himc) {
        CANDIDATEFORM cf = {};
        const bool ok = ::ImmGetCandidateWindow(himc, 0, &cf);
        ::ImmReleaseContext(window_handle_, himc);

        const LONG h = cf.rcArea.bottom - cf.rcArea.top;
        if (ok && h > 0) {
          // rcArea 是 client 坐标（物理像素），转为屏幕绝对坐标
          POINT pt = {cf.rcArea.left, cf.rcArea.top};
          ::ClientToScreen(window_handle_, &pt);

          cp->pt          = pt;
          cp->cLineHeight = static_cast<UINT>(h);

          // rcDocument = Flutter 窗口 client 区域的屏幕绝对坐标
          RECT doc = {};
          ::GetClientRect(window_handle_, &doc);
          ::MapWindowPoints(window_handle_, nullptr,
                            reinterpret_cast<LPPOINT>(&doc), 2);
          cp->rcDocument = doc;

          return TRUE;   // 成功回答搜狗
        }
      }
    }
    return FALSE;   // 无法回答（HIMC 未初始化等极少数情况）
  }
  OnImeRequest(message, wparam, lparam);  // 其余子消息留给未来实现
  return 0;
```

这段逻辑与本插件 `SubclassProc` 中处理 `IMR_QUERYCHARPOSITION` 的代码几乎完全一致（`flutter_windows_ime_helper_plugin.cpp:93–147`），只是从 `SetWindowSubclass` 回调搬到了 `HandleMessage` 内部。

注意：`HandleMessage` 中其他 case 可以访问 `window_handle_`（私有成员），这里直接使用即可，无需额外参数。

---

## 四、可选优化：组字锚点（防止候选框右漂）

某些 IME 在组字过程中持续发 `IMR_QUERYCHARPOSITION`，若每次都返回实时坐标，候选框会随 composing region 扩展右移（因为引擎每帧用光标末尾坐标更新 HIMC）。

解决办法：在 `WM_IME_STARTCOMPOSITION` 时快照一次坐标，组字期间固定返回该快照。

**`flutter_window.h`**（新增私有成员，无需暴露到外部）：

```cpp
// 组字期间固定候选框位置（防右漂）
bool  is_composing_          = false;
POINT composing_anchor_      = {};
UINT  composing_line_height_ = 20;
```

**`flutter_window.cc`** 的 `OnImeStartComposition`（第 829 行附近）：

```cpp
void FlutterWindow::OnImeStartComposition(UINT const message,
                                          WPARAM const wparam,
                                          LPARAM const lparam) {
  text_input_manager_->CreateImeWindow();   // 原有逻辑（写 HIMC）
  OnComposeBegin();                         // 原有逻辑

  // 快照本次组字的起始光标坐标
  is_composing_ = true;
  composing_anchor_ = {};
  HIMC himc = ::ImmGetContext(window_handle_);
  if (himc) {
    CANDIDATEFORM cf = {};
    if (::ImmGetCandidateWindow(himc, 0, &cf)) {
      const LONG h = cf.rcArea.bottom - cf.rcArea.top;
      if (h > 0) {
        POINT pt = {cf.rcArea.left, cf.rcArea.top};
        ::ClientToScreen(window_handle_, &pt);
        composing_anchor_      = pt;
        composing_line_height_ = static_cast<UINT>(h);
      }
    }
    ::ImmReleaseContext(window_handle_, himc);
  }
}
```

**`flutter_window.cc`** 的 `OnImeEndComposition`（第 871 行附近）：

```cpp
void FlutterWindow::OnImeEndComposition(UINT const message,
                                        WPARAM const wparam,
                                        LPARAM const lparam) {
  text_input_manager_->DestroyImeWindow();   // 原有逻辑
  OnComposeEnd();                            // 原有逻辑

  // 清除组字锚点
  is_composing_     = false;
  composing_anchor_ = {};
}
```

**`IMR_QUERYCHARPOSITION` 处理器**中，在读 HIMC 之前加锚点判断：

```cpp
if (wparam == IMR_QUERYCHARPOSITION) {
  auto* cp = reinterpret_cast<IMECHARPOSITION*>(lparam);
  if (cp && cp->dwSize >= sizeof(IMECHARPOSITION)) {
    RECT doc = {};
    ::GetClientRect(window_handle_, &doc);
    ::MapWindowPoints(window_handle_, nullptr,
                      reinterpret_cast<LPPOINT>(&doc), 2);

    // 组字期间：返回锚点坐标，防止候选框随输入扩展右漂
    if (is_composing_ && (composing_anchor_.x || composing_anchor_.y)) {
      cp->pt          = composing_anchor_;
      cp->cLineHeight = composing_line_height_;
      cp->rcDocument  = doc;
      return TRUE;
    }

    // 非组字期间：从 HIMC 读取实时坐标
    HIMC himc = ::ImmGetContext(window_handle_);
    if (himc) {
      CANDIDATEFORM cf = {};
      const bool ok = ::ImmGetCandidateWindow(himc, 0, &cf);
      ::ImmReleaseContext(window_handle_, himc);
      const LONG h = cf.rcArea.bottom - cf.rcArea.top;
      if (ok && h > 0) {
        POINT pt = {cf.rcArea.left, cf.rcArea.top};
        ::ClientToScreen(window_handle_, &pt);
        cp->pt          = pt;
        cp->cLineHeight = static_cast<UINT>(h);
        cp->rcDocument  = doc;
        return TRUE;
      }
    }
  }
  return FALSE;
}
```

这与本插件 `SubclassProc` 中的 `is_composing_` / `composing_anchor_` 逻辑完全对应。

---

## 五、变更摘要

| 文件 | 改动位置 | 说明 |
|------|---------|------|
| `text_input_manager.cc:167` | 守卫从 `GetFocus()!=hwnd\|\|!ime_active_` 拆分，`ImmSetCandidateWindow` 不受 `!ime_active_` 约束 | HIMC 在组字间隔期也始终最新 |
| `flutter_window.cc:735` | `WM_IME_REQUEST` case 内联处理 `IMR_QUERYCHARPOSITION` | 读 HIMC，返回 `TRUE` |
| `flutter_window.h` | 可选：新增 `is_composing_`、`composing_anchor_`、`composing_line_height_` | 防候选框右漂 |
| `flutter_window.cc:829` | 可选：`OnImeStartComposition` 末尾快照锚点 | 同上 |
| `flutter_window.cc:871` | 可选：`OnImeEndComposition` 末尾清除锚点 | 同上 |

预计代码改动在 60 行以内。**不改任何函数签名，不改 Dart 层，不加 Channel。**

---

## 六、与本插件的关系

| | 本插件 | 引擎修复 |
|--|--------|----------|
| 拦截方式 | `SetWindowSubclass`（从外部） | `HandleMessage` 内部（第 735 行） |
| 读取坐标 | Dart MethodChannel 推送（绕过 HIMC） | HIMC（去掉守卫后始终准确） |
| 组字锚点 | `is_composing_` + `composing_anchor_`（plugin.cpp:72–91） | 同上（移入引擎） |
| 适用范围 | 需手动在自定义 `EditableText` 中接入 | 对所有 Flutter Windows 文字输入生效 |

引擎修复合并后，本插件可退化为无操作或直接弃用。

---

## 七、参考资料

- [Flutter issue #74547](https://github.com/flutter/flutter/issues/74547)
- [MSDN: WM_IME_REQUEST](https://learn.microsoft.com/en-us/windows/win32/intl/wm-ime-request)
- [MSDN: IMECHARPOSITION](https://learn.microsoft.com/en-us/windows/win32/api/imm/ns-imm-imecharposition)
- [MSDN: ImmGetCandidateWindow](https://learn.microsoft.com/en-us/windows/win32/api/imm/nf-imm-immgetcandidatewindow)
- [MSDN: CANDIDATEFORM](https://learn.microsoft.com/en-us/windows/win32/api/imm/ns-imm-candidateform)
