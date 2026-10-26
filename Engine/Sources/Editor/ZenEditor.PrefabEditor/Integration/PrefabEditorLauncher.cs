using System.Collections.Generic;
using System.IO;
using Avalonia.Controls;
using ZenEditor.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel;
using ZenEditor.UI;
using ZenEditor.AssetTools;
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
        private static readonly AssetTypeId PrefabAssetTypeId = AssetTypeId.Of(typeof(Prefab.PrefabAsset));

        /// <summary>Prefab エディタタブを AssetPreviewService へ渡す薄い殻(埋め込み先=ビューポート枠)。</summary>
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
            Window? owner,
            string virtualPath,
            Prefab.PrefabAsset asset,
            EntityFactory entities,
            IPropertyEditorRegistry editors, // 必須(DetailPanelModule の DI singleton。野良 new 禁止)
            IAssetManager? assets = null,
            AssetId assetId = default,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            IClipboardService? clipboard = null,
            ZenEditor.Core.Services.ILogService? log = null,
            ZenEditor.RuntimePreview.IPreviewCommands? previewCommands = null,
            ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? customizations = null,
            Prefab.PrefabInstanceService? instances = null, // 確定時に配置済みインスタンスへライブ反映(未登録=保存時のみ)
            IEnumerable<IEntityDocumentExtension>? extensions = null, // ドキュメント拡張(ネスト Prefab の実体化。レベルと同じ組)
            Prefab.PrefabLevelExtension? prefabs = null, // 窓ローカルの詳細パネルへ上書き表示を掛ける
            IEntityActivationService? activation = null, // 行ダブルクリック → ネスト Prefab を開く
            IEntityDocumentRegistry? documents = null) // 開いている文書の台帳(op がこのタブへ当てる)
        {
            string title = string.IsNullOrWhiteSpace(virtualPath)
                ? "Prefab"
                : Path.GetFileNameWithoutExtension(virtualPath); // タブ名はアセット名のみ(種別は付けない)

            // 窓ローカルの Undo(本体シーンの履歴と混ざらない)。詳細パネルの組み立て
            // (editors/clipboard 含む)は VM の責務(View は Content バインドのみ)。
            var vm = new PrefabEditorViewModel(
                asset, entities, new UndoRedoHistory(), editors, assets, clipboard, previewCommands, customizations, instances,
                extensions, prefabs, log, activation, documents)
            {
                TabTitle = title,
            };
            var view = new PrefabEditorView { DataContext = vm };
            // タブ化契約(IEditorTabDocument)経由で開く。タイトル/メニュー追従・Close 結線・
            // クローズ時の Detach は汎用側が配線する。
            // dedupeKey = アセット id(新規=無効 id なら重複可のまま)。二重オープンは通常
            // AssetEditorService の集中ガードが止めるが、直接オープン経路(アウトライナ等)にも効かせる。
            EditorTab tab = EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);
            tab.Icon = AssetTypeIcons.ResolveOptional(PrefabAssetTypeId);

            // ビューポート: ランタイムのプレビューセッションを埋め込む(cooked Prefab のインスタンス化表示)。
            // サービス未登録(ヘッドレステスト等)や id 無効ならプレースホルダのまま=エディタ機能は生きる。
            // ただし「開いたのに何も出ない」を無言にしない — 外れた理由を Output Log へ出す(log があれば)。
            if (preview != null && assetId.IsValid && view.ViewportHost is { } host)
            {
                // タブクローズ → shell.Closed → サービスが Close 送信=ランタイムが窓をプールへ返す。
                // 戻りのセッション ID がこの窓の IPC 宛先(preview.viewmode)。
                vm.SessionId = preview.OpenEmbedded(assetId, PrefabAssetTypeId, new TabShell(tab, host));
            }
            else if (log != null)
            {
                string reason = preview == null ? "AssetPreviewService 未登録"
                    : !assetId.IsValid ? "AssetId が無効"
                    : "ViewportHost が null(x:Name 生成フィールド未代入 = InitializeComponent の生成版が呼ばれていない)";
                log.Log(ZenEditor.Core.Services.LogLevel.Warning,
                    $"Prefab エディタのビューポート埋め込みを開始できません: {reason}", "AssetPreview");
            }

            return tab;
        }
    }
}
