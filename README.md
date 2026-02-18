# flutter_windows_ime_helper

修复 Flutter Windows 上搜狗、微信等第三方输入法候选框位置严重错误的问题。

## 问题背景

Flutter Windows 应用使用搜狗输入法时，候选词窗口经常出现在错误的位置（屏幕角落、上一次光标位置等）。

根本原因：搜狗通过 `WM_IME_REQUEST + IMR_QUERYCHARPOSITION` 向应用查询字符的精确屏幕坐标，而 Flutter engine 的对应处理函数目前是空实现（[issue #74547](https://github.com/flutter/flutter/issues/74547)）。

本插件通过 `SetWindowSubclass` 拦截该消息，并回答正确的坐标，从而修复候选框位置。

## 使用方式

### 1. 添加依赖

```yaml
# pubspec.yaml
dependencies:
  flutter_windows_ime_helper:
    path: ../flutter_windows_ime_helper  # 或发布后的版本号
```

### 2. 在自定义 EditableText 中接入

在 `_updateComposingRectIfNeeded` 方法末尾添加调用：

```dart
import 'package:flutter_windows_ime_helper/flutter_windows_ime_helper.dart';

void _updateComposingRectIfNeeded() {
  // ... Flutter 原有代码不动 ...

  // 新增：推送字符坐标给插件，供搜狗等输入法查询
  FlutterWindowsImeHelper.updateComposingPositions(
    renderEditable,
    _value.composing,
  );
}
```

仅在 Windows 平台执行，其他平台无操作。

## 原理

详见 [DESIGN.md](./DESIGN.md)。

## 平台支持

| 平台 | 支持 |
|------|------|
| Windows | ✅ |
| macOS | — |
| Linux | — |
| Android | — |
| iOS | — |
| Web | — |

## 相关链接

- [Flutter issue #74547](https://github.com/flutter/flutter/issues/74547)
- [MSDN: WM_IME_REQUEST](https://learn.microsoft.com/en-us/windows/win32/intl/wm-ime-request)
- [MSDN: IMECHARPOSITION](https://learn.microsoft.com/en-us/windows/win32/api/imm/ns-imm-imecharposition)
