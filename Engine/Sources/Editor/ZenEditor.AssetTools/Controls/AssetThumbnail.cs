using System;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using Avalonia.VisualTree;
using ZenEditor.Core.Assets;

namespace ZenEditor.AssetTools.Controls
{
    /// <summary>
    /// アセットの見た目 1 単位 = サムネイル(無ければグリフ)+ 直下の**型識別バー**(+ 未保存バッジ)。
    /// コンテンツブラウザのタイル・詳細パネルの参照欄・ピッカーの候補行がすべてこれを使うので、
    /// 「画像と型色は別持ちで、表示側が合成する」(UE の SAssetThumbnail と同じ構造)がどこでも同じに出る。
    /// <para>
    /// 画像の出所は 2 通り: <see cref="Source"/> を直接与える(ホストが遅延ロード/弱参照を管理する
    /// コンテンツブラウザ)か、<see cref="AssetId"/>+<see cref="Thumbnails"/> でこの控えが読む(参照欄/ピッカー)。
    /// 型色は <see cref="TypeColor"/> の明示が無ければ <see cref="Registry"/>+<see cref="Types"/> から
    /// <see cref="AssetTypeColors"/> で解く。
    /// </para>
    /// </summary>
    [PseudoClasses(":has-thumbnail", ":dirty")]
    public sealed class AssetThumbnail : TemplatedControl
    {
        public const string PartRoot = "PART_Root";
        public const string PartImage = "PART_Image";
        public const string PartGlyph = "PART_Glyph";
        public const string PartFallbackIcon = "PART_FallbackIcon";
        public const string PartTypeBar = "PART_TypeBar";
        public const string PartDirtyBadge = "PART_DirtyBadge";

        public static readonly StyledProperty<AssetId> AssetIdProperty =
            AvaloniaProperty.Register<AssetThumbnail, AssetId>(nameof(AssetId));

        /// <summary>画像を直接与える(非 null なら <see cref="Thumbnails"/> による自前ロードはしない)。</summary>
        public static readonly StyledProperty<Bitmap?> SourceProperty =
            AvaloniaProperty.Register<AssetThumbnail, Bitmap?>(nameof(Source));

        public static readonly StyledProperty<IThumbnailService?> ThumbnailsProperty =
            AvaloniaProperty.Register<AssetThumbnail, IThumbnailService?>(nameof(Thumbnails));

        /// <summary>
        /// サムネ未保持のときにランタイム描画での生成を要求する先(null = 要求しない)。
        /// <b>opt-in</b>: コンテンツブラウザのタイルは自前で要求するのでここは差さない。差した控えは
        /// 「絵が無い = グリフ」になった時点で 1 回要求する(dedupe はサービス側 = セッション内 1 回)。
        /// </summary>
        public static readonly StyledProperty<IThumbnailGenerationService?> GenerationProperty =
            AvaloniaProperty.Register<AssetThumbnail, IThumbnailGenerationService?>(nameof(Generation));

        public static readonly StyledProperty<IAssetRegistry?> RegistryProperty =
            AvaloniaProperty.Register<AssetThumbnail, IAssetRegistry?>(nameof(Registry));

        public static readonly StyledProperty<IAssetTypeRegistry?> TypesProperty =
            AvaloniaProperty.Register<AssetThumbnail, IAssetTypeRegistry?>(nameof(Types));

        /// <summary>型識別バーの色の明示(null なら Registry+Types から解く)。</summary>
        public static readonly StyledProperty<IBrush?> TypeColorProperty =
            AvaloniaProperty.Register<AssetThumbnail, IBrush?>(nameof(TypeColor));

        public static readonly StyledProperty<bool> ShowTypeBarProperty =
            AvaloniaProperty.Register<AssetThumbnail, bool>(nameof(ShowTypeBar), true);

        public static readonly StyledProperty<double> TypeBarHeightProperty =
            AvaloniaProperty.Register<AssetThumbnail, double>(nameof(TypeBarHeight), 3);

        public static readonly StyledProperty<bool> IsDirtyProperty =
            AvaloniaProperty.Register<AssetThumbnail, bool>(nameof(IsDirty));

        public static readonly StyledProperty<bool> ShowDirtyBadgeProperty =
            AvaloniaProperty.Register<AssetThumbnail, bool>(nameof(ShowDirtyBadge), true);

