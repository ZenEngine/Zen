using Avalonia.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Material;
using ZenEditor.UI.Services;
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
        private static readonly uint MaterialAssetTypeId = AssetTypeKey.Of(typeof(MaterialAsset));

        /// <summary>マテリアルエディタ窓を AssetPreviewService へ渡す薄い殻(埋め込み先=プレビュー枠)。</summary>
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

        public static Window OpenNew(Window? owner, IUndoService? undo,
            AssetReferencePropertyEditor assetEditor, IThumbnailService? thumbnails = null)
        {
            MaterialGraph graph = CreateSampleGraph();
            return Open(owner, "Material Editor - Zen", graph, asset: null, undo, assetEditor, thumbnails);
        }

        public static Window OpenAsset(Window? owner, string virtualPath, MaterialAsset asset, IUndoService? undo,
            AssetReferencePropertyEditor assetEditor, IThumbnailService? thumbnails = null,
            AssetId assetId = default,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            ILogService? log = null)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath)
                ? "Material Editor - Zen"
                : $"Material Editor - {System.IO.Path.GetFileNameWithoutExtension(virtualPath)}";
            return Open(owner, title, asset.ToGraph(), asset, undo, assetEditor, thumbnails,
                assetId, preview, log);
        }

        private static Window Open(
            Window? owner,
            string title,
            MaterialGraph graph,
            MaterialAsset? asset,
            IUndoService? undo,
            AssetReferencePropertyEditor assetEditor, // 必須(DI singleton。野良 new 禁止)
            IThumbnailService? thumbnails = null,
            AssetId assetId = default,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            ILogService? log = null)
        {
            var vm = new MaterialGraphViewModel(
                graph,
                new SlangValidator(),
                undo,
                asset,
                thumbnails)
            {
                // ノードのアセット参照ピッカーは VM 側 DetailPanel 構築が使う。
                AssetEditor = assetEditor,
            };
            var window = new Window
            {
                Title = title,
                Width = 1140,
                Height = 700,
                WindowStartupLocation = owner != null
                    ? WindowStartupLocation.CenterOwner
                    : WindowStartupLocation.CenterScreen,
                Content = new MaterialEditorView { DataContext = vm },
            };
            window.Closed += (_, _) => vm.Detach(); // メニュー購読を外す(VM は窓ごと=リーク防止)

            // プレビュー: ランタイムのプレビューセッションを埋め込む(cooked Material のプレビュー球表示)。
            // サービス未登録(ヘッドレステスト等)や id 無効(新規グラフ)ならプレースホルダのまま=
            // エディタ機能は生きる。ただし「開いたのに何も出ない」を無言にしない — 外れた理由を Output Log へ。
            if (preview != null && assetId.IsValid
                && window.Content is MaterialEditorView { ViewportHost: { } host })
            {
                // 窓クローズ → shell.Closed → サービスが Close 送信=ランタイムが窓をプールへ返す。
                _ = preview.OpenEmbedded(assetId, MaterialAssetTypeId, new WindowShell(window, host));
            }
            else if (log != null && asset != null)
            {
                string reason = preview == null ? "AssetPreviewService 未登録"
                    : !assetId.IsValid ? "AssetId が無効"
                    : "ViewportHost が null(PreviewHost が XAML から見つからない)";
                log.Log(LogLevel.Warning,
                    $"マテリアルエディタのプレビュー埋め込みを開始できません: {reason}", "AssetPreview");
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
