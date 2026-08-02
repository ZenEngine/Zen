using Avalonia.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.Material;
using ZenEditor.MaterialInstanceEditor.ViewModels;
using ZenEditor.MaterialInstanceEditor.Views;

namespace ZenEditor.MaterialInstanceEditor.Integration
{
    /// <summary>Material Instance エディタ窓を開く(ドキュメント型・本体のドックは触らない)。</summary>
    public static class MaterialInstanceEditorLauncher
    {
        // wire の fourCC('MATI'・[AssetType] と同一値)。ランタイムのプレビューがこの型を見て
        // 「プレビュー球にマテリアルを乗せる」コントローラへ振り分ける(MATL と同経路)。
        private static readonly uint MaterialInstanceTypeId = AssetTypeKey.Of(typeof(MaterialInstanceAsset));

        /// <summary>エディタ窓を AssetPreviewService へ渡す薄い殻(埋め込み先=ビューポート枠)。</summary>
        private sealed class WindowShell : ZenEditor.RuntimePreview.IPreviewWindowShell
        {
            private readonly Window _window;

            public WindowShell(Window window, ZenEditor.Controls.ExternalHwndHost host)
            {
                _window = window;
                Host = host;
                _window.Closed += (_, _) => Closed?.Invoke();
            }

            public ulong SessionId => 0; // サービス側の採番が真実(シェルは識別に使わない)
            public ZenEditor.Controls.ExternalHwndHost? Host { get; }
            public event System.Action? Closed;
            public void Activate() => _window.Activate();
            public void Close() => _window.Close();
        }

        public static Window OpenAsset(
            Window? owner,
            string virtualPath,
            MaterialInstanceAsset asset,
            AssetId assetId,
            IAssetManager assets,
            IAssetRegistry registry,
            IContentMount mount,
            RuntimeChannel? channel = null,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            UI.Services.IThumbnailService? thumbnails = null,
            ILogService? log = null)
        {
            var vm = new MaterialInstanceEditorViewModel(assets, registry, mount, channel, log)
            {
                Thumbnails = thumbnails,
            };

            var window = new Window
            {
                Title = string.IsNullOrWhiteSpace(virtualPath)
                    ? "Material Instance - Zen"
                    : $"Material Instance - {System.IO.Path.GetFileNameWithoutExtension(virtualPath)}",
                Width = 1100,
                Height = 720,
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
                Content = new MaterialInstanceEditorView { DataContext = vm },
            };
            window.Closed += (_, _) => vm.Detach(); // 購読解除(VM は窓ごと=リーク防止)

            // クリップボード(詳細パネルのコピー/ペースト)。Avalonia の実体は TopLevel 依存なので
            // 窓を作ってから遅延解決のアダプタを注入する(MaterialEditor と同じ流儀)。
            vm.Clipboard = new UI.AvaloniaClipboard(() => window.Clipboard);

            vm.SetAsset(asset, assetId, virtualPath);

            // ビューポート: ランタイムのプレビューセッションを埋め込む(cooked MATI = 親と同じ MATL product を
            // プレビュー球で表示)。サービス未登録(ヘッドレステスト等)や id 無効ならプレースホルダのまま。
            // ただし「開いたのに何も出ない」を無言にしない — 外れた理由を Output Log へ出す(log があれば)。
            if (preview != null && assetId.IsValid
                && window.Content is MaterialInstanceEditorView { ViewportHost: { } host })
            {
                // 窓クローズ → shell.Closed → サービスが Close 送信=ランタイムが窓をプールへ返す。
                // 戻りのセッション ID がこの窓の IPC 宛先(preview.viewmode / preview.env)。
                vm.SessionId = preview.OpenEmbedded(assetId, MaterialInstanceTypeId, new WindowShell(window, host));
            }
            else if (log != null)
            {
                string reason = preview == null ? "AssetPreviewService 未登録"
                    : !assetId.IsValid ? "AssetId が無効"
                    : "ViewportHost が null(x:Name 生成フィールド未代入 = InitializeComponent の生成版が呼ばれていない)";
                log.Log(LogLevel.Warning,
                    $"Material Instance エディタのビューポート埋め込みを開始できません: {reason}", "AssetPreview");
            }

            if (owner != null)
            {
                window.Show(owner);
            }
            else
            {
                window.Show();
            }
            return window;
        }
    }
}
