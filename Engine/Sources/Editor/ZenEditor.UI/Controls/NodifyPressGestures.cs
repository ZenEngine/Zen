using System;
using Avalonia.Input;
using Nodify;
using Nodify.Compatibility;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// NodifyAvalonia 6.6 の既定ジェスチャ(<c>MouseGesture(LeftClick)</c>)は押下の <c>ClickCount</c> を見ており、
    /// 2 回目の押下は LeftDoubleClick、3 回目以降は None に化けて**一致しない**。
    /// そのため「ダブルクリック時間内に同じ場所をもう一度押す」と、ピンからの配線ドラッグ・ノードの選択/移動・
    /// 範囲選択が**黙って始まらない**(同じ出力ピンから続けて何本も引く/失敗してすぐ引き直す、で必ず踏む。
    /// 体感は「繋がったり繋がらなかったり」)。
    ///
    /// ここではそれらを「押した回数を問わず、左ボタン+修飾キー一致」のジェスチャへ差し替える。
    /// ダブルクリックを意味として使うもの(配線の Split = <c>Connection.Split</c>)は触らない。
    /// ダブルクリックでの名前編集(EditableLabel)は Avalonia の DoubleTapped(押下の処理済みに関係なく発火)なので影響しない。
    /// </summary>
    public static class NodifyPressGestures
    {
        /// <summary>
        /// Nodify のグローバルなジェスチャ設定(<see cref="EditorGestures.Mappings"/>)へ適用する。
        /// 設定は全 NodifyEditor 共有の静的状態なので、各エディタの static ctor から何度呼んでもよい(冪等)。
        /// </summary>
        public static void Apply()
        {
            EditorGestures mappings = EditorGestures.Mappings;

            // ピンからの配線ドラッグ / Alt+クリックでピンの配線を外す。
            mappings.Connector.Connect.Value = new LeftPress(KeyModifiers.None);
            mappings.Connector.Disconnect.Value = new LeftPress(KeyModifiers.Alt);

            // ノードの選択と移動(Drag は Selection の各 ref を束ねた AnyGesture なので、ref の差し替えで追従する)。
            ApplySelection(mappings.ItemContainer.Selection);
            // 背景からの範囲選択。
            ApplySelection(mappings.Editor.Selection);
        }

        // Invert(既定 Ctrl)はエディタ側で Ctrl+Shift へ退避していることがあるので、今の修飾キーを保って差し替える。
        private static void ApplySelection(EditorGestures.SelectionGestures selection)
        {
            selection.Replace.Value = new LeftPress(ModifiersOf(selection.Replace.Value, KeyModifiers.None));
            selection.Remove.Value = new LeftPress(ModifiersOf(selection.Remove.Value, KeyModifiers.Alt));
            selection.Append.Value = new LeftPress(ModifiersOf(selection.Append.Value, KeyModifiers.Shift));
            selection.Invert.Value = new LeftPress(ModifiersOf(selection.Invert.Value, KeyModifiers.Control));
        }

        private static KeyModifiers ModifiersOf(InputGesture gesture, KeyModifiers fallback) => gesture switch
        {
            LeftPress press => press.Modifiers,
            MouseGesture mouse => mouse.Modifiers,
            _ => fallback,
        };

        /// <summary>左ボタンの押下/離しに、クリック回数を問わず一致する(修飾キーは完全一致)。</summary>
        public sealed class LeftPress : InputGesture
        {
            public LeftPress(KeyModifiers modifiers) => Modifiers = modifiers;

            public KeyModifiers Modifiers { get; }

            public override bool Matches(object targetElement, EventArgs inputEventArgs) =>
                inputEventArgs is Nodify.Compatibility.MouseButtonEventArgs e
                && e.ChangedButton == MouseButton.Left
                && e.KeyModifiers == Modifiers;
        }
    }
}
