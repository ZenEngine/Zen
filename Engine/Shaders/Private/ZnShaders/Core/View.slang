// ビュー変換の共通算術(スクリーン UV ⇔ NDC ⇔ ワールド座標)。行列は引数で受け取り
// グローバル(PerView 等)へは依存しない純関数なので、任意のパスから使える。
//
// 規約:
//  - UV は top-left 原点 [0,1]。NDC は Y 上向き [-1,1](Y 反転を UvToNdc/NdcToUv が吸収)。
//  - 深度は reverse-Z(近平面 = 1、遠平面 = 0)。ワールド復元は clip→world の invViewProj を渡す。
module "ZnShaders.Core.View";

// top-left UV [0,1] → NDC [-1,1](Y 反転)。
public float2 UvToNdc(float2 uv)
{
    return uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
}

// NDC [-1,1] → top-left UV [0,1](UvToNdc の逆)。
public float2 NdcToUv(float2 ndc)
{
    return ndc * float2(0.5, -0.5) + 0.5;
}

// clip(ndc.xy + depth)から invViewProj でワールド座標を復元(透視除算込み)。
public float3 WorldPositionFromNdc(float4x4 invViewProj, float2 ndc, float depth)
{
    const float4 worldH = mul(invViewProj, float4(ndc, depth, 1.0));
    return worldH.xyz / worldH.w;
}

// top-left UV + 深度からワールド座標を復元。
public float3 WorldPositionFromUv(float4x4 invViewProj, float2 uv, float depth)
{
    return WorldPositionFromNdc(invViewProj, UvToNdc(uv), depth);
}

// ワールド座標を viewProj で clip→top-left UV へ再投影する。w<=0(カメラ背後)は valid=false
// (返り値の UV は未定義。呼び出し側は valid で分岐する)。
public float2 UvFromWorldPosition(float4x4 viewProj, float3 worldPos, out bool valid)
{
    const float4 clip = mul(viewProj, float4(worldPos, 1.0));
    valid = clip.w > 0.0;
    return NdcToUv(clip.xy / clip.w);
}

// ピクセル(top-left UV)を通るカメラのワールドレイ方向。reverse-Z の遠平面(depth=0)は
// w≈0 で NaN になるため、近平面(depth=1)を逆投影した点への方向を使う。
public float3 CameraRayDirection(float4x4 invViewProj, float3 cameraWorldPos, float2 uv)
{
    const float3 nearWorld = WorldPositionFromNdc(invViewProj, UvToNdc(uv), 1.0);
    return normalize(nearWorld - cameraWorldPos);
}
