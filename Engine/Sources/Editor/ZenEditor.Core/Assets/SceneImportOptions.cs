using System.ComponentModel;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// シーン系ソース(FBX/glTF)のインポート設定の共通部。<see cref="IAssetImporter.CreateDefaultOptions"/> が返し、
    /// インポート時のダイアログ(<see cref="IImportOptionsPrompt"/>)で編集され、<see cref="IImportLedger"/> へ
    /// JSON で記録される(再インポートは記録された設定で同条件再生成)。
    /// 表示メタは設定画面と同じ C# 標準属性(DisplayName/Category/Description)。
    /// <b>public 読み書きプロパティ = 設定項目</b>。JSON 往復できる型(プリミティブ/enum)に限る。
    /// </summary>
    public class SceneImportOptions
    {
        [DisplayName("Create Subfolder")]
        [Category("Scene")]
        [Description("取り込み先に <ソース名> フォルダを作り、その中へメッシュ/マテリアル/テクスチャを配置する。OFF は対象フォルダ直下")]
        public bool CreateSubfolder { get; set; } = true;

        [DisplayName("Mesh Asset Names")]
        [Category("Scene")]
        [Description("メッシュ資産の名前を何から取るか。NodeName = そのメッシュを最初に使ったノード(配置)の名前(既定)。"
            + "MeshName = ソースのメッシュの名前(無ければノードの名前。同名の別メッシュには _2, _3 … を付ける)。"
            + "同じメッシュを多数のノードが使うシーンでは MeshName にしないと、資産が配置物の名前になる")]
        public SceneMeshAssetNaming MeshAssetNames { get; set; } = SceneMeshAssetNaming.NodeName;

        [DisplayName("Import Materials")]
        [Category("Materials")]
        [Description("ソースのマテリアル定義から M_<名前> の MaterialAsset を生成してスロットへ割り当てる。OFF はスロット名だけ(未割当)")]
        public bool ImportMaterials { get; set; } = true;

        [DisplayName("Import Textures")]
        [Category("Materials")]
        [Description("マテリアルが参照するテクスチャを探して取り込む(既存の同名テクスチャは再利用)。OFF は定数色のマテリアルになる")]
        public bool ImportTextures { get; set; } = true;
    }
}
