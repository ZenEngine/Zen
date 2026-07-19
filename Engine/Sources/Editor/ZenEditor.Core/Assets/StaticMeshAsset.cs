using ZenEditor.Core.Serialization;
using System.ComponentModel;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ランタイム StaticMesh アセット。ジオメトリ(頂点/インデックス)はネイティブ .znasset の
    /// <b>bulk</b> に格納され(MeshCook が書く)、C# 側は型キー/識別のみを担う。
    /// import は <c>Tools/Fbx2Asset.exe</c>(FBX→.znasset)、cook は <see cref="StaticMeshCooker"/>
    /// 経由で <c>Zen-MeshCookHost.dll</c>(.znasset→cook 済み .znasset)。詳細編集プロパティは今後追加。
    /// </summary>
    // wire ID は native の kStaticMeshAssetTypeId(MeshCook/RenderMesh.h)と一致させる。
    // これが無いと型名 FNV-1a になり、Fbx2Asset が書いた .znasset(0x4853544D)を型解決できず cook 不能。
    [AssetType(0x4853544Du)]
    public sealed class StaticMeshAsset : Asset
    {
        [Browsable(false)]
        [ZField(1)]
        public string Name { get; set; } = string.Empty;
    }
}
