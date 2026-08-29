using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// 編集子ウィジェット(値側の矩形。例: アセット参照 = サムネ+名前+操作ボタン)でのドロップ受付契約。
    /// 編集子がルート Control に <see cref="RowDropTarget.SetHandler"/> で付け、自分の DragOver/Drop から
    /// 呼ぶ(判定と適用を UI イベントから切り離す = ヘッドレステストの継ぎ目)。行の並べ替え
    /// (zen.detailrow)には関与しない。
    /// </summary>
    public interface IRowDropHandler
    {
        /// <summary>このデータを受けられるか(受けられるなら Copy/Move 等、無関係なら None)。</summary>
        DragDropEffects Query(IDataObject data);

        /// <summary>ドロップ適用。受けたら true(呼び手が Handled にする)。</summary>
        bool Drop(IDataObject data);
    }

    /// <summary>編集子 Control に行ドロップハンドラを付けるための添付プロパティ。</summary>
    public static class RowDropTarget
    {
        public static readonly AttachedProperty<IRowDropHandler?> HandlerProperty =
            AvaloniaProperty.RegisterAttached<Control, IRowDropHandler?>("Handler", typeof(RowDropTarget));

        public static void SetHandler(Control control, IRowDropHandler? handler) => control.SetValue(HandlerProperty, handler);

        public static IRowDropHandler? GetHandler(Control control) => control.GetValue(HandlerProperty);

        /// <summary>デリゲート束からハンドラを作る(編集子側のローカル関数をそのまま包む)。</summary>
        public static IRowDropHandler Create(Func<IDataObject, DragDropEffects> query, Func<IDataObject, bool> drop)
            => new DelegateHandler(query, drop);

        private sealed class DelegateHandler : IRowDropHandler
        {
            private readonly Func<IDataObject, DragDropEffects> _query;
            private readonly Func<IDataObject, bool> _drop;

            public DelegateHandler(Func<IDataObject, DragDropEffects> query, Func<IDataObject, bool> drop)
            {
                _query = query;
                _drop = drop;
            }

            public DragDropEffects Query(IDataObject data) => _query(data);

            public bool Drop(IDataObject data) => _drop(data);
        }
    }
}
