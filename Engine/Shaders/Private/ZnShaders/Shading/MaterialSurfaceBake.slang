// レイトレのヒット面のマテリアルを UV 空間に焼く(Docs/Design/RtSurfaceBake.md)。
// cook がマテリアルごとに生成コードをこのテンプレートへ差し込み、エントリ CsMaterialSurfaceBake の DXIL を作る。
// 実行時(RtSurfaceBakeCache)が MI ごとのパラメータブロックで dispatch し、[0,1]² の各テクセルで evalSurface を呼ぶ。
// ヒット点はヒットしたメッシュの UV(wrap)でこの結果を引く = メッシュ単位ではなくマテリアル単位で焼く(§3.1)。
//
// 出力:
//   A = RGBA8_UNORM: rgb = ベースカラー(リニア。mip を単純平均で作れるように符号化しない)、a = 不透明度
//       (Masked = alphaTestPasses の 1/0。mip で被覆率になる / 半透明 = surface.alpha / それ以外 = 1)
//   B = RGBA16F:     rgb = 発光(シーンの放射輝度。生成シェーダの emissive と同じ単位)、a = 0
//   C = RGBA8_UNORM: r = 粗さ、g = 金属、b = マテリアル AO、a = 0
// 画素の文脈は中立の値(§3.5)。グラフがそれ以外の文脈を読むかは product の印(SurfaceContextReads)で分かる。
module "ZnShaders.Shading.MaterialSurfaceBake";

import ZnShaders.Scene.ZenMaterial;

cbuffer MaterialSurfaceBakeConstants : register(b2)
{
    uint gBakeMaterialBufferSrv; // 共有マテリアルパラメータバッファ(raw SRV)
    uint gBakeParamOffset;       // この MI のパラメータブロックの先頭(bytes)
    uint gBakeResolution;        // 焼く正方形の一辺(テクセル)
    uint gBakeBaseUav;           // A
    uint gBakeEmissiveUav;       // B
    uint gBakeRoughMetalUav;     // C
    float gBakeTime;             // ctx.time(Time を使うマテリアルは焼いた時刻の値になる)
};

/** テクセル texel の中心で evalSurface を評価して A/B/C を書く。範囲外のスレッドは何もしない。 */
public void MaterialSurfaceBakeComputeStage<M : IMaterial>(uint2 texel)
{
    if (texel.x >= gBakeResolution || texel.y >= gBakeResolution)
    {
        return;
    }
    const float invResolution = 1.0 / float(gBakeResolution);
    const float2 uv = (float2(texel) + 0.5) * invResolution;

    // 中立の文脈(RtSurfaceBake.md §3.5)。UV の微分 = テクセルの大きさ(ミップの選択が焼く解像度に合う)。
    SurfaceContext ctx;
    ctx.positionWS = float3(0.0, 0.0, 0.0);
    ctx.normalWS = float3(0.0, 0.0, 1.0);
    ctx.viewDirWS = float3(0.0, 0.0, 1.0);
    ctx.uv0 = uv;
    ctx.uv0Ddx = float2(invResolution, 0.0);
    ctx.uv0Ddy = float2(0.0, invResolution);
    ctx.positionDdxWS = float3(0.0, 0.0, 0.0);
    ctx.positionDdyWS = float3(0.0, 0.0, 0.0);
    ctx.time = gBakeTime;
    ctx.tangentWS = float4(1.0, 0.0, 0.0, 1.0);
    ctx.color0 = float4(1.0, 1.0, 1.0, 1.0);
    ctx.uv1 = uv;
    ctx.uv1Ddx = ctx.uv0Ddx;
    ctx.uv1Ddy = ctx.uv0Ddy;
    ctx.localToWorld = IdentityLocalToWorld(); // オブジェクトは中立(単位行列)= 近似(cook の印 Object)
    // UV0 と UV1 は同じ座標(どちらの UV で引くかはヒット側が決める。両方を読むグラフは近似 = cook の印)。

    ByteAddressBuffer paramsBuffer = (DescriptorHandle<ByteAddressBuffer>)gBakeMaterialBufferSrv;
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(gBakeParamOffset);

    M material;
    const MaterialSurface surface = material.evalSurface(ctx, params);
    float opacity = saturate(surface.alpha);
    if (M.usesAlphaTest)
    {
        opacity = material.alphaTestPasses(ctx, params) ? 1.0 : 0.0;
    }

    DescriptorHandle<RWTexture2D<float4>> baseHandle = (DescriptorHandle<RWTexture2D<float4>>)gBakeBaseUav;
    RWTexture2D<float4> baseTarget = baseHandle;
    baseTarget[texel] = float4(saturate(surface.baseColor), opacity);

    DescriptorHandle<RWTexture2D<float4>> emissiveHandle = (DescriptorHandle<RWTexture2D<float4>>)gBakeEmissiveUav;
    RWTexture2D<float4> emissiveTarget = emissiveHandle;
    emissiveTarget[texel] = float4(max(surface.emissive, float3(0.0, 0.0, 0.0)), 0.0);

    DescriptorHandle<RWTexture2D<float4>> roughMetalHandle = (DescriptorHandle<RWTexture2D<float4>>)gBakeRoughMetalUav;
    RWTexture2D<float4> roughMetalTarget = roughMetalHandle;
    roughMetalTarget[texel] = float4(saturate(surface.roughness), saturate(surface.metallic),
        saturate(material.evalAmbientOcclusion(ctx, params)), 0.0);
}
