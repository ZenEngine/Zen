using System;
using Avalonia.Media.Imaging;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;

namespace ZenEditor.ContentsBrowser.ViewModels
{
    /// <summary>グリッド1セル。<see cref="ContentItem"/> を包み、インライン編集状態を持つ。</summary>
    public partial class AssetViewItem : ObservableObject
    {
        // 確定後の表示名(実体に合わせて補正済み)。
        private string? _displayNameOverride;

        public AssetViewItem(ContentItem item)
        {
            Item = item;
        }

        public ContentItem Item { get; }

        /// <summary>まだ OS フォルダを作っていない「新規作成中」の仮アイテム(確定で実作成・取消で破棄)。</summary>
        public bool IsPendingCreate { get; set; }

        // コンテンツブラウザでは拡張子(.znasset 等)を表示しない。フォルダ名はそのまま。
        public string DisplayName => _displayNameOverride
            ?? (IsFolder ? Item.DisplayName : System.IO.Path.GetFileNameWithoutExtension(Item.DisplayName));

        public bool IsFolder => Item.IsFolder;

        /// <summary>アセット型 ID(.znasset ヘッダ由来)。型フィルタに使う。0=フォルダ/不明。</summary>
        public uint TypeId => Item.TypeId;

        /// <summary>アセットの安定 id(.znasset ヘッダ由来)。Empty=フォルダ/不明。開く/参照に使う。</summary>
        public AssetId AssetId => Item.AssetId;

        /// <summary>仮想パス(実フォルダ/アセット)または仮想ノードのキー。</summary>
        public string VirtualPath => Item.Path;

        /// <summary>サムネイル(.znasset の Thumbnail セクション由来)。無ければ <see cref="Glyph"/> にフォールバック。</summary>
        [ObservableProperty]
        public partial Bitmap? Thumbnail { get; set; }

        public bool HasThumbnail => Thumbnail != null;

        partial void OnThumbnailChanged(Bitmap? value) => OnPropertyChanged(nameof(HasThumbnail));

        /// <summary>サムネが無いときのフォールバックグリフ。お気に入りは ⭐。</summary>
        public string Glyph => Item.Kind switch
        {
            ContentItemKind.VirtualFolder => "⭐",
            ContentItemKind.Folder => "📁",
            _ => "📄",
        };

        [ObservableProperty]
        public partial bool IsEditing { get; set; }

        [ObservableProperty]
        public partial string EditingName { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool HasError { get; set; }

        /// <summary>編集中テキストの妥当性判定(VM が設定)。true=有効。</summary>
        public Func<string, bool>? Validator { get; set; }

        partial void OnEditingNameChanged(string value)
        {
            HasError = Validator != null && !Validator(value);
        }

        public void BeginRename()
        {
            EditingName = DisplayName;
            HasError = Validator != null && !Validator(EditingName);
            IsEditing = true;
        }

        public void ApplyName(string finalName)
        {
            _displayNameOverride = finalName;
            OnPropertyChanged(nameof(DisplayName));
            EndEditing();
        }

        public void EndEditing()
        {
            IsEditing = false;
            HasError = false;
        }
    }
}
