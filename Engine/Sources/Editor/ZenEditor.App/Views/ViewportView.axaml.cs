using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Markup.Xaml;
using Avalonia.Media;
using ZenEditor.App.ViewModels;
using ZenEditor.Controls;
using ZenEditor.Extensibility;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// ビューポートパネル。表示ロジック(表示モード・プレースホルダ)はすべて
    /// <see cref="ViewportViewModel"/> にあり、コードビハインドは
    /// 「View が所有するネイティブ埋め込みホストを VM へ引き渡す」配線だけを行う。
    /// </summary>
    public partial class ViewportView : UserControl
    {
        public ViewportView()
        {
            InitializeComponent();
            // ドロップ成立時に Focus() で受け取れるように(既定の UserControl はフォーカス不可)。
            Focusable = true;
            DataContextChanged += (_, _) =>
            {
                if (DataContext is ViewportViewModel vm)
                {
                    vm.AttachHost(this.FindControl<NativeAppHost>("Host")!);
                }
            };
            // アセットドロップ(コンテンツブラウザ → ビューポート = シーンへ実体化)。
            // 注意: ランタイム接続後は埋め込みネイティブ窓(子 HWND)が領域を覆い、OLE ドラッグは
            // その HWND に吸われて Avalonia の DragOver/Drop は届かない。そのためアプリ内ドラッグ中
            // だけ透明なドロップオーバーレイ窓を上に重ねる(下の OnAssetDragStarted)。
            // この直付けハンドラはプレースホルダ表示中(未接続)の保険として残す。
            AddHandler(DragDrop.DragOverEvent, OnAssetDragOver);
            AddHandler(DragDrop.DropEvent, OnAssetDrop);
            AttachedToVisualTree += (_, _) =>
            {
                Core.Services.AssetDragPayload.DragStarted += OnAssetDragStarted;
                Core.Services.AssetDragPayload.DragEnded += OnAssetDragEnded;
            };
            DetachedFromVisualTree += (_, _) =>
            {
                Core.Services.AssetDragPayload.DragStarted -= OnAssetDragStarted;
                Core.Services.AssetDragPayload.DragEnded -= OnAssetDragEnded;
                CloseDropOverlay();
            };
        }

        /// <summary>
        /// 「表示 ▾」ドロップダウンを開く直前に、チェック式 SearchPalette を組んで差し込む。
        /// 項目リストは VM(<see cref="ViewportViewModel.BuildShowFlagItems"/>)側=ここは配線のみ。
        /// 開くたびに組み直すのでチェック表示は常に最新(メニュー側での切替も反映)。
        /// </summary>
        private void OnShowFlyoutOpening(object? sender, System.EventArgs e)
        {
            if (DataContext is not ViewportViewModel vm || sender is not Flyout flyout)
            {
                return;
            }
            var palette = new SearchPalette(vm.BuildShowFlagItems(), new SearchPaletteOptions
            {
                // 項目が少ないうちは検索欄なし(20 超で自動表示。ContentBrowser Filter と同パターン)。
                SearchThreshold = MenuSearch.DefaultThreshold,
            });
            palette.CloseRequested += flyout.Hide;
            flyout.Content = palette;
        }

        // ===== ドラッグ中ドロップオーバーレイ(ネイティブ埋め込み窓の airspace 回避)=====

        private Window? _dropOverlay;

        private void OnAssetDragStarted(string payload)
        {
            if (_dropOverlay != null
                || DataContext is not ViewportViewModel vm
                || !vm.CanDropAssets(payload)
                || TopLevel.GetTopLevel(this) is not Window owner)
            {
                return;
            }
            var host = this.FindControl<NativeAppHost>("Host");
            if (host == null || !host.IsVisible || host.Bounds.Width <= 0 || host.Bounds.Height <= 0)
            {
                return;
            }

            PixelPoint origin = host.PointToScreen(new Point(0, 0));
            _dropOverlay = new Window
            {
                SystemDecorations = SystemDecorations.None,
                ShowInTaskbar = false,
                ShowActivated = false, // ドラッグ中にフォーカスを奪わない
                CanResize = false,
                Focusable = false,
                TransparencyLevelHint = new[] { WindowTransparencyLevel.Transparent },
                // 視覚は完全に出さない(ゴースト表示はランタイム側の配置プレビューが担う)。
                // ただし alpha=0 だと Windows がクリック透過にするため、非ゼロ最小 alpha で
                // ヒットテスト(OLE ドロップ)だけ成立させる。
                Background = new SolidColorBrush(Color.FromArgb(1, 0, 0, 0)),
                Position = origin,
                Width = host.Bounds.Width,
                Height = host.Bounds.Height,
                DataContext = DataContext,
            };
            DragDrop.SetAllowDrop(_dropOverlay, true);
            _dropOverlay.AddHandler(DragDrop.DragOverEvent, OnAssetDragOver);
            _dropOverlay.AddHandler(DragDrop.DropEvent, OnAssetDrop);
            _dropOverlay.Show(owner);
        }

        private void OnAssetDragEnded()
        {
            (DataContext as ViewportViewModel)?.EndAssetDrag();
            CloseDropOverlay();
        }

        private void CloseDropOverlay()
        {
            _dropOverlay?.Close();
            _dropOverlay = null;
        }

        private void OnAssetDragOver(object? sender, DragEventArgs e)
        {
            if (!e.Data.Contains(ZenEditor.Core.Services.AssetDragPayload.Format))
            {
                return;
            }
            string? payload = e.Data.Get(ZenEditor.Core.Services.AssetDragPayload.Format) as string;
            bool ok = DataContext is ViewportViewModel vm && vm.CanDropAssets(payload);
            // 受理時は入ってくる値(=ドラッグ源の許可集合)を保つ。上書きすると許可外=×になる。
            e.DragEffects = ok ? e.DragEffects : DragDropEffects.None;
            e.Handled = true;

            // オーバーレイ上のカーソル位置で、ランタイムの配置プレビュー(ゴースト+レイ配置)を駆動する。
            if (ok && _dropOverlay is { } overlay
                && overlay.ClientSize.Width > 0 && overlay.ClientSize.Height > 0)
            {
                Point position = e.GetPosition(overlay);
                ((ViewportViewModel)DataContext!).UpdateAssetDrag(
                    payload,
                    position.X / overlay.ClientSize.Width,
                    position.Y / overlay.ClientSize.Height);
            }
        }

        private void OnAssetDrop(object? sender, DragEventArgs e)
        {
            if (!e.Data.Contains(ZenEditor.Core.Services.AssetDragPayload.Format))
            {
                return;
            }
            e.Handled = true;
            string? payload = e.Data.Get(ZenEditor.Core.Services.AssetDragPayload.Format) as string;
            if ((DataContext as ViewportViewModel)?.DropAssets(payload) == true)
            {
                // 配置成立 → 作業対象は生成エンティティ(モデル選択)へ移る。フォーカスもここへ移して
                // focusedPanel をドラッグ元(ContentBrowser)から抜く。残したままだと Delete が
                // ContentBrowser.Delete に勝たれて(CB 選択は空= CanExecute 偽)握りつぶされ、
                // グローバルの Scene.DeleteSelection(focusedPanel 空が条件)が効かない。
                Focus();
            }
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
