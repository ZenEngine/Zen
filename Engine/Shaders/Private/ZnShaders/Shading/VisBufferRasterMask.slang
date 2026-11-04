// VisBuffer マスクラスタのマテリアルテンプレート。Masked マテリアルのメッシュレットを
// 「エンジン MS(MsVisBufferRasterMasked)+ cook 産マスク評価 PS」のメッシュ PSO で描くための
// 共有 varying 契約とピクセルステージを定義する。
//
// マスク評価は **ここ(ラスタの PS)で 1 回だけ**行う。リゾルブは discard しない
// (可視性はラスタで確定済み。二重評価はミップ選択差で「深度だけ残る穴」を作るため禁止)。
// PS なので HW quad 微分が使える = 生成マテリアルの暗黙微分 Sample / SampleGrad 両版がそのまま通る。
//
// 消費者は 2 種:
//  - エンジン(Passes/VisBufferRaster.slang): MsVisBufferRasterMasked が varying を出力する
//  - エディタの MaterialCooker: VisBufferMaskPixelStage<GeneratedMaterial> を PS として cook し、
//    DXIL を .znasset(bulk)へ格納する(VisBufferMaskShaderChunk)
//
// **varying 構造体は凍結契約**: エンジン MS(ビルド時再コンパイル)と cook 済み PS(znasset に焼き込み)
// が署名を共有する。変更はこのモジュール内で完結させること(ZnShaders 配下 = CacheStamp が自動で
// 全マテリアルを再 cook する)。
module "ZnShaders.Shading.VisBufferRasterMask";

import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Scene.FoliageFade; // 距離フェードのディザ

public struct VisBufferMaskVertex
{
    public float4 position : SV_Position;
    public float2 uv0 : MASK_UV0;
    // 頂点カラー / UV1(マスクが頂点カラーの α や UV1 のテクスチャを読めるように。VertexColorUv1.md §3.2)。
    public float4 color0 : MASK_COLOR0;
    public float2 uv1 : MASK_UV1;
    // ワールド座標(マスクが World Position を読めるように。視線・法線はマスクでは使えない = コンパイラがエラーにする)。
    public float3 positionWS : MASK_POSITIONWS;
};

// VisBufferMaskPrimitive.fade の bit 9: マスクのテクスチャを mip tail でクランプする(影の Masked。r.Shadow.Masked.TailMips)。
public static const uint kMaskPrimitiveClampToTailMip = 0x200u;

public struct VisBufferMaskPrimitive
{
    public nointerpolation uint payload : VIS_PAYLOAD;
    // マテリアルパラメータの引き先(MS が slot table から解決して渡す。PS はエンジン cbuffer を読まない =
    // cook 済み DXIL がエンジン側 b2 レイアウトに依存しない)。
    public nointerpolation uint paramOffsetBytes : MASK_PARAM_OFFSET;
    public nointerpolation uint materialBufferSrv : MASK_MATERIAL_SRV;
    public nointerpolation float timeSeconds : MASK_TIME;   // SurfaceContext.time(MS がパス定数から転写)
    public nointerpolation uint fade : MASK_FADE;           // 距離フェード(instance.flags bit 8..15。0 = 不透明)
};

/**
* マスク評価ピクセルステージ。alphaTestPasses が false の画素を discard し、通過画素は
* payload(VisBuffer の R32_UINT 契約 = `(slot << 7 | tri) + 1`)をそのまま書く。
* SurfaceContext は UV 系・頂点カラー・ワールド座標が実値。視線・法線はマスクのグラフから読めない
* (World Position 以外の幾何ノードはコンパイラが Opacity Mask でエラーにする)ので中立の値。
*/
public uint VisBufferMaskPixelStage<M : IMaterial>(VisBufferMaskVertex vertex, VisBufferMaskPrimitive primitive)
{
    // プリミティブ属性 = PS の wave に複数プリミティブ(別インスタンス)が混ざりうる(nonuniform 必須)。
    ByteAddressBuffer paramsBuffer = nonuniform((DescriptorHandle<ByteAddressBuffer>)primitive.materialBufferSrv);
    M.ParameterType params = paramsBuffer.Load<M.ParameterType>(primitive.paramOffsetBytes);

    SurfaceContext ctx;
    ctx.positionWS = vertex.positionWS;
    ctx.normalWS = float3(0.0, 0.0, 1.0);
    ctx.uv0 = vertex.uv0;
    ctx.viewDirWS = float3(0.0, 0.0, 1.0);
    ctx.uv0Ddx = ddx(vertex.uv0);
    ctx.uv0Ddy = ddy(vertex.uv0);
    ctx.positionDdxWS = ddx(vertex.positionWS);
    ctx.positionDdyWS = ddy(vertex.positionWS);
    ctx.time = primitive.timeSeconds;
    ctx.tangentWS = float4(0.0, 0.0, 0.0, 0.0); // マスク評価に接空間は不要(position/normal と同じ 0 契約)
    ctx.color0 = vertex.color0;
    ctx.uv1 = vertex.uv1;
    ctx.uv1Ddx = ddx(vertex.uv1);
    ctx.uv1Ddy = ddy(vertex.uv1);
    SetNeutralObjectContext(ctx); // マスクの式では Object 系・Exposure のノードは cook が拒否する(MaterialObjectContext.md O5 まで)

    // 影の MS は fade に kMaskPrimitiveClampToTailMip を立てる(影は距離フェードの対象外 = 下位 9 bit は 0)。
    gMaterialClampToTailMip = (primitive.fade & kMaskPrimitiveClampToTailMip) != 0;
    M material;
    if (!material.alphaTestPasses(ctx, params))
    {
        discard;
    }
    // 距離フェード(GPU 生成の植生): マスク評価と同じ段でディザ棄却。
    if (FoliageFadeDiscard(primitive.fade, vertex.position.xy))
    {
        discard;
    }
    return primitive.payload;
}
