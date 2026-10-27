using ZenEditor.App.AssetEditors;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Core.Modules;
using ZenEditor.UI;
using ZenEditor.AssetTools;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>アセット型ごとのエディタ振り分け(型別プロバイダ + フォールバック仮窓)を登録する。</summary>
    internal sealed class AssetEditorsContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IAssetManager _assets;
        private readonly IUndoRedo _undo;
        private readonly ISceneService _scene;
        private readonly IClipboardService _clipboard;
        private readonly ZenEditor.RuntimePreview.AssetPreviewService _meshPreview;

        public AssetEditorsContribution(IAssetEditorService editors, IAssetManager assets, IUndoRedo undo, ISceneService scene, IClipboardService clipboard, ZenEditor.RuntimePreview.AssetPreviewService meshPreview,
            ZenEditor.DetailPanel.IPropertyEditorRegistry propertyEditors, IAssetTypeRegistry assetTypes)
        {
            _propertyEditors = propertyEditors;
            _assetTypes = assetTypes;
            _editors = editors;
            _assets = assets;
            _undo = undo;
            _scene = scene;
            _clipboard = clipboard;
            _meshPreview = meshPreview;
        }

        private readonly ZenEditor.DetailPanel.IPropertyEditorRegistry _propertyEditors; // 共有編集子(アセットピッカー等)
        private readonly IAssetTypeRegistry _assetTypes; // フォールバックのタブ名(型の表示名)

        public void Contribute()
        {
            // 集中重複ガード: 同じアセットのエディタタブが既にあれば新規オープンせず前面化+点滅。
            // provider へ振り分ける前に IAssetEditorService が必ず通す = 全アセット型が既定でこの挙動になる。
            _editors.ActivateExisting = id => ZenEditor.UI.EditorTabWindow.TryActivateExisting(id);

            // 型別エディタが無い型はフォールバック: 型が分かるアセットは共通の詳細パネル編集(InputAction / InputMappingContext など
            // データ資産はこれで編集・保存できる)。型が分からない・読めないものだけ仮窓。
            _editors.RegisterFallback(new DetailsFallbackAssetEditorProvider(_assets, _assetTypes, _undo, _clipboard, _propertyEditors));
            // "Material" 型のエディタ(provider)は ZenEditor.MaterialEditor が自己登録する。
            // "Texture2D" 型は Texture2DAsset の編集ウィンドウで開く(依存は明示注入)。
            _editors.RegisterProvider(new TextureAssetEditorProvider(_assets, _undo, _clipboard, _propertyEditors));
            // "Terrain" 型は取り込みバー(Import Heightmap…)+ Details の編集タブ。
            _editors.RegisterProvider(new TerrainAssetEditorProvider(_assets, _undo, _clipboard, _propertyEditors));
            // "MaterialParameterCollection" 型はスカラ/ベクトルの表を Details で編集するタブ。
            // Material Parameter Collection(Docs/Design/MaterialParameterCollection.md): スカラ/ベクトルの表を詳細パネルで編集。
            _editors.RegisterProvider(new DetailsAssetEditorProvider<ZenEditor.Material.MaterialParameterCollectionAsset>(
                "Collection", _assets, _undo, _clipboard, _propertyEditors));
            // ブレンドスペース(Docs/Design/AnimBlendSpace.md §6): 軸とサンプルの列を詳細パネルで編集(v1)。
            _editors.RegisterProvider(new DetailsAssetEditorProvider<ZenEditor.Mesh.AnimBlendSpaceAsset>(
                "Blend Space", _assets, _undo, _clipboard, _propertyEditors));
            // "Level" 型はダブルクリックで編集ウィンドウでなくシーンを開く。
            _editors.RegisterProvider(new LevelEditorProvider(_scene));
            // "StaticMesh" 型は 3D ビューアタブ(ランタイムの第 2 窓を埋め込み)。
            _editors.RegisterProvider(new StaticMeshAssetEditorProvider(_meshPreview));
            _editors.RegisterProvider(new SkinnedMeshAssetEditorProvider(_meshPreview)); // 同じビューア(バインドポーズ)
            // "Skeleton"/"AnimClip" 型はアニメプレビュータブ(ボーン表示+joint 階層/タイムライン)。
            _editors.RegisterProvider(new SkeletonAssetEditorProvider(_meshPreview));
            _editors.RegisterProvider(new AnimClipAssetEditorProvider(_meshPreview));
        }
    }
}
