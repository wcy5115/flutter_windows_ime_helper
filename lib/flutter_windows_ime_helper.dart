import 'dart:io';

import 'package:flutter/foundation.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';

void _dartLog(String msg) {
  try {
    File(r'C:\Users\wcy51\Desktop\dart_ime_debug.txt')
        .writeAsStringSync('$msg\n', mode: FileMode.append);
  } catch (_) {}
}

/// 修复 Flutter Windows 上第三方输入法（搜狗等）候选框位置错误的问题。
///
/// ## 原理
///
/// Windows IME 通过 `WM_IME_REQUEST + IMR_QUERYCHARPOSITION` 消息
/// 向应用查询光标的屏幕坐标。
/// Flutter engine 的 `OnImeRequest` 函数目前是空实现（issue #74547），
/// 导致搜狗等依赖此接口的输入法无法正确定位候选框。
///
/// 本插件通过 `SetWindowSubclass` 拦截该消息，并用从 Dart 层
/// 每帧主动推送的光标坐标来回答，从而修复候选框位置。
///
/// ## 使用方式
///
/// 在自定义 `EditableText` 的每帧回调中调用：
///
/// ```dart
/// FlutterWindowsImeHelper.updateCursorPosition(
///   renderEditable,
///   _value.selection.baseOffset,
/// );
/// ```
///
/// 通常放在 `_updateComposingRectIfNeeded` 方法末尾。
/// 文字输入连接关闭时调用 [clearPositions]。
class FlutterWindowsImeHelper {
  FlutterWindowsImeHelper._();

  static const MethodChannel _channel =
      MethodChannel('flutter_windows_ime_helper');

  /// 每帧调用，将当前光标的屏幕坐标推送给 C++ 插件。
  ///
  /// Windows IME 查询 `IMR_QUERYCHARPOSITION` 时，C++ 插件用这里缓存的
  /// 坐标来回答，使候选框跟随光标。
  ///
  /// 不依赖 `TextEditingValue.composing`：Flutter Windows 平台上该字段
  /// 始终为无效值（`TextRange(-1, -1)`），无法用于判断 IME 状态。
  /// 直接用光标偏移量计算坐标，每帧刷新，始终保持最新位置。
  ///
  /// [renderEditable] 当前文字渲染组件（`EditableTextState.renderEditable`）。
  /// [cursorOffset] 当前光标在文本中的字符偏移量（`_value.selection.baseOffset`）。
  ///
  /// 仅在 Windows 平台执行，其他平台调用此方法是无操作。
  static void updateCursorPosition(
    RenderEditable renderEditable,
    int cursorOffset,
  ) {
    if (defaultTargetPlatform != TargetPlatform.windows) return;

    // 取光标所在字符的矩形（RenderEditable 局部坐标系，逻辑像素）
    final Rect caretRect = renderEditable.getLocalRectForCaret(
      TextPosition(offset: cursorOffset),
    );

    // 变换到 Flutter 根坐标系（以 Flutter 窗口左上角为原点，逻辑像素）
    final Matrix4 transform = renderEditable.getTransformTo(null);
    final Offset topLeft = MatrixUtils.transformPoint(transform, caretRect.topLeft);

    _dartLog('[IMEHelper] updateCursorPosition offset=$cursorOffset '
        'caretRect=$caretRect → screen=(${topLeft.dx.toStringAsFixed(1)}, ${topLeft.dy.toStringAsFixed(1)})');

    // dwCharPos=0：光标位置本身
    // C++ 的 CACHE LATEST 逻辑保证任意 dwCharPos 查询都能命中这条记录
    _channel.invokeMethod<void>('updateCharPositions', {
      '0': {
        'x': topLeft.dx,
        'y': topLeft.dy,
        'w': caretRect.width,
        'h': caretRect.height,
      },
    });
  }

  /// 文字输入连接关闭时调用，清空 C++ 的坐标缓存。
  ///
  /// 通常在 `EditableText` 失去焦点或 `TextInputConnection` 关闭时调用。
  static void clearPositions() {
    if (defaultTargetPlatform != TargetPlatform.windows) return;
    _dartLog('[IMEHelper] clearPositions');
    _channel.invokeMethod<void>('clearCharPositions');
  }
}
