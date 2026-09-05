using System;
using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.PropertyMatrix
{
    /// <summary>
    /// マトリクスの 1 行 = ロード済みアセット 1 個。セル編集子と詳細パネルはどちらも <see cref="Target"/>
    /// (write-through の <see cref="NativeTarget"/>)越しに同じインスタンスへ書くので、値の真実は
    /// アセット本体だけ。表示の追従は <see cref="ValuesChanged"/>(アセットの INPC + 編集子からの明示通知)で行う。
    /// </summary>
    public sealed partial class PropertyMatrixRow : ObservableObject
    {
        public required AssetId AssetId { get; init; }
        public required string Name { get; init; }
        public required string VirtualPath { get; init; }
        public required string TypeName { get; init; }
        public required Asset Asset { get; init; }
        public required ZnClass Class { get; init; }
        public required NativeTarget Target { get; init; }

        /// <summary>未保存編集あり(AssetManager の dirty 索引をミラー)。</summary>
        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        partial void OnIsDirtyChanged(bool value) => OnPropertyChanged(nameof(DirtyMark));

        /// <summary>表の名前列に出す未保存マーク。</summary>
        public string DirtyMark => IsDirty ? "●" : string.Empty;

        /// <summary>
        /// この行のアセット値が(どこかで)変わった。可視セルの編集子はこれで再読込する。
        /// 発火元はアセットの PropertyChanged と、INPC を持たないアセット向けの明示通知(<see cref="RaiseValuesChanged"/>)。
        /// </summary>
        public event Action? ValuesChanged;

        private PropertyChangedEventHandler? _handler;

        public void RaiseValuesChanged() => ValuesChanged?.Invoke();

        /// <summary>アセットの INPC を購読する(行が表に載っている間だけ)。</summary>
        internal void Attach()
        {
            if (_handler != null)
            {
                return;
            }
            _handler = (_, _) => ValuesChanged?.Invoke();
            Asset.PropertyChanged += _handler;
        }

        internal void Detach()
        {
            if (_handler == null)
            {
                return;
            }
            Asset.PropertyChanged -= _handler;
            _handler = null;
        }

        /// <summary>行フィルタ(検索欄)の照合対象。</summary>
        public bool Matches(string query) =>
            string.IsNullOrWhiteSpace(query)
            || Name.Contains(query, StringComparison.OrdinalIgnoreCase)
            || VirtualPath.Contains(query, StringComparison.OrdinalIgnoreCase)
            || TypeName.Contains(query, StringComparison.OrdinalIgnoreCase);
    }
}