        /// <summary>サムネが無いときのグリフ(既定 📄。フォルダは 📁 等をホストが与える)。</summary>
        public static readonly StyledProperty<string> GlyphProperty =
            AvaloniaProperty.Register<AssetThumbnail, string>(nameof(Glyph), "\U0001F4C4");

        /// <summary>サムネイルが無い場合に表示するベクターアイコン。未指定なら従来のグリフ。</summary>
        public static readonly StyledProperty<IImage?> FallbackIconProperty =
            AvaloniaProperty.Register<AssetThumbnail, IImage?>(nameof(FallbackIcon));

        public static readonly DirectProperty<AssetThumbnail, bool> HasFallbackIconProperty =
            AvaloniaProperty.RegisterDirect<AssetThumbnail, bool>(nameof(HasFallbackIcon), o => o.HasFallbackIcon);

        public static readonly DirectProperty<AssetThumbnail, bool> ShowsGlyphProperty =
            AvaloniaProperty.RegisterDirect<AssetThumbnail, bool>(nameof(ShowsGlyph), o => o.ShowsGlyph);

        /// <summary>画像の一辺(正方形)。コントロールの高さ = ImageSize + TypeBarHeight + 1。</summary>
        public static readonly StyledProperty<double> ImageSizeProperty =
            AvaloniaProperty.Register<AssetThumbnail, double>(nameof(ImageSize), 80);

        /// <summary>画像の伸縮(タイルは Uniform、行内の小サムネは UniformToFill)。</summary>
        public static readonly StyledProperty<Stretch> StretchProperty =
            AvaloniaProperty.Register<AssetThumbnail, Stretch>(nameof(Stretch), Stretch.Uniform);

        public static readonly DirectProperty<AssetThumbnail, bool> HasThumbnailProperty =
            AvaloniaProperty.RegisterDirect<AssetThumbnail, bool>(nameof(HasThumbnail), o => o.HasThumbnail);

        public static readonly DirectProperty<AssetThumbnail, IBrush?> EffectiveTypeColorProperty =
            AvaloniaProperty.RegisterDirect<AssetThumbnail, IBrush?>(nameof(EffectiveTypeColor), o => o.EffectiveTypeColor);

        public static readonly DirectProperty<AssetThumbnail, Bitmap?> DisplayedImageProperty =
            AvaloniaProperty.RegisterDirect<AssetThumbnail, Bitmap?>(nameof(DisplayedImage), o => o.DisplayedImage);

        public static readonly DirectProperty<AssetThumbnail, double> GlyphFontSizeProperty =
            AvaloniaProperty.RegisterDirect<AssetThumbnail, double>(nameof(GlyphFontSize), o => o.GlyphFontSize);

        public static readonly DirectProperty<AssetThumbnail, bool> ShowsTypeBarProperty =
            AvaloniaProperty.RegisterDirect<AssetThumbnail, bool>(nameof(ShowsTypeBar), o => o.ShowsTypeBar);

        public static readonly DirectProperty<AssetThumbnail, bool> ShowsDirtyBadgeProperty =
            AvaloniaProperty.RegisterDirect<AssetThumbnail, bool>(nameof(ShowsDirtyBadge), o => o.ShowsDirtyBadge);

        private Bitmap? _displayed;
        private IBrush? _effectiveTypeColor;
        private bool _hasThumbnail;
        private bool _showsTypeBar;
        private bool _showsDirtyBadge;
        private double _glyphFontSize = 60;
        private int _loadSerial; // 非同期ロードの世代(遅れて届いた古い絵を捨てる)
        private IThumbnailService? _subscribed;

        public AssetThumbnail()
        {
            SetCurrentValue(ThemeProperty, DefaultTheme);
            Width = ImageSize;
            RecomputeDerived();
        }

        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            AssetToolsResources.LoadTheme(typeof(AssetThumbnail), nameof(AssetThumbnail));

