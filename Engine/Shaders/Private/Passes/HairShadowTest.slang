// テスト専用(RendererTests の HairSunShadowPassTest)。髪の太陽の影(ZnShaders/Shading/HairShadow.slang の HairSunShadow)を
// 任意の受光点で評価して返す。参照されない限り PSO 化されない。
import ZnShaders.Shading.HairShadow;
import ZnShaders.Scene.ZenMaterial; // gLinearClamp(s2 の静的サンプラの正典)

struct HairShadowTestConstants
{
    uint tileCount;
    uint tilesSrv;
    uint tilesOffsetBytes;
    uint depthAtlasSrv;

    uint layersAtlasSrv;
    uint queriesSrv;     // raw: float4[queryCount](xyz = 受光点、w = 除外するインスタンス(整数のビット))
    uint resultsUav;     // RW raw: float[queryCount]
    uint queryCount;
};
ConstantBuffer<HairShadowTestConstants> gHairShadowTest : register(b2);

[numthreads(64, 1, 1)]
[shader("compute")]
void CsHairShadowQuery(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gHairShadowTest.queryCount)
    {
        return;
    }
    ByteAddressBuffer queries = (DescriptorHandle<ByteAddressBuffer>)gHairShadowTest.queriesSrv;
    RWByteAddressBuffer results = (DescriptorHandle<RWByteAddressBuffer>)gHairShadowTest.resultsUav;
    const float4 query = queries.Load<float4>(id.x * 16);
    const float visibility = HairSunShadow(gHairShadowTest.tileCount, gHairShadowTest.tilesSrv, gHairShadowTest.tilesOffsetBytes,
        gHairShadowTest.depthAtlasSrv, gHairShadowTest.layersAtlasSrv, gLinearClamp, query.xyz, asuint(query.w));
    results.Store(id.x * 4, asuint(visibility));
}
