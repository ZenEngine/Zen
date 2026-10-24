using Avalonia.Controls;
using ZenEditor.Controls;
using ZenEditor.UI;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Material;
using ZenEditor.AssetTools;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.DetailPanel;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.MaterialEditor.Views;

namespace ZenEditor.MaterialEditor.Integration
{
    public static class MaterialEditorLauncher
    {
        // wire の fourCC(C++ kMaterialAssetTypeId / [AssetType] と同一値 = 'MATL')。ランタイムの
        // プレビューがこの型を見て「プレビュー球 + OverrideMaterials[0]」コントローラへ振り分ける。
        private static readonly AssetTypeId MaterialAssetTypeId = AssetTypeId.Of(typeof(MaterialAsset));

        /// <summary>マテリアルエディタタブを AssetPreviewService へ渡す薄い殻(埋め込み先=プレビュー枠)。</summary>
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

        public static EditorTab OpenNew(Window? owner, IUndoRedo? undo,
            IPropertyEditorRegistry editors, ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? customizations,
            IThumbnailService? thumbnails = null)
        {
            MaterialGraph graph = CreateSampleGraph();
            return Open("Material Editor", graph, asset: null, undo, editors, customizations, thumbnails);
        }

        public static EditorTab OpenAsset(Window? owner, string virtualPath, MaterialAsset asset, IUndoRedo? undo,
            IPropertyEditorRegistry editors, ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? customizations,
            IThumbnailService? thumbnails = null,
            AssetId assetId = default,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            ILogService? log = null,
            IAssetManager? assets = null)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath)
                ? "Material Editor"
                : System.IO.Path.GetFileNameWithoutExtension(virtualPath); // タブ名はアセット名のみ
            return Open(title, asset.ToGraph(), asset, undo, editors, customizations, thumbnails,
                assetId, preview, log, assets);
        }

        private static EditorTab Open(
            string title,
            MaterialGraph graph,
            MaterialAsset? asset,
            IUndoRedo? undo,
            IPropertyEditorRegistry editors, // 必須(DetailPanelModule の DI singleton。野良 new 禁止)
            ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? customizations,
            IThumbnailService? thumbnails = null,
            AssetId assetId = default,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            ILogService? log = null,
            IAssetManager? assets = null)
        {
            var vm = new MaterialGraphViewModel(
                graph,
                new SlangValidator(),
                undo,
                asset,
                thumbnails,
                assets)
            {
                // ノード詳細パネルの編集子/customization は VM 側 DetailPanel 構築が使う。
                Editors = editors,
                Customizations = customizations,
                TabTitle = title,
            };
            var view = new MaterialEditorView { DataContext = vm };
            // タブ化契約(IEditorTabDocument)経由で開く。タイトル/メニュー追従・Close 結線・
            // クローズ時の Detach は汎用側が配線する。
            // dedupeKey = アセット id(新規グラフ=無効 id なら重複可のまま)。
            EditorTab tab = EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);

            // プレビュー: ランタイムのプレビューセッションを埋め込む(cooked Material のプレビュー球表示)。
            // サービス未登録(ヘッドレステスト等)や id 無効(新規グラフ)ならプレースホルダのまま=
            // エディタ機能は生きる。ただし「開いたのに何も出ない」を無言にしない — 外れた理由を Output Log へ。
            if (preview != null && assetId.IsValid && view.ViewportHost is { } host)
            {
                // タブクローズ → shell.Closed → サービスが Close 送信=ランタイムが窓をプールへ返す。
                _ = preview.OpenEmbedded(assetId, MaterialAssetTypeId, new TabShell(tab, host));
            }
            else if (log != null && asset != null)
            {
                string reason = preview == null ? "AssetPreviewService 未登録"
                    : !assetId.IsValid ? "AssetId が無効"
                    : "ViewportHost が null(PreviewHost が XAML から見つからない)";
                log.Log(LogLevel.Warning,
                    $"マテリアルエディタのプレビュー埋め込みを開始できません: {reason}", "AssetPreview");
            }

            return tab;
        }

        private static MaterialGraph CreateSampleGraph()
        {
            var graph = new MaterialGraph();
            var constant = new ConstantNode { Value = 0.5f, EditorX = 120, EditorY = 180 };
            graph.Add(constant);
            graph.Connect(constant.Outputs[0], graph.Output.BaseColor);
            return graph;
        }
    }
}
