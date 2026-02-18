import 'package:flutter/foundation.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';

/// 修复 Flutter Windows 上第三方输入法（搜狗等）候选框位置错误的问题。
///
/// ## 原理
///
/// Windows IME 通过 `WM_IME_REQUEST + IMR_QUERYCHARPOSITION` 消息
/// 向应用查询 composing 区域内指定字符的屏幕坐标。
/// Flutter engine 的 `OnImeRequest` 函数目前是空实现（issue #74547），
/// 导致搜狗等依赖此接口的输入法无法正确定位候选框。
///
/// 本插件通过 `SetWindowSubclass` 拦截该消息，并用从 Dart 层
/// 主动推送的字符坐标缓存来同步回答，从而修复候选框位置。
///
/// ## 使用方式
///
/// 在自定义 `EditableText` 的 composing 状态更新处调用：
///
/// ```dart
/// FlutterWindowsImeHelper.updateComposingPositions(
///   renderEditable,
///   _value.composing,
/// );
/// ```
///
/// 通常放在 `_updateComposingRectIfNeeded` 方法末尾。
class FlutterWindowsImeHelper {
  FlutterWindowsImeHelper._();

  static const MethodChannel _channel =
      MethodChannel('flutter_windows_ime_helper');

  /// composing 状态变化时调用，计算并推送每个字符的屏幕坐标给 C++ 插件。
  ///
  /// [renderEditable] 当前文字渲染组件（`EditableTextState.renderEditable`）。
  /// [composing] 当前 composing 区域（`TextEditingValue.composing`）。
  ///
  /// 仅在 Windows 平台执行，其他平台调用此方法是无操作。
  static void updateComposingPositions(
    RenderEditable renderEditable,
    TextRange composing,
  ) {
    if (defaultTargetPlatform != TargetPlatform.windows) return;

    // composing 区域为空（用户未在组字）→ 通知 C++ 清空缓存
    if (!composing.isValid || composing.isCollapsed) {
      _channel.invokeMethod<void>('clearCharPositions');
      return;
    }

    // 从 RenderEditable 局部坐标系到 Flutter 根坐标系的变换矩阵
    // Flutter 根坐标系：以 Flutter 窗口左上角为原点，单位为逻辑像素
    final Matrix4 transform = renderEditable.getTransformTo(null);

    final map = <String, Map<String, double>>{};

    for (int i = composing.start; i < composing.end; i++) {
      // 拿到第 i 个字符在 RenderEditable 局部坐标系的矩形
      final Rect? rect = renderEditable.getRectForComposingRange(
        TextRange(start: i, end: i + 1),
      );
      if (rect == null) continue;

      // 变换到 Flutter 根坐标系
      final Offset pt = MatrixUtils.transformPoint(transform, rect.topLeft);

      // key 为该字符在 composing 区域内的偏移（0-based）
      // 与 IMECHARPOSITION.dwCharPos 直接对应
      map['${i - composing.start}'] = {
        'x': pt.dx,
        'y': pt.dy,
        'w': rect.width,
        'h': rect.height,
      };
    }

    if (map.isNotEmpty) {
      _channel.invokeMethod<void>('updateCharPositions', map);
    }
  }
}
