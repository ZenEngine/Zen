using System.ComponentModel;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Core.Assets
{
    /// <summary>FBX インポート設定(<see cref="FbxMeshImporter"/>)。共通部は <see cref="SceneImportOptions"/>。</summary>
    public sealed class FbxImportOptions : SceneImportOptions
    {
        [DisplayName("Meters Per Unit")]
        [Category("Geometry")]
        [Min(0)]
        [Description("単位変換の係数(1 FBX 単位 = 何 m か)。0 = FBX の SystemUnit から自動決定。メタデータが嘘の FBX 向け(cm アセット=0.01、変換なし=1)")]
        public double MetersPerUnit { get; set; }

        [DisplayName("Source Up Axis")]
        [Category("Geometry")]
        [Description("ソースの上方向。Auto = FBX の宣言に従う(通常はこれ)。宣言が嘘のファイルだけ Y/Z を明示する。"
            + "いずれの場合も取り込み時にエンジン規約(右手系・Y 上)へ変換される")]
        public FbxSourceUpAxis SourceUpAxis { get; set; } = FbxSourceUpAxis.Auto;
    }

    /// <summary>ソース FBX の上方向。<see cref="FbxSourceUpAxis.Auto"/> はファイルの宣言を信じる。</summary>
    public enum FbxSourceUpAxis
    {
        /// <summary>FBX の軸系宣言から自動決定(既定)。</summary>
        Auto,

        /// <summary>宣言を無視して Y 上として扱う。</summary>
        Y,

        /// <summary>宣言を無視して Z 上として扱う(Blender 既定の書き出し等)。</summary>
        Z,
    }

    /// <summary>glTF インポート設定(<see cref="GltfMeshImporter"/>)。glTF は仕様上 m 単位。</summary>
    public sealed class GltfImportOptions : SceneImportOptions
    {
        [DisplayName("Meters Per Unit")]
        [Category("Geometry")]
        [Min(0)]
        [Description("単位変換の係数(1 glTF 単位 = 何 m か)。既定 1 = 変換なし(glTF は仕様上 m)。メタデータが嘘のアセットや、"
            + "極小のテスト用モデル(mm 規模)を扱いやすい大きさにするとき向け。幾何は cook の前に変換される")]
        public double MetersPerUnit { get; set; } = 1.0;
    }
}
