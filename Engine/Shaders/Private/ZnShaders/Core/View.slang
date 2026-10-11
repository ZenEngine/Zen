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

// ピクセル(top-left UV)を通るカメラのワールドレイ方向。無限遠 reverse-Z 射影
// (PerspectiveInfiniteReverseRh)前提: 遠平面 depth=0 の逆射影は同次 w=0 の「無限遠点」で、
// その xyz がレイ方向そのもの(平行移動成分は w=0 に掛かるため厳密に消える)。
// 近平面点との差分(nearWorld - cameraWorldPos)で方向を作ると、カメラが原点から遠いとき
// 巨大値同士の減算で fp32 の桁落ちが起きて方向が壊れるため、その形は使わない。
public float3 CameraRayDirection(float4x4 invViewProj, float2 uv)
{
    const float4 dirH = mul(invViewProj, float4(UvToNdc(uv), 0.0, 1.0));
    return normalize(dirH.xyz); // w(≈0)は使わない
}

/**
* 静止画素の前フレームの UV(カメラの動きだけで再投影する)。velocity が 0 の画素(静止物・空)に使う。
* 復元・再投影とも unjittered 行列の組で行う(ジッタ入りと混ぜると、再投影誤差がジッタ位相で毎フレーム振動して履歴がぼける)。
* 空(depth == 0)は無限遠として視線方向だけを前フレーム行列で再投影する(w = 0 で平行移動が消える)。
* 前フレームでカメラ背面になる点は画面外のセンチネル (2, 2) を返す(同じ位置の無関係な履歴を拾わないよう、呼び出し側の
* 範囲外判定で必ず捨てられる値。ScreenVelocityFromClip と同じ考え方)。
*/
public float2 PreviousUvFromCameraMotion(float4x4 invViewProjUnjittered, float4x4 prevViewProj, float2 uv, float depth)
{
    if (depth > 0.0)
    {
        const float3 worldPos = WorldPositionFromUv(invViewProjUnjittered, uv, depth);
        bool valid;
        const float2 reprojected = UvFromWorldPosition(prevViewProj, worldPos, valid);
        return valid ? reprojected : float2(2.0, 2.0);
    }
    const float3 dirW = CameraRayDirection(invViewProjUnjittered, uv);
    const float4 prevClip = mul(prevViewProj, float4(dirW, 0.0));
    return prevClip.w > 0.0 ? NdcToUv(prevClip.xy / prevClip.w) : float2(2.0, 2.0);
}

/**
* スクリーン空間の velocity(UV 差分 = cur − prev、y 反転。TAA は prevUv = uv − velocity)を今/前フレームの clip から作る。
* 前フレームでカメラ背面(w <= 0)は画面上の前位置が定義できない。clamp 除算だと符号反転した NDC が偶然画面内に着地して
* 誤った履歴を混ぜ得るし、velocity = 0 だと TAA の静的経路(カメラ再投影)が同じ理由で失敗して同位置履歴 = ゴーストになる。
* 棄却が保証される画面外センチネル (2, 2) を返す(prevUv = uv − velocity が常に [0,1] 外 → 履歴を捨てる)。
*/
public float2 ScreenVelocityFromClip(float4 curClip, float4 prevClip)
{
    if (prevClip.w <= 1e-6)
    {
        return float2(2.0, 2.0);
    }
    const float2 curNdc = curClip.xy / curClip.w;
    const float2 prevNdc = prevClip.xy / prevClip.w;
    return (curNdc - prevNdc) * float2(0.5, -0.5);
}

/**
* 画素の再投影から velocity を作る(ScreenVelocityFromClip と同じ規約)。ndc / deviceDepth = 現フレームのラスタ(ジッタ入り)の位置。
* clipToCurClip = ジッタ入りの現クリップ → ジッタ無しの現クリップ、clipToPrevClip = → 前フレームのクリップ(物体の動きを含めてよい)。
* 同次座標を w で割る前の比だけを使うので、(ndc, depth, 1) をそのまま掛けてよい(現フレームの w は正)。
*/
public float2 ScreenVelocityFromReprojection(float2 ndc, float deviceDepth, float4x4 clipToCurClip, float4x4 clipToPrevClip)
{
    const float4 clip = float4(ndc, deviceDepth, 1.0);
    return ScreenVelocityFromClip(mul(clipToCurClip, clip), mul(clipToPrevClip, clip));
}
