using System;
using System.Collections.Generic;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// ビューアへ渡す入力ピクセル(RGBA8・左上原点)。「長さ = W×H×4」という不変条件を
    /// 生の (int, int, byte[]) 3 つ組で運ばず、構築時に一度だけ検証してから型で保証する。
    /// </summary>
    public sealed record TexturePixelSource
    {
        public int Width { get; }
        public int Height { get; }
        public byte[] Rgba { get; }

        public TexturePixelSource(int width, int height, byte[] rgba)
        {
            if (width <= 0 || height <= 0)
            {
                throw new ArgumentOutOfRangeException(nameof(width), $"サイズが不正です({width}×{height})。");
            }
            ArgumentNullException.ThrowIfNull(rgba);
            if (rgba.Length < width * height * 4)
            {
                throw new ArgumentException(
                    $"ピクセル長 {rgba.Length} が {width}×{height}×4 に足りません。", nameof(rgba));
            }
            Width = width;
            Height = height;
            Rgba = rgba;
        }
    }

    /// <summary>
    /// 表示用に合成済みのピクセルバッファ(BGRA8・左上原点)。View がビットマップ化する。
    /// <paramref name="BaseWidth"/>/<paramref name="BaseHeight"/> は mip0(ソース)の寸法 —
    /// 下位 mip を選んでも View はこの論理サイズへ引き伸ばして描く(表示サイズ不変・テクセルが粗くなる)。
    /// </summary>
    public sealed record TextureDisplayBuffer(
        int Width, int Height, byte[] Bgra, int BaseWidth, int BaseHeight);

    /// <summary>
    /// テクスチャビューアの VM。表示状態(R/G/B/A トグル・mip レベル)と
    /// ピクセル変換(チャンネル合成・mip 生成)を持つ。UI 非依存(Avalonia を参照しない)。
    /// 出力は <see cref="Display"/>(合成済み BGRA8)で、View はこれをビットマップ化して描くだけ。
    /// ズーム/パンは View の実装詳細(ここには持たない。ズーム率はステータス表示用に受け取るのみ)。
    /// </summary>
    public sealed partial class TextureViewerViewModel : ObservableObject
    {
        private byte[]? _sourceRgba;
        private int _sourceWidth;
        private int _sourceHeight;
        private bool _hasMips = true;
        private readonly List<byte[]> _mipCache = new(); // [0] = ソース。以降は 2×2 box filter で遅延生成
        private double _zoomScale = 1.0;

        // 単一チャンネルのみ ON → grayscale。複数 ON → OFF の色チャンネルは 0、A は ON のときだけ合成。
        [ObservableProperty]
        public partial bool RChannelOn { get; set; } = true;

        [ObservableProperty]
        public partial bool GChannelOn { get; set; } = true;

        [ObservableProperty]
        public partial bool BChannelOn { get; set; } = true;

        [ObservableProperty]
        public partial bool AChannelOn { get; set; } = true;

        /// <summary>mip ドロップダウンの項目("Mip 0 (256×256)" 形式)。</summary>
        [ObservableProperty]
        public partial IReadOnlyList<string> MipItems { get; set; } = Array.Empty<string>();

        [ObservableProperty]
        public partial int SelectedMipIndex { get; set; }

        /// <summary>mip 無し(NoMipmaps や 1×1)ならドロップダウンをグレーアウト。</summary>
        [ObservableProperty]
        public partial bool IsMipSelectionEnabled { get; set; }

        /// <summary>
        /// アセットの AddressMode(サンプラ準拠表示の準拠先)。タイリング表示の繰り返し方を決める:
        /// Wrap=Tile / Mirror=FlipXY。Clamp は繰り返しが存在しない(エッジ延長)ためタイリング不可。
        /// </summary>
        [ObservableProperty]
        public partial TextureAddress AddressMode { get; set; } = TextureAddress.Wrap;

        /// <summary>アセットの Flip Green Channel(cook と同じく G を反転して表示する)。</summary>
        [ObservableProperty]
        public partial bool FlipGreenChannel { get; set; }

        partial void OnFlipGreenChannelChanged(bool value) => RebuildDisplay();

        /// <summary>3×3 タイリング表示(シーム/繰り返しの検査用)。AddressMode の繰り返し規則で並べる。</summary>
        [ObservableProperty]
        public partial bool TilingEnabled { get; set; }

        /// <summary>Clamp はタイリング概念が無いのでトグルをグレーアウト。</summary>
        [ObservableProperty]
        public partial bool IsTilingSupported { get; set; } = true;

        partial void OnAddressModeChanged(TextureAddress value)
        {
            IsTilingSupported = value != TextureAddress.Clamp;
            if (!IsTilingSupported)
            {
                TilingEnabled = false;
            }
        }

        /// <summary>表示用の合成済みバッファ(null = 画像なし)。</summary>
        [ObservableProperty]
        public partial TextureDisplayBuffer? Display { get; set; }

        [ObservableProperty]
        public partial string StatusText { get; set; } = "(no image)";

        /// <summary>表示する画像を差し替える(null = 画像なし)。不変条件は <see cref="TexturePixelSource"/> が保証済み。</summary>
        public void SetSource(TexturePixelSource? source, bool hasMips = true)
        {
            _sourceWidth = source?.Width ?? 0;
            _sourceHeight = source?.Height ?? 0;
            _sourceRgba = source?.Rgba;
            _hasMips = hasMips;
            _mipCache.Clear();
            UpdateMipItems();
            SelectedMipIndex = 0;
            RebuildDisplay();
        }

        /// <summary>mip の有無を切り替える(MipGen 設定の編集に追従)。無しにするとレベル 0 に戻しグレーアウト。</summary>
        public void SetHasMips(bool hasMips)
        {
            if (_hasMips == hasMips)
            {
                return;
            }
            _hasMips = hasMips;
            SelectedMipIndex = 0;
            UpdateMipItems();
            RebuildDisplay();
        }

        /// <summary>View のズーム率(1.0 = 等倍)をステータス表示へ反映する。</summary>
        public void ReportZoom(double scale)
        {
            _zoomScale = scale;
            UpdateStatus();
        }

        partial void OnRChannelOnChanged(bool value) => RebuildDisplay();

        partial void OnGChannelOnChanged(bool value) => RebuildDisplay();

        partial void OnBChannelOnChanged(bool value) => RebuildDisplay();

        partial void OnAChannelOnChanged(bool value) => RebuildDisplay();

        // ItemsSource 差し替え時に ComboBox が -1 を押し込んでくることがあるため負値は無視する。
        partial void OnSelectedMipIndexChanged(int value)
        {
            if (value >= 0)
            {
                RebuildDisplay();
            }
        }

        private int MipCount()
        {
            if (_sourceWidth <= 0 || _sourceHeight <= 0)
            {
                return 0;
            }
            if (!_hasMips)
            {
                return 1;
            }
            int count = 1;
            for (int size = Math.Max(_sourceWidth, _sourceHeight); size > 1; size >>= 1)
            {
                count++;
            }
            return count;
        }

        private (int Width, int Height) MipSize(int level) =>
            (Math.Max(1, _sourceWidth >> level), Math.Max(1, _sourceHeight >> level));

        private void UpdateMipItems()
        {
            int count = MipCount();
            var items = new List<string>(count);
            for (int level = 0; level < count; level++)
            {
                (int w, int h) = MipSize(level);
                items.Add($"Mip {level} ({w}×{h})");
            }
            MipItems = items;
            IsMipSelectionEnabled = _hasMips && count > 1;
        }

        // レベル 0(ソース)から 2×2 平均で順に落として遅延生成・キャッシュする。
        private byte[] EnsureMip(int level)
        {
            if (_mipCache.Count == 0)
            {
                _mipCache.Add(_sourceRgba!);
            }
            while (_mipCache.Count <= level)
            {
                int prev = _mipCache.Count - 1;
                (int sw, int sh) = MipSize(prev);
                (int dw, int dh) = MipSize(prev + 1);
                _mipCache.Add(Downsample(_mipCache[prev], sw, sh, dw, dh));
            }
            return _mipCache[level];
        }

        private void RebuildDisplay()
        {
            if (_sourceRgba == null || _sourceWidth <= 0 || _sourceHeight <= 0
                || _sourceRgba.Length < _sourceWidth * _sourceHeight * 4)
            {
                Display = null;
                UpdateStatus();
                return;
            }

            int level = Math.Clamp(SelectedMipIndex, 0, MipCount() - 1);
            (int width, int height) = MipSize(level);
            byte[] bgra = ComposeDisplay(EnsureMip(level), width, height,
                RChannelOn, GChannelOn, BChannelOn, AChannelOn, FlipGreenChannel);
            Display = new TextureDisplayBuffer(width, height, bgra, _sourceWidth, _sourceHeight);
            UpdateStatus();
        }

        private void UpdateStatus()
        {
            if (Display == null)
            {
                StatusText = "(no image)";
                return;
            }
            string channels = string.Concat(
                RChannelOn ? "R" : "",
                GChannelOn ? "G" : "",
                BChannelOn ? "B" : "",
                AChannelOn ? "A" : "");
            if (channels.Length == 0)
            {
                channels = "(none)";
            }
            string mip = SelectedMipIndex > 0 ? $"    Mip {SelectedMipIndex}" : string.Empty;
            StatusText = $"{Display.Width} × {Display.Height}    {_zoomScale * 100.0:0}%    {channels}{mip}";
        }

        /// <summary>RGBA8 → 表示用 BGRA8 のチャンネル合成(純関数・テスト対象)。</summary>
        internal static byte[] ComposeDisplay(byte[] rgba, int width, int height,
            bool rOn, bool gOn, bool bOn, bool aOn, bool flipGreen = false)
        {
            int onCount = (rOn ? 1 : 0) + (gOn ? 1 : 0) + (bOn ? 1 : 0) + (aOn ? 1 : 0);
            byte[] dst = new byte[width * height * 4];
            for (int i = 0; i < width * height; i++)
            {
                int s = i * 4;
                byte r = rgba[s], g = rgba[s + 1], b = rgba[s + 2], a = rgba[s + 3];
                if (flipGreen)
                {
                    g = (byte)(255 - g); // cook の Flip Green Channel と同じ(mip は反転前の平均 = 反転後の平均と一致)
                }
                byte ob, og, or8, oa;
                if (onCount == 1)
                {
                    byte v = rOn ? r : gOn ? g : bOn ? b : a;
                    ob = og = or8 = v;
                    oa = 255;
                }
                else
                {
                    or8 = rOn ? r : (byte)0;
                    og = gOn ? g : (byte)0;
                    ob = bOn ? b : (byte)0;
                    oa = aOn ? a : (byte)255;
                }
                int d = i * 4;
                dst[d] = ob;
                dst[d + 1] = og;
                dst[d + 2] = or8;
                dst[d + 3] = oa;
            }
            return dst;
        }

        /// <summary>2×2 box filter で 1 レベル分ダウンサンプルする(奇数辺はクランプ。純関数・テスト対象)。</summary>
        internal static byte[] Downsample(byte[] src, int srcW, int srcH, int dstW, int dstH)
        {
            byte[] dst = new byte[dstW * dstH * 4];
            for (int y = 0; y < dstH; y++)
            {
                int sy0 = Math.Min(y * 2, srcH - 1);
                int sy1 = Math.Min(y * 2 + 1, srcH - 1);
                for (int x = 0; x < dstW; x++)
                {
                    int sx0 = Math.Min(x * 2, srcW - 1);
                    int sx1 = Math.Min(x * 2 + 1, srcW - 1);
                    for (int c = 0; c < 4; c++)
                    {
                        int sum = src[(sy0 * srcW + sx0) * 4 + c]
                            + src[(sy0 * srcW + sx1) * 4 + c]
                            + src[(sy1 * srcW + sx0) * 4 + c]
                            + src[(sy1 * srcW + sx1) * 4 + c];
                        dst[(y * dstW + x) * 4 + c] = (byte)((sum + 2) >> 2);
                    }
                }
            }
            return dst;
        }
    }
}
