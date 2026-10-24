using Avalonia.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.Material;
using ZenEditor.MaterialInstanceEditor.ViewModels;
using ZenEditor.MaterialInstanceEditor.Views;
using ZenEditor.UI;

namespace ZenEditor.MaterialInstanceEditor.Integration
{
    /// <summary>
    /// Material Instance エディタをタブ(<see cref="EditorTab"/>)として開く。StaticMesh ビューア/マテリアルエディタと同じ
    /// EditorTabWindow 契約なので、メイン窓へのドッキング・タブ窓間のドラッグ移動・同一アセットの前面化が同じ流儀で効く。
    /// </summary>
    public static class MaterialInstanceEditorLauncher
    {
        // wire の fourCC('MATI'・[AssetType] と同一値)。ランタイムのプレビューがこの型を見て
        // 「プレビュー球にマテリアルを乗せる」コントローラへ振り分ける(MATL と同経路)。
        private static readonly AssetTypeId MaterialInstanceTypeId = AssetTypeId.Of(typeof(MaterialInstanceAsset));

        /// <summary>エディタタブを AssetPreviewService へ渡す薄い殻(埋め込み先=ビューポート枠)。</summary>
        private sealed class TabShell : ZenEditor.RuntimePreview.IPreviewWindowShell
        {
            private readonly EditorTab _tab;

            public TabShell(EditorTab tab, ExternalHwndHost host)
            {
                _tab = tab;
                Host = host;
                _tab.Closed += () => Closed?.Invoke();
            }

            public ulong SessionId => 0; // サービス側の採番が真実(シェルは識別に使わない)
            public ExternalHwndHost? Host { get; }
            public event System.Action? Closed;
            public void Activate() => _tab.Activate();
            public void Close() => _tab.Close();
        }

        public static EditorTab OpenAsset(
            string virtualPath,
            MaterialInstanceAsset asset,
            AssetId assetId,
            IAssetManager assets,
            IAssetRegistry registry,
            IContentMount mount,
            IPropertyEditorRegistry editors,
            ZenEditor.RuntimePreview.IPreviewCommands? previewCommands = null,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            ILogService? log = null,
            ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? customizations = null)
        {
            var vm = new MaterialInstanceEditorViewModel(assets, registry, mount, editors, previewCommands, log, customizations);
            var view = new MaterialInstanceEditorView { DataContext = vm };
            // クリップボード(詳細パネルのコピー/ペースト)。Avalonia の実体は TopLevel 依存で、タブはドッキングで
            // 窓を移動するため、view の現在の TopLevel を毎回引く(MaterialEditor と同じ流儀)。
            vm.Clipboard = new AvaloniaClipboard(() => TopLevel.GetTopLevel(view)?.Clipboard);
            vm.SetAsset(asset, assetId, virtualPath);

            // タブ化契約(IEditorTabDocument)経由で開く。タイトル追従・Close 結線・クローズ時の Detach は汎用側が配線する。
            // dedupeKey = アセット id(同一アセットは前面化)。
            EditorTab tab = EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);

            // ビューポート: ランタイムのプレビューセッションを埋め込む(cooked MATI = 親と同じ MATL product を
            // プレビュー球で表示)。サービス未登録(ヘッドレステスト等)や id 無効ならプレースホルダのまま。
            // ただし「開いたのに何も出ない」を無言にしない — 外れた理由を Output Log へ出す(log があれば)。
            if (preview != null && assetId.IsValid && view.ViewportHost is { } host)
            {
                // タブクローズ → shell.Closed → サービスが Close 送信=ランタイムが窓をプールへ返す。
                // 戻りのセッション ID がこのタブの IPC 宛先(preview.viewmode / preview.env)。
                vm.SessionId = preview.OpenEmbedded(assetId, MaterialInstanceTypeId, new TabShell(tab, host));
            }
            else if (log != null)
            {
                string reason = preview == null ? "AssetPreviewService 未登録"
                    : !assetId.IsValid ? "AssetId が無効"
                    : "ViewportHost が null(x:Name 生成フィールド未代入 = InitializeComponent の生成版が呼ばれていない)";
                log.Log(LogLevel.Warning,
                    $"Material Instance エディタのビューポート埋め込みを開始できません: {reason}", "AssetPreview");
            }
            return tab;
        }
    }
}