        public AssetId AssetId { get => GetValue(AssetIdProperty); set => SetValue(AssetIdProperty, value); }
        public Bitmap? Source { get => GetValue(SourceProperty); set => SetValue(SourceProperty, value); }
        public IThumbnailService? Thumbnails { get => GetValue(ThumbnailsProperty); set => SetValue(ThumbnailsProperty, value); }
        public IThumbnailGenerationService? Generation { get => GetValue(GenerationProperty); set => SetValue(GenerationProperty, value); }
        public IAssetRegistry? Registry { get => GetValue(RegistryProperty); set => SetValue(RegistryProperty, value); }
        public IAssetTypeRegistry? Types { get => GetValue(TypesProperty); set => SetValue(TypesProperty, value); }
        public IBrush? TypeColor { get => GetValue(TypeColorProperty); set => SetValue(TypeColorProperty, value); }
        public bool ShowTypeBar { get => GetValue(ShowTypeBarProperty); set => SetValue(ShowTypeBarProperty, value); }
        public double TypeBarHeight { get => GetValue(TypeBarHeightProperty); set => SetValue(TypeBarHeightProperty, value); }
        public bool IsDirty { get => GetValue(IsDirtyProperty); set => SetValue(IsDirtyProperty, value); }
        public bool ShowDirtyBadge { get => GetValue(ShowDirtyBadgeProperty); set => SetValue(ShowDirtyBadgeProperty, value); }
        public string Glyph { get => GetValue(GlyphProperty); set => SetValue(GlyphProperty, value); }
        public IImage? FallbackIcon { get => GetValue(FallbackIconProperty); set => SetValue(FallbackIconProperty, value); }
        public bool HasFallbackIcon => FallbackIcon != null;
        public bool ShowsGlyph => !HasThumbnail && !HasFallbackIcon;
        public double ImageSize { get => GetValue(ImageSizeProperty); set => SetValue(ImageSizeProperty, value); }
        public Stretch Stretch { get => GetValue(StretchProperty); set => SetValue(StretchProperty, value); }

        /// <summary>画像を表示中か(false = グリフ)。</summary>
        public bool HasThumbnail => _hasThumbnail;

        /// <summary>実際に使う型色(明示 > 解決。null = バー無し)。</summary>
        public IBrush? EffectiveTypeColor => _effectiveTypeColor;

        /// <summary>表示中の画像(テンプレート結線用)。</summary>
        public Bitmap? DisplayedImage => _displayed;

        /// <summary>グリフの文字サイズ(ImageSize の 3/4。テンプレート結線用)。</summary>
        public double GlyphFontSize => _glyphFontSize;

        /// <summary>型バーを出すか(ShowTypeBar かつ色あり。テンプレート結線用)。</summary>
        public bool ShowsTypeBar => _showsTypeBar;

