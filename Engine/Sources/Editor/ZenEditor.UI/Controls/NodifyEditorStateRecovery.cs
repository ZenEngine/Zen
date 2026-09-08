using Avalonia.Input;
using Avalonia.Interactivity;
using Nodify;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// NodifyAvalonia 6.6 の状態機械はポインタキャプチャを取らないため、選択/パン/切断の最中に
    /// ウィンドウ外でボタンを離す(またはジェスチャ中にグラフが組み替わる)と MouseUp が届かず
    /// Selecting/Panning/Cutting 状態が固着する。固着中は右ドラッグ(パン)が無反応になる一方、
    /// ホイールズームは状態と無関係なので効き続ける — という紛らわしい壊れ方をする。
    /// パン中はカーソルを差し替えている都合上、固着すると「移動カーソルのまま戻らない」形でも出る。
    ///
    /// 上流(6.6.0 が最新)に修正が無いため、消費側での回収パッチ。3 つの契機で拾う:
    ///   - PointerMoved  : ボタンが 1 つも押されていないのに編集状態が残っている(取り残しの本命)
    ///   - PointerReleased: 離した結果ボタンが 0 個になったのに状態が残っている
    ///   - PointerCaptureLost / PointerExited: 外へ持って行かれた/出て行った
    /// 正常なドラッグ中はボタンが押されたままなので無干渉。
    /// </summary>
    public static class NodifyEditorStateRecovery
    {
        /// <summary>エディタへ回収ハンドラを付ける(MaterialEditor / ReferenceViewer の初期化で 1 回)。</summary>
        public static void Attach(NodifyEditor editor)
        {
            editor.AddHandler(InputElement.PointerMovedEvent, (_, e) =>
            {
                if (!AnyButtonPressed(e.GetCurrentPoint(editor).Properties))
                {
                    Recover(editor);
                }
            }, RoutingStrategies.Tunnel, handledEventsToo: true);

            // 離した時点で拾う(次の PointerMoved を待たない = カーソルが一瞬も取り残されない)。
            editor.AddHandler(InputElement.PointerReleasedEvent, (_, e) =>
            {
                if (!AnyButtonPressed(e.GetCurrentPoint(editor).Properties))
                {
                    Recover(editor);
                }
            }, RoutingStrategies.Tunnel, handledEventsToo: true);

            // ポインタを他所へ持って行かれた/エディタから出た。以降 PointerMoved は届かないので
            // ここで畳んでおかないと、戻ってくるまで移動カーソルのまま残る。
            editor.AddHandler(InputElement.PointerCaptureLostEvent,
                (_, _) => Recover(editor), RoutingStrategies.Tunnel, handledEventsToo: true);
            editor.AddHandler(InputElement.PointerExitedEvent, (_, e) =>
            {
                if (!AnyButtonPressed(e.GetCurrentPoint(editor).Properties))
                {
                    Recover(editor);
                }
            }, RoutingStrategies.Tunnel, handledEventsToo: true);
        }

        private static bool AnyButtonPressed(PointerPointProperties properties) =>
            properties.IsLeftButtonPressed || properties.IsRightButtonPressed || properties.IsMiddleButtonPressed;

        /// <summary>取り残された編集状態を Default へ戻す。何も残っていなければ何もしない。</summary>
        private static void Recover(NodifyEditor editor)
        {
            if (!editor.IsSelecting && !editor.IsPanning && !editor.IsCutting)
            {
                return;
            }
            editor.PopAllStates();
            // カーソルは IsPanning の変化を購読して戻す作りだが、状態機械が
            // IsPanning を落とさないまま畳まれる場合に備えて明示的にも継承へ戻す。
            editor.Cursor = null;
        }
    }
}
