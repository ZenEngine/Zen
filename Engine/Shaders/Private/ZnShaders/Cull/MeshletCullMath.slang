// メッシュレット GPU カリングの **純粋数学関数**(cbuffer/リソース非依存・全入力を明示引数で受ける)。
// MeshletCull.slang の cbuffer 読み関数(ProjectedClusterError/SphereInFrustum)から分離した理由 =
// **CPU 単体テスト可能にするため**(Slang CPU host-callable で RendererTests から実行)。過剰カリングで
// 溶かした reverse-Z 投影誤差の距離式・フラスタム球判定の符号を GPU を起こさず固定する。
module "ZnShaders.Cull.MeshletCullMath";

// 誤差球の投影スクリーン誤差(px)。全てワールド空間で受ける(cameraPos/lodScale も明示)。
// distance は **球面まで**(中心距離から半径を引く)= 中心距離で割るより誤差を大きく見積もる(安全側。球の中の
// どの点も中心より近くにあり得る)。親球が子球を包むなら親の距離 ≤ 子の距離で、親の誤差 ≥ 子の誤差と合わせて
// 投影誤差も親 ≥ 子になる(切り口が一意になる根拠。中心距離では成り立たない)。下限 1e-3 でゼロ除算回避。
// LOD cut(誤差 <= 閾値なら粗い段を許す)と DAG cut の両方が同じこの式を使う。
public float ProjectClusterErrorPx(float3 cameraPos, float lodScale, float3 centerWorld, float radiusWorld, float errorWorld)
{
    const float distance = max(length(centerWorld - cameraPos) - radiusWorld, 1e-3);
    return errorWorld * lodScale / distance;
}

// ortho(平行投影)の投影誤差(px)。平行投影は距離に依存しない: 誤差[world] × lodScale。
// シャドウカスケード(ortho 標準 Z)では lodScale = 1 / texelWorldSize(シャドウマップ 1 テクセルの
// ワールドサイズの逆数)= 「誤差がシャドウテクセル何個ぶんか」(LOD の粒度をシャドウマップの解像度に合わせる)。
public float ProjectClusterErrorOrthoPx(float lodScale, float errorWorld)
{
    return errorWorld * lodScale;
}

// **ページ化メッシュの切り口**(Docs/Design/MeshStreaming.md §5.4)。常駐していない細部の代わりに、常駐している粗いクラスタで止める。
//   ideal   = 自分で十分細かい && 親は粗すぎる(= 全部常駐していたら描く切り口。従来の DAG cut)
//   draw    = 自分のグループが常駐 && 親は粗すぎる && (自分で十分細かい || 子グループが常駐していない)
//   request = ideal && 自分のグループが常駐していない(= 目標の細かさのページを、途中の段を待たずに直接要求する)
// 常駐が上向きに閉じている(細かいページは依存する粗いページが揃ってから常駐する)限り、穴も二重描画も出ない:
// 子グループ C の各クラスタの parentTooCoarse は、C から生成した集合 S(C) の各クラスタの selfOk の否定と同じ値
// (同じ誤差球・同じ式)。C が未常駐なら C は描かれず、S(C) 全体が C の面をちょうど覆う。
public static const uint kClusterCutDraw = 1u;
public static const uint kClusterCutRequest = 2u;
public uint EvaluateClusterCut(float selfErrorPx, float parentErrorPx, bool isRoot, float threshold,
    bool selfResident, bool childResident)
{
    const bool selfOk = selfErrorPx <= threshold;
    const bool parentTooCoarse = isRoot || parentErrorPx > threshold;
    const bool draw = selfResident && parentTooCoarse && (selfOk || !childResident);
    uint result = draw ? kClusterCutDraw : 0u;
    if (selfOk && parentTooCoarse && !selfResident)
    {
        result |= kClusterCutRequest;
    }
    return result;
}

// 球がフラスタム内(またはまたぎ)か。平面法線は内向き = `dot(n, center) + w >= -radius` で可視側。
// 1 平面でも外側(< -radius)なら不可視。保守的(またぎは可視扱い)。
public bool SphereInFrustumPlanes(float4 planes[6], float3 center, float radius)
{
    [unroll]
    for (uint i = 0; i < 6; ++i)
    {
        const float4 plane = planes[i];
        if (dot(plane.xyz, center) + plane.w < -radius)
        {
            return false;
        }
    }
    return true;
}

// Hi-Z オクルージョンの **テクスチャに触れない全計算**(射影・reverse-Z near深度・mip選択・画面外/粗mip判定)。
// IsOccludedByHzb からテクスチャサンプリング以外を切り出した = **過剰カリングで溶かしたロジックを CPU で固定**。
// proceed=false は保守的に可視(reason に理由)。proceed=true なら texelMin..texelMax を mip でサンプルして
// farthest を取り、`nearestDepth < farthest` で隠蔽判定する(その2行だけがテクスチャ依存でシェーダに残る)。
public struct HzbProbeSetup
{
    public bool proceed;      // false = 早期リターン(保守的に可視)
    public float nearestDepth; // reverse-Z: 球の最近点(最大深度値)
    public float2 uvMin;
    public float2 uvMax;
    public uint mip;
    public int2 texelMin;     // サンプル範囲(mip 内)
    public int2 texelMax;
    public uint2 mipSize;
    public uint reason;       // 0=続行 1=disabled 2=near中心 3=near隅 4=画面外 5=粗mip
};