        /// <summary>未保存バッジを出すか(IsDirty かつ ShowDirtyBadge。テンプレート結線用)。</summary>
        public bool ShowsDirtyBadge => _showsDirtyBadge;

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == FallbackIconProperty)
            {
                RaisePropertyChanged(HasFallbackIconProperty, change.OldValue != null, HasFallbackIcon);
                RaisePropertyChanged(ShowsGlyphProperty, !HasThumbnail && change.OldValue == null, ShowsGlyph);
            }
            if (change.Property == AssetIdProperty || change.Property == SourceProperty)
            {
                Reload();
                RecomputeTypeColor();
            }
            else if (change.Property == ThumbnailsProperty || change.Property == GenerationProperty)
            {
                Resubscribe();
                Reload();
            }
            else if (change.Property == RegistryProperty || change.Property == TypesProperty
                || change.Property == TypeColorProperty || change.Property == ShowTypeBarProperty)
            {
                RecomputeTypeColor();
            }
            else if (change.Property == IsDirtyProperty || change.Property == ShowDirtyBadgeProperty)
            {
                RecomputeDerived();
            }
            else if (change.Property == ImageSizeProperty)
            {
                Width = ImageSize;
                RecomputeDerived();
            }
        }

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            Resubscribe();
        }

        protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnDetachedFromVisualTree(e);
            Unsubscribe();
        }

        // 再インポート等のサムネ無効化に追従(表示中の id だけ取り直す)。アプリ寿命のサービスイベントに
        // 行寿命のハンドラをぶら下げるため、購読はビジュアルツリーへの着脱に合わせる。
        private void Resubscribe()
        {
            Unsubscribe();
            if (Thumbnails is { } service && this.GetVisualRoot() != null)
            {
                service.Invalidated += OnInvalidated;
                _subscribed = service;
            }
        }

        private void Unsubscribe()
        {
            if (_subscribed != null)
            {
                _subscribed.Invalidated -= OnInvalidated;
                _subscribed = null;
            }
        }

        private void OnInvalidated(AssetId id) => Dispatcher.UIThread.Post(() =>
        {
            if (id == AssetId && AssetId.IsValid)
            {
                Reload();
            }
        });

        /// <summary>画像を確定し直す: Source 優先、無ければ Thumbnails から(キャッシュ済みは同期表示)。</summary>
        private void Reload()
        {
            int serial = ++_loadSerial;
            if (Source is { } direct)
            {
                SetDisplayed(direct);
                return;
            }
            // まずグリフ。サムネは背景デコード → UI スレッドで差し替え(完了時に値が変わっていたら破棄)。
            SetDisplayed(null);
            AssetId id = AssetId;
            if (!id.IsValid || Thumbnails is not { } service)
            {
                return;
            }
            Task<Bitmap?> pending = service.GetAsync(id);
            if (pending.IsCompletedSuccessfully)
            {
                // キャッシュ済みは同期表示。詳細パネルは編集ストリーム(ギズモドラッグ等)のたびに全再構築される
                // ため、非同期経由だと毎 tick グリフ→サムネのフリッカーになる。
                SetDisplayed(pending.Result);
                if (pending.Result == null)
                {
                    RequestGeneration(id);
                }
                return;
            }
            _ = pending.ContinueWith(task =>
            {
                if (task.Status != TaskStatus.RanToCompletion)
                {
                    return;
                }
                if (task.Result is { } bitmap)
                {
                    Dispatcher.UIThread.Post(() =>
                    {
                        if (serial == _loadSerial && AssetId == id && Source == null)
                        {
                            SetDisplayed(bitmap);
                        }
                    });
                    return;
                }
                // 絵が無い = 未生成。ランタイム描画で焼いてもらう(要求は UI スレッド限定)。
                Dispatcher.UIThread.Post(() =>
                {
                    if (serial == _loadSerial && AssetId == id && Source == null)
                    {
                        RequestGeneration(id);
                    }
                });
            });
        }

        // サムネ未保持 → ランタイム描画へ生成要求(opt-in。成功すれば Invalidated → この控えが取り直す)。
        // 型はアセット索引から引く(コンテンツブラウザのタイルと同じ判定)。
        private void RequestGeneration(AssetId id)
        {
            if (Generation is not { } generation || Registry is not { } registry
                || !id.IsValid || !registry.TryGetAsset(id, out AssetRecord record)
                || !generation.CanGenerate(record.TypeId))
            {
                return;
            }
            generation.Request(id, record.TypeId);
        }

        private void SetDisplayed(Bitmap? bitmap)
        {
            Bitmap? oldImage = _displayed;
            bool oldHas = _hasThumbnail;
            bool oldGlyph = ShowsGlyph;
            _displayed = bitmap;
            _hasThumbnail = bitmap != null;
            RaisePropertyChanged(DisplayedImageProperty, oldImage, bitmap);
            RaisePropertyChanged(HasThumbnailProperty, oldHas, _hasThumbnail);
            RaisePropertyChanged(ShowsGlyphProperty, oldGlyph, ShowsGlyph);
            PseudoClasses.Set(":has-thumbnail", _hasThumbnail);
        }

        private void RecomputeTypeColor()
        {
            IBrush? brush = TypeColor;
            if (brush == null && Registry is { } registry && Types is { } types
                && AssetId.IsValid && registry.TryGetAsset(AssetId, out AssetRecord record))
            {
                brush = AssetTypeColors.Resolve(types, record.TypeId);
            }
            IBrush? old = _effectiveTypeColor;
            _effectiveTypeColor = brush;
            RaisePropertyChanged(EffectiveTypeColorProperty, old, brush);
            RecomputeDerived();
        }

        private void RecomputeDerived()
        {
            bool oldBar = _showsTypeBar, oldBadge = _showsDirtyBadge;
            double oldFont = _glyphFontSize;
            _showsTypeBar = ShowTypeBar && _effectiveTypeColor != null;
            _showsDirtyBadge = IsDirty && ShowDirtyBadge;
            _glyphFontSize = Math.Max(8, ImageSize * 0.75);
            RaisePropertyChanged(ShowsTypeBarProperty, oldBar, _showsTypeBar);
            RaisePropertyChanged(ShowsDirtyBadgeProperty, oldBadge, _showsDirtyBadge);
            RaisePropertyChanged(GlyphFontSizeProperty, oldFont, _glyphFontSize);
            PseudoClasses.Set(":dirty", IsDirty);
        }
    }
}
