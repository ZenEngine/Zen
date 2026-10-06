// **地形ノードの「存在しない面」の判定**(Docs/Design/Terrain.md §3 / DistantShadows.md)。
// 表示用の頂点生成(Passes/TerrainVertexGen)と遠景影の深度描画(Passes/FarTerrainShadow)が同じ規則で、
//   - 有効 quad 数の外(セクタ数が粗いノードの幅で割り切れない端。cook は隣の複製で埋めている)
//   - 穴(MaterialID 255)
// を退化させる。二重実装にしない(どちらか片方だけ直すと、表示と影で地形の形が食い違う)。
module "ZnShaders.Terrain.NodeMask";

public static const uint kTerrainHoleMaterialId = 255;

/** 頂点 (x,z) が穴(MaterialID 255)か。範囲外は clamp(境界列は隣ノードと共有 = 同じ ID)。SRV 無効 = 穴なし。 */
public bool TerrainIsHoleVertex(uint materialIdSrv, int x, int z, int samplesPerNode)
{
    if (materialIdSrv == 0xFFFFFFFFu)
    {
        return false;
    }
    const int last = samplesPerNode - 1;
    // ノードは描画単位(= 一様)なので nonuniform は不要。
    Texture2DArray<float> tex = (DescriptorHandle<Texture2DArray<float>>)materialIdSrv;
    const float v = tex.Load(int4(clamp(x, 0, last), clamp(z, 0, last), 0, 0));
    return uint(v * 255.0 + 0.5) == kTerrainHoleMaterialId;
}

/** 有効範囲外の頂点を境界頂点へ畳む(位置・高さが境界頂点と完全一致 = 退化三角形 = 描かれない)。 */
public int TerrainClampToValidQuads(int sample, uint validQuads)
{
    return min(sample, int(validQuads));
}