// 画面 AABB(ndc)→ UV 変換・画面外判定・mip 選択+4x4 refinement・粗 mip 保守化・texel 範囲の
// **共通尾部**(reverse-Z 透視版と ortho 標準 Z 版で完全に同一)。s.nearestDepth は呼び出し側が設定済み。
void FinishHzbProbeSetup(inout HzbProbeSetup s, float2 ndcMin, float2 ndcMax,
    uint hzbWidth, uint hzbHeight, uint hzbMipCount, uint occlusionMinHzbTexels)
{
    const float2 uvMin = float2(ndcMin.x, -ndcMax.y) * 0.5 + 0.5; // NDC[-1,1]→UV[0,1](Y 反転)
    const float2 uvMax = float2(ndcMax.x, -ndcMin.y) * 0.5 + 0.5;
    s.uvMin = uvMin;
    s.uvMax = uvMax;

    // 画面外/部分外は保守的に可視(前フレーム Hi-Z にデータが無い領域では隠蔽を断定できない)。
    if (uvMin.x < 0.0 || uvMin.y < 0.0 || uvMax.x > 1.0 || uvMax.y > 1.0) { s.reason = 4; return; }

    // 矩形が 2x2 に収まる mip を選ぶ。
    const float2 sizePixels = (uvMax - uvMin) * float2(hzbWidth, hzbHeight);
    uint mip = (uint)ceil(log2(max(max(sizePixels.x, sizePixels.y), 1.0)));
    mip = min(mip, hzbMipCount - 1);

    // 4x4 refinement: 1段細かい mip でも矩形が 4 テクセル以内なら下げる(判定精度↑)。
    if (mip > 0)
    {
        const uint mipFiner = mip - 1;
        const uint2 finerSize = uint2(max(hzbWidth >> mipFiner, 1u), max(hzbHeight >> mipFiner, 1u));
        const int2 f0 = int2(uvMin * finerSize);
        const int2 f1 = int2(uvMax * finerSize);
        if (f1.x - f0.x < 4 && f1.y - f0.y < 4) { mip = mipFiner; }
    }
    s.mip = mip;

    const uint2 mipSize = uint2(max(hzbWidth >> mip, 1u), max(hzbHeight >> mip, 1u));
    s.mipSize = mipSize;

    // 粗すぎる mip は保守的に可視(単一フレーム Hi-Z フィードバックで可視物が居着く=消えるのを防ぐ)。
    if (mipSize.x < occlusionMinHzbTexels || mipSize.y < occlusionMinHzbTexels) { s.reason = 5; return; }

    s.texelMin = clamp(int2(uvMin * mipSize), int2(0, 0), int2(mipSize) - 1);
    s.texelMax = clamp(int2(uvMax * mipSize), int2(0, 0), int2(mipSize) - 1);
    s.proceed = true;
}

HzbProbeSetup MakeEmptyHzbProbeSetup()
{
    HzbProbeSetup s;
    s.proceed = false;
    s.nearestDepth = 0.0;
    s.uvMin = float2(0.0, 0.0);
    s.uvMax = float2(0.0, 0.0);
    s.mip = 0;
    s.texelMin = int2(0, 0);
    s.texelMax = int2(0, 0);
    s.mipSize = uint2(0, 0);
    s.reason = 0;
    return s;
}

public HzbProbeSetup ComputeHzbProbe(float4x4 prevViewProj, float3 centerWorld, float radiusWorld,
    uint occlusionEnabled, uint hzbWidth, uint hzbHeight, uint hzbMipCount, uint occlusionMinHzbTexels)
{
    HzbProbeSetup s = MakeEmptyHzbProbeSetup();

    if (occlusionEnabled == 0) { s.reason = 1; return s; }

    const float4 clipCenter = mul(prevViewProj, float4(centerWorld, 1.0));
    if (clipCenter.w <= radiusWorld) { s.reason = 2; return s; } // near またぎ/背後 = 保守的に可視

    // reverse-Z 無限遠: clip.z = near 定数、clip.w = view 深度。view を radius ぶん近づけた最近点の深度。
    s.nearestDepth = clipCenter.z / (clipCenter.w - radiusWorld);

    // 画面 AABB: 球の 8 隅を投影(mul のみ = 行/列アクセスに依存しない = グレージング角の過剰カリング回避)。
    float2 ndcMin = float2(1e30, 1e30);
    float2 ndcMax = float2(-1e30, -1e30);
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const float3 corner = centerWorld + radiusWorld * float3(
            (i & 1) != 0 ? 1.0 : -1.0, (i & 2) != 0 ? 1.0 : -1.0, (i & 4) != 0 ? 1.0 : -1.0);
        const float4 clip = mul(prevViewProj, float4(corner, 1.0));
        if (clip.w <= 1e-6) { s.reason = 3; return s; } // 隅が near またぎ = 保守的に可視
        ndcMin = min(ndcMin, clip.xy / clip.w);
        ndcMax = max(ndcMax, clip.xy / clip.w);
    }

    FinishHzbProbeSetup(s, ndcMin, ndcMax, hzbWidth, hzbHeight, hzbMipCount, occlusionMinHzbTexels);
    return s;
}

