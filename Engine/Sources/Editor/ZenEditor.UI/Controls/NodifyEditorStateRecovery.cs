using Avalonia.Input;
using Avalonia.Interactivity;
using Nodify;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// NodifyAvalonia 6.6 の状態機械はポインタキャプチャを取らないため、選択/パンの最中に
    /// ウィンドウ外でボタンを離す(またはジェスチャ中にグラフが組み替わる)と MouseUp が届かず
    /// Selecting/Panning 状態が固着する。固着中は右ドラッグ(パン)が無反応になる一方、
    /// ホイールズームは状態と無関係なので効き続ける — という紛らわしい壊れ方をする。
    ///
    /// 上流(6.6.0 が最新)に修正が無いため、消費側での回収パッチ:
    /// 「ボタンが 1 つも押されていないのに編集状態が残っている」PointerMoved を観測したら
    /// 状態スタックを畳んで Default に戻す。正常なドラッグ中はボタンが押されているので無干渉。
    /// </summary>
    public static class NodifyEditorStateRecovery
    {
        /// <summary>エディタへ回収ハンドラを付ける(MaterialEditor / ReferenceViewer の初期化で 1 回)。</summary>
        public static void Attach(NodifyEditor editor)
        {
            editor.AddHandler(InputElement.PointerMovedEvent, (_, e) =>
            {
                PointerPointProperties properties = e.GetCurrentPoint(editor).Properties;
                if (!properties.IsLeftButtonPressed
                    && !properties.IsRightButtonPressed
                    && !properties.IsMiddleButtonPressed
                    && (editor.IsSelecting || editor.IsPanning))
                {
                    editor.PopAllStates(); // 取り残された Selecting/Panning を Default へ戻す
                }
            }, RoutingStrategies.Tunnel, handledEventsToo: true);
        }
    }
}
