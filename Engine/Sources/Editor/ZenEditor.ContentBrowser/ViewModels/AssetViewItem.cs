using System;
using Avalonia.Media.Imaging;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;

namespace ZenEditor.ContentBrowser.ViewModels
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
        public AssetTypeId TypeId => Item.TypeId;

        /// <summary>アセットの安定 id(.znasset ヘッダ由来)。Empty=フォルダ/不明。開く/参照に使う。</summary>
        public AssetId AssetId => Item.AssetId;

        /// <summary>仮想パス(実フォルダ/アセット)または仮想ノードのキー。</summary>
        public string VirtualPath => Item.Path;

        // Bitmap は弱参照で持つ。可視中は Image.Source が、warm 集合内は ThumbnailService が強参照するので生存し、
        // 両方から外れたものは GC が回収する(巨大フォルダを全スクロールしても各 item が Bitmap を握り続けない)。
        private WeakReference<Bitmap>? _thumbnail;
        private bool _loading;

        /// <summary>
        /// サムネイル(.znasset の Thumbnail セクション由来)。無ければ <see cref="Glyph"/> にフォールバック。
        /// <b>get(= タイルが可視化されてバインドが評価された時)に遅延読み込みを起動する</b>ので、
        /// 検索/巨大フォルダで全件のサムネを先読みしない(可視分だけ読む。UE の FAssetThumbnailPool 流)。
        /// GC 済み(warm 集合からも表示からも外れた)なら再可視時の get で読み直す。
        /// </summary>
        public Bitmap? Thumbnail
        {
            get
            {
                if (_thumbnail is not null && _thumbnail.TryGetTarget(out Bitmap? bitmap))
                {
                    return bitmap; // 生存中
                }
                // 未読 or GC 済み。可視化時のこの get で(再)読み込みを起動する。
                if (!_loading && ThumbnailLoader is { } load)
                {
                    _loading = true;
                    load(this);
                }
                return null;
            }
            set
            {
                _loading = false;
                _thumbnail = value is null ? null : new WeakReference<Bitmap>(value);
                OnPropertyChanged();
                OnPropertyChanged(nameof(HasThumbnail));
            }
        }

        public bool HasThumbnail => _thumbnail is not null && _thumbnail.TryGetTarget(out _);

        /// <summary>サムネ読み込みを起動するコールバック(可視化時に1回だけ呼ばれる)。VM が設定する。</summary>
        internal Action<AssetViewItem>? ThumbnailLoader { get; set; }

        // ホバー時の簡易情報(型/パス/サイズ等)。タイルのバインド評価時(=可視化時)に 1 回だけ組んで
        // キャッシュする(仮想化により可視ぶんに限られるので FileInfo 程度のコストは許容)。
        private string? _tooltip;
        private bool _tooltipBuilt;

        /// <summary>ホバー時のツールチップ本文(null = 出さない)。中身は VM の TooltipProvider が組む。</summary>
        public string? Tooltip
        {
            get
            {
                if (!_tooltipBuilt)
                {
                    _tooltipBuilt = true;
                    _tooltip = TooltipProvider?.Invoke(this);
                }
                return _tooltip;
            }
        }

        /// <summary>ツールチップ本文を組むコールバック(VM が設定。null を返すと非表示)。</summary>
        internal Func<AssetViewItem, string?>? TooltipProvider { get; set; }

        /// <summary>型の表示名(VM が設定。フォルダ・不明は null)。</summary>
        public string? TypeName { get; internal set; }

        /// <summary>
        /// リスト表示の 2 行目(型 · 場所)。書式は共有の行 <see cref="ZenEditor.AssetTools.Controls.AssetRow"/> と同じ
        /// (詳細パネルのアセットピッカーと同じ見た目)。
        /// </summary>
        public string RowSubtitle
        {
            get
            {
                string path = VirtualPath.Replace('\\', '/');
                int slash = path.LastIndexOf('/');
                string location = slash > 0 ? path.Substring(0, slash) : string.Empty;
                return ZenEditor.AssetTools.Controls.AssetRow.FormatSubtitle(IsFolder ? "フォルダ" : TypeName ?? "Unknown", location);
            }
        }

        /// <summary>タイル下部の型識別バーの色。VM が設定する(null = 非表示。フォルダ等)。</summary>
        public Avalonia.Media.IBrush? TypeColor { get; internal set; }

        public bool ShowTypeColor => TypeColor != null;

        public Avalonia.Media.IImage FallbackIcon => Item.Kind switch
        {
            ContentItemKind.VirtualFolder => ZenEditor.AssetTools.AssetTypeIcons.Favorites,
            ContentItemKind.Folder => ZenEditor.AssetTools.AssetTypeIcons.Folder,
            _ => ZenEditor.AssetTools.AssetTypeIcons.Resolve(TypeId),
        };

        /// <summary>サムネが無いときのフォールバックグリフ。お気に入りは ⭐。</summary>
        public string Glyph => Item.Kind switch
        {
            ContentItemKind.VirtualFolder => "⭐",
            ContentItemKind.Folder => "📁",
            _ => "📄",
        };

        /// <summary>未保存編集マーク(*)の表示キャッシュ。truth は AssetManager/編集セッション側。VM が同期する。</summary>
        [ObservableProperty]
        public partial bool IsDirty { get; set; }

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
            _tooltipBuilt = false; // 名前が変わったのでツールチップは組み直し
            OnPropertyChanged(nameof(Tooltip));
            EndEditing();
        }

        public void EndEditing()
        {
            IsEditing = false;
            HasError = false;
        }
    }
}