// **ortho(平行光シャドウ・標準 Z)版**の HZB プローブ。透視版との差分:
// - w=1(除算不要)なので near 跨ぎ(reason 2/3)のクラスが存在しない。
// - nearestDepth = AABB 8 隅の最小 z(標準 Z: 小さい = ライトに近い)。AABB ⊇ 球かつ z は隅で極値を
//   取る(線形)ので保守側。負(ライト near より手前)はパンケーキング(depth clamp)と整合する 0 へ
//   クランプ → 判定 `nearest > farthest` が偽になり保守的に可視。
// - 判定の向きは呼び出し側で反転: HZB は **Max 縮小**(タイル最遠 = 最大値)、`nearest > farthest` = 隠蔽。
// 出典: REAC 2025 Capcom p51-66(シャドウの二相オクルーダ=前フレームシャドウマップ)。
public HzbProbeSetup ComputeHzbProbeOrtho(float4x4 lightViewProj, float3 centerWorld, float radiusWorld,
    uint occlusionEnabled, uint hzbWidth, uint hzbHeight, uint hzbMipCount, uint occlusionMinHzbTexels)
{
    HzbProbeSetup s = MakeEmptyHzbProbeSetup();

    if (occlusionEnabled == 0) { s.reason = 1; return s; }

    float2 ndcMin = float2(1e30, 1e30);
    float2 ndcMax = float2(-1e30, -1e30);
    float minZ = 1e30;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const float3 corner = centerWorld + radiusWorld * float3(
            (i & 1) != 0 ? 1.0 : -1.0, (i & 2) != 0 ? 1.0 : -1.0, (i & 4) != 0 ? 1.0 : -1.0);
        const float4 clip = mul(lightViewProj, float4(corner, 1.0));
        ndcMin = min(ndcMin, clip.xy);
        ndcMax = max(ndcMax, clip.xy);
        minZ = min(minZ, clip.z);
    }
    s.nearestDepth = max(minZ, 0.0);

    FinishHzbProbeSetup(s, ndcMin, ndcMax, hzbWidth, hzbHeight, hzbMipCount, occlusionMinHzbTexels);
    return s;
}

// **正射影メインビュー(reverse-Z)版**の HZB プローブ(エディタの Top/Front 等)。透視版に正射影行列を
// 渡すと w=1 のため `nearestDepth = z / (1 - radius)` が破綻する(radius>=1 で reason 2、それ未満でも
// 深度が過大 = 判定が常に偽)ので専用に分ける。判定の向きは透視版と同じ(Min 縮小 HZB・nearest < farthest)。
// - nearestDepth = AABB 8 隅の最大 z(reverse-Z: 大きい = 近い)。z は線形なので隅で極値を取り保守側。
//   1 超(near より手前)は 1 へクランプ = 何より近い = 隠れない。
public HzbProbeSetup ComputeHzbProbeOrthoReverseZ(float4x4 prevViewProj, float3 centerWorld, float radiusWorld,
    uint occlusionEnabled, uint hzbWidth, uint hzbHeight, uint hzbMipCount, uint occlusionMinHzbTexels)
{
    HzbProbeSetup s = MakeEmptyHzbProbeSetup();

    if (occlusionEnabled == 0) { s.reason = 1; return s; }

    float2 ndcMin = float2(1e30, 1e30);
    float2 ndcMax = float2(-1e30, -1e30);
    float maxZ = -1e30;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const float3 corner = centerWorld + radiusWorld * float3(
            (i & 1) != 0 ? 1.0 : -1.0, (i & 2) != 0 ? 1.0 : -1.0, (i & 4) != 0 ? 1.0 : -1.0);
        const float4 clip = mul(prevViewProj, float4(corner, 1.0));
        ndcMin = min(ndcMin, clip.xy);
        ndcMax = max(ndcMax, clip.xy);
        maxZ = max(maxZ, clip.z);
    }
    s.nearestDepth = min(maxZ, 1.0);

    FinishHzbProbeSetup(s, ndcMin, ndcMax, hzbWidth, hzbHeight, hzbMipCount, occlusionMinHzbTexels);
    return s;
}
