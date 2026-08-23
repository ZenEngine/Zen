using System.Linq;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Nodify;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// NodifyAvalonia 6.6 の Connector はアンカー座標(接続線の端点)をレイアウト時に計算し、
    /// 以後はノードの Location/サイズ変化でしか再計算しない。タブのドッキング解除/合流で
    /// ビューが別ウィンドウへ再ペアレントされると、差し替え途中の不完全なレイアウトで計算した
    /// アンカーが残り、接続線の始点がずれる(ノードを動かすと LocationChanged 経由で直る)。
    ///
    /// 上流に修正が無いため、消費側での回収パッチ:
    /// ビジュアルツリーへ再アタッチされたら、レイアウト確定後に全 Connector のアンカーを
    /// 計算し直す。通常の初回表示でも走るが、再計算は冪等なので無害。
    /// </summary>
    public static class NodifyAnchorRefresh
    {
        /// <summary>エディタへ回収ハンドラを付ける(MaterialEditor / ReferenceViewer の初期化で 1 回)。</summary>
        public static void Attach(NodifyEditor editor)
        {
            editor.AttachedToVisualTree += (_, _) =>
            {
                // 再ペアレント直後はレイアウト前なので、Loaded 優先度(レイアウト完了後)まで遅延する。
                Dispatcher.UIThread.Post(() =>
                {
                    foreach (Connector connector in editor.GetVisualDescendants().OfType<Connector>())
                    {
                        connector.UpdateAnchor();
                    }
                }, DispatcherPriority.Loaded);
            };
        }
    }
}
