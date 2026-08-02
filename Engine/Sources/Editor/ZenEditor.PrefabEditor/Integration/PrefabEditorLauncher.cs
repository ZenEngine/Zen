using System.IO;
using Avalonia.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.Extensibility;
using ZenEditor.PrefabEditor.ViewModels;
using ZenEditor.PrefabEditor.Views;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>Prefab Mode の窓を開く(ドキュメント型なので本体のドックは触らない)。</summary>
    public static class PrefabEditorLauncher
    {
        // wire の fourCC(C++ kPrefabAssetTypeId / [AssetType] と同一値)。ランタイムのプレビューが
        // この型を見て「インスタンス化して表示」コントローラへ振り分ける。
        private static readonly uint PrefabAssetTypeId = AssetTypeKey.Of(typeof(Prefab.PrefabAsset));

        /// <summary>Prefab エディタ窓を AssetPreviewService へ渡す薄い殻(埋め込み先=ビューポート枠)。</summary>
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
            Prefab.PrefabAsset asset,
            EntityFactory entities,
            AssetReferencePropertyEditor assetEditor, // 必須(DI singleton。野良 new 禁止)
            IAssetManager? assets = null,
            AssetId assetId = default,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            IClipboardService? clipboard = null,
            ZenEditor.Core.Services.ILogService? log = null)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath)
                ? "Prefab - Zen"
                : $"Prefab - {Path.GetFileNameWithoutExtension(virtualPath)}";

            var window = new Window
            {
                Title = title,
                Width = 1100,
                Height = 720,
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
                Content = new PrefabEditorView
                {
                    // 窓ローカルの Undo(本体シーンの履歴と混ざらない)。詳細パネルの組み立て
                    // (assetEditor/clipboard 含む)は VM の責務(View は Content バインドのみ)。
                    DataContext = new PrefabEditorViewModel(
                        asset, entities, new UndoService(), assetEditor, assets, clipboard),
                },
            };

            // ビューポート: ランタイムのプレビューセッションを埋め込む(cooked Prefab のインスタンス化表示)。
            // サービス未登録(ヘッドレステスト等)や id 無効ならプレースホルダのまま=エディタ機能は生きる。
            // ただし「開いたのに何も出ない」を無言にしない — 外れた理由を Output Log へ出す(log があれば)。
            if (preview != null && assetId.IsValid
                && window.Content is PrefabEditorView { ViewportHost: { } host })
            {
                // 窓クローズ → shell.Closed → サービスが Close 送信=ランタイムが窓をプールへ返す。
                _ = preview.OpenEmbedded(assetId, PrefabAssetTypeId, new WindowShell(window, host));
            }
            else if (log != null)
            {
                string reason = preview == null ? "AssetPreviewService 未登録"
                    : !assetId.IsValid ? "AssetId が無効"
                    : "ViewportHost が null(x:Name 生成フィールド未代入 = InitializeComponent の生成版が呼ばれていない)";
                log.Log(ZenEditor.Core.Services.LogLevel.Warning,
                    $"Prefab エディタのビューポート埋め込みを開始できません: {reason}", "AssetPreview");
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
