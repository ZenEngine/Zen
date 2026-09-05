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
    }

    /// <summary>glTF インポート設定(<see cref="GltfMeshImporter"/>)。glTF は単位が m 固定なので共通部のみ。</summary>
    public sealed class GltfImportOptions : SceneImportOptions
    {
    }
}
