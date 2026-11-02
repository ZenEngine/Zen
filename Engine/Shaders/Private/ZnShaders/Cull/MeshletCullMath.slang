// メッシュレット GPU カリングの **純粋数学関数**(cbuffer/リソース非依存・全入力を明示引数で受ける)。
// MeshletCull.slang の cbuffer 読み関数(ProjectedClusterError/SphereInFrustum)から分離した理由 =
// **CPU 単体テスト可能にするため**(Slang CPU host-callable で RendererTests から実行)。過剰カリングで
// 溶かした reverse-Z 投影誤差の距離式・フラスタム球判定の符号を GPU を起こさず固定する。
module "ZnShaders.Cull.MeshletCullMath";

// 球内の局所的な投影倍率の上界から求めるスクリーン誤差(px)。全てワールド空間、cameraForward は視線方向。
// lodScale は縦横共通の画素焦点距離(異方的な投影では大きい方を渡す)。点 p の投影 Jacobian の最大特異値は
// lodScale * |p| / z^2 = lodScale * sec(theta) / z。中心距離だけでは画面端の角度による拡大を落としてしまう。
// 球の中心深度 z、横距離 b、半径 r に対し zMin=z-r、thetaMax=atan(b/z)+asin(r/|p|) を使う:
//   倍率 <= lodScale * sec(thetaMax) / zMin
//   sec(thetaMax) = (z*sqrt((z-r)*(z+r)+b*b)+b*r) / ((z-r)*(z+r))。
// 最小深度と最大角度は別々の点でもよいので厳密な最大値ではないが、中心角だけの補正と違い球全体を覆う。
// 親球が子球を包含すれば zMin は減少、thetaMax は増加するため、誤差も親 >= 子なら投影誤差も親 >= 子。
// これは局所誤差の換算であり、有限変位や QEM 自体の Hausdorff 上界を保証するものではない。
// LOD cut と DAG cut は同じこの式を使う。r=0 は点の Jacobian と一致する(下記の数値的な球の膨張を除く)。
public float ProjectClusterErrorPx(float3 cameraPos, float3 cameraForward, float lodScale,
    float3 centerWorld, float radiusWorld, float errorWorld)
{
    // LOD0 の誤差ゼロはカメラ面をまたいでもゼロ。0*inf の NaN により切り口を失わせない。
    if (errorWorld <= 0.0 || lodScale <= 0.0)
    {
        return 0.0;
    }
    const float infinity = asfloat(0x7F800000u);
    const float3 offset = centerWorld - cameraPos;
    const float forwardLength2 = dot(cameraForward, cameraForward);
    if (!all(isfinite(offset)) || !isfinite(forwardLength2) || forwardLength2 <= 0.0 ||
        !isfinite(radiusWorld) || radiusWorld < 0.0 || !isfinite(errorWorld) || !isfinite(lodScale))
    {
        return infinity;
    }
    const float3 forward = cameraForward * rsqrt(forwardLength2);
    // 球内の最大 infinity-norm は max(abs(offset))+radius。包含する親ではこれも小さくならないため、
    // この量に比例した半径の余裕を加えても親子の包含を保てる。dot/正規化の丸めを近接球の深度差で増幅しない。
    const float roundingMargin = 1.0 / 262144.0;
    const float distanceScale = max(max(abs(offset.x), abs(offset.y)), abs(offset.z)) + radiusWorld;
    if (!isfinite(distanceScale) || distanceScale <= 0.0)
    {
        return infinity;
    }
    const float paddedRadius = radiusWorld + distanceScale * roundingMargin;
    const float worldDepth = dot(offset, forward);
    // 引き算は正規化前に行う。別々に割った深度と半径の差は、カメラ面に接する球で桁落ちを増幅する。
    const float worldMinDepth = worldDepth - paddedRadius;
    if (worldMinDepth <= 0.0)
    {
        return infinity;
    }
    // 距離の二乗の overflow を避け、接線角を無次元の量で計算する。
    const float3 center = offset / distanceScale;
    const float radius = paddedRadius / distanceScale;
    const float depth = worldDepth / distanceScale;
    const float minDepth = worldMinDepth / distanceScale;
    const float lateral = length(center - depth * forward);
    const float depthProduct = minDepth * (depth + radius);
    const float tangentLength = sqrt(depthProduct + lateral * lateral);
    const float secMax = (depth * tangentLength + lateral * radius) / depthProduct;
    // 残る積和/平方根の丸め用の相対余裕。LOD 閾値の意味を変える角度近似ではない。
    const float result = ((errorWorld / distanceScale) * lodScale) * (secMax / minDepth) * (1.0 + roundingMargin);
    return isfinite(result) ? result : infinity;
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

// occlusionMinHzbTexels の最上位 bit: 画面にかかる部分だけで判定する(FinishHzbProbeSetup。値の下位 31 bit が粗さの閾値)。
public static const uint kHzbProbeClampToScreen = 0x80000000u;
// 次の bit: 透視の球の画面の矩形を、球を包む立方体の 8 隅ではなく球の接線から厳密に求める(ComputeHzbProbe。r.VisBuffer.Occlusion.ExactSphere)。
public static const uint kHzbProbeExactSphere = 0x40000000u;
// bit 24..29: 判定で読むテクセルの 1 辺の上限(r.VisBuffer.Occlusion.ProbeTexels。MeshletCookQuality.md §31)。0 = 従来
// (矩形が 1 テクセルに収まる mip。1 段細かい mip で 4 テクセル以内に収まればそちら)。1〜63 = 1 辺がこの数以内に収まる限り細かい mip へ下げる。
public static const uint kHzbProbeSpanShift = 24u;
public static const uint kHzbProbeSpanMask = 0x3F000000u;
// 粗さの閾値(下位 bit)以外の bit 全部。
public static const uint kHzbProbeFlagBits = kHzbProbeClampToScreen | kHzbProbeExactSphere | kHzbProbeSpanMask;

// 画面の中の矩形(UV)から mip とテクセル範囲を決める(FinishHzbProbeSetup の後半)。span = 1 辺のテクセル数の上限(0 = 従来)。
void FinishHzbProbeRect(inout HzbProbeSetup s, float2 uvMin, float2 uvMax,
    uint hzbWidth, uint hzbHeight, uint hzbMipCount, uint occlusionMinHzbTexels, uint span)
{
    // 矩形が 2x2 に収まる mip を選ぶ。
    const float2 sizePixels = (uvMax - uvMin) * float2(hzbWidth, hzbHeight);
    uint mip = (uint)ceil(log2(max(max(sizePixels.x, sizePixels.y), 1.0)));
    mip = min(mip, hzbMipCount - 1);

    if (span == 0)
    {
        // 4x4 refinement: 1段細かい mip でも矩形が 4 テクセル以内なら下げる(判定精度↑)。
        if (mip > 0)
        {
            const uint mipFiner = mip - 1;
            const uint2 finerSize = uint2(max(hzbWidth >> mipFiner, 1u), max(hzbHeight >> mipFiner, 1u));
            const int2 f0 = int2(uvMin * finerSize);
            const int2 f1 = int2(uvMax * finerSize);
            if (f1.x - f0.x < 4 && f1.y - f0.y < 4) { mip = mipFiner; }
        }
    }
    else
    {
        // 1 辺のテクセル数が span 以内に収まる限り細かい mip へ(読むテクセルは最大 span × span)。
        [loop]
        while (mip > 0)
        {
            const uint mipFiner = mip - 1;
            const uint2 finerSize = uint2(max(hzbWidth >> mipFiner, 1u), max(hzbHeight >> mipFiner, 1u));
            const int2 f0 = int2(uvMin * finerSize);
            const int2 f1 = int2(uvMax * finerSize);
            if (f1.x - f0.x >= int(span) || f1.y - f0.y >= int(span)) { break; }
            mip = mipFiner;
        }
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

// 画面 AABB(ndc)→ UV 変換・画面外判定・mip 選択+4x4 refinement・粗 mip 保守化・texel 範囲の
// **共通尾部**(reverse-Z 透視版と ortho 標準 Z 版で完全に同一)。s.nearestDepth は呼び出し側が設定済み。
void FinishHzbProbeSetup(inout HzbProbeSetup s, float2 ndcMin, float2 ndcMax,
    uint hzbWidth, uint hzbHeight, uint hzbMipCount, uint occlusionMinHzbTexels)
{
    const float2 uvMin = float2(ndcMin.x, -ndcMax.y) * 0.5 + 0.5; // NDC[-1,1]→UV[0,1](Y 反転)
    const float2 uvMax = float2(ndcMax.x, -ndcMin.y) * 0.5 + 0.5;
    s.uvMin = uvMin;
    s.uvMax = uvMax;

    // occlusionMinHzbTexels の最上位 bit = 画面にかかる部分だけを判定する(kHzbProbeClampToScreen。r.VisBuffer.Occlusion.ClampToScreen。
    // MeshletCookQuality.md §28)。二相のときだけ立てる: 相1 で画面の外の部分が今フレームに見えていても、相1 で落ちた物は相2 が
    // 今フレームの Hi-Z(画面の外 = 視錐台の外)で判定し直すので消えない。
    const bool clampToScreen = (occlusionMinHzbTexels & kHzbProbeClampToScreen) != 0;
    const uint minTexels = occlusionMinHzbTexels & ~kHzbProbeFlagBits;
    const uint span = (occlusionMinHzbTexels & kHzbProbeSpanMask) >> kHzbProbeSpanShift;
    if (clampToScreen)
    {
        // 全部が画面の外 = 判定しない(保守的に可視)。一部でもかかれば、画面の中の部分の矩形で判定する。
        if (uvMax.x <= 0.0 || uvMax.y <= 0.0 || uvMin.x >= 1.0 || uvMin.y >= 1.0) { s.reason = 4; return; }
        s.uvMin = saturate(uvMin);
        s.uvMax = saturate(uvMax);
        FinishHzbProbeRect(s, s.uvMin, s.uvMax, hzbWidth, hzbHeight, hzbMipCount, minTexels, span);
        return;
    }
    // 画面外/部分外は保守的に可視(前フレーム Hi-Z にデータが無い領域では隠蔽を断定できない)。
    if (uvMin.x < 0.0 || uvMin.y < 0.0 || uvMax.x > 1.0 || uvMax.y > 1.0) { s.reason = 4; return; }
    FinishHzbProbeRect(s, uvMin, uvMax, hzbWidth, hzbHeight, hzbMipCount, minTexels, span);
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

// 透視の球の NDC の矩形(厳密)。clip.x / clip.w の球の上の極値 t は、(X − tW)·(c,1) = r |X₃ − tW₃| の 2 つの根
// (X / W = 行列の x / w 行、X₃ / W₃ = その 3×3 の部分)。行は基底ベクトルとの mul で取る(行/列の並びに依存しない)。
// 桁落ちを避けるため、中心の投影 x₀ = a / b からのずれ s = t − x₀ で解く(a = clip.x、b = clip.w、ρ = r / b、q = X₃ − x₀ W₃):
//   s² (1 − ρ²|W₃|²) + 2 s ρ² (q·W₃) − ρ² |q|² = 0 → s = ρ (−ρ (q·W₃) ± √(ρ² (q·W₃)² + (1 − ρ²|W₃|²) |q|²)) ÷ (1 − ρ²|W₃|²)。
// 判別式は非負の項の和(引き算が無い)なので、遠くの小さな球でも根が潰れない。球が w > 0 の側に収まらない(1 − ρ²|W₃|² <= 0)なら
// false(呼び出し側は 8 隅の矩形へ戻る)。根は相対 1e-3 と絶対 1e-6 × (1 + |x₀|) だけ外へ広げる(丸めの余裕)。
bool SphereNdcBounds(float4x4 viewProj, float4 clipCenter, float radius, out float2 ndcMin, out float2 ndcMax)
{
    ndcMin = float2(0.0, 0.0);
    ndcMax = float2(0.0, 0.0);
    const float4 c0 = mul(viewProj, float4(1.0, 0.0, 0.0, 0.0));
    const float4 c1 = mul(viewProj, float4(0.0, 1.0, 0.0, 0.0));
    const float4 c2 = mul(viewProj, float4(0.0, 0.0, 1.0, 0.0));
    const float3 w = float3(c0.w, c1.w, c2.w);
    const float b = clipCenter.w;
    if (b <= 0.0) { return false; }
    const float rho = radius / b;
    const float denom = 1.0 - rho * rho * dot(w, w);
    if (denom <= 1e-4) { return false; }
    [unroll]
    for (int k = 0; k < 2; ++k)
    {
        const float x0 = clipCenter[k] / b;
        const float3 q = float3(c0[k], c1[k], c2[k]) - x0 * w;
        const float qw = dot(q, w);
        const float root = sqrt(rho * rho * qw * qw + denom * dot(q, q));
        const float sMin = rho * (-rho * qw - root) / denom;
        const float sMax = rho * (-rho * qw + root) / denom;
        const float pad = 1e-6 * (1.0 + abs(x0));
        ndcMin[k] = x0 + sMin - (1e-3 * abs(sMin) + pad);
        ndcMax[k] = x0 + sMax + (1e-3 * abs(sMax) + pad);
    }
    return true;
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

    float2 ndcMin = float2(1e30, 1e30);
    float2 ndcMax = float2(-1e30, -1e30);
    if ((occlusionMinHzbTexels & kHzbProbeExactSphere) != 0 && SphereNdcBounds(prevViewProj, clipCenter, radiusWorld, ndcMin, ndcMax))
    {
        FinishHzbProbeSetup(s, ndcMin, ndcMax, hzbWidth, hzbHeight, hzbMipCount, occlusionMinHzbTexels);
        return s;
    }
    // 画面 AABB: 球の 8 隅を投影(mul のみ = 行/列アクセスに依存しない = グレージング角の過剰カリング回避)。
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

// **投影した点の集合(クラスタの頂点)の矩形**で判定する(透視 reverse-Z。r.VisBuffer.Occlusion.VertexRefine。MeshletCookQuality.md §31)。
// 三角形の画素(画素中心が三角形の中)は頂点の画面の矩形の中にあり、reverse-Z の深度 z/w は画面の上で三角形ごとに 1 次なので
// 三角形の中の深度の最大(最も近い)は頂点の最大。どちらも球の矩形・球の最近点より狭い(球は頂点を包む)。
// w <= 0 の点が 1 つでもあれば矩形が作れない = valid = false(呼び出し側は判定しない = 可視)。
public struct ProjectedPointBounds
{
    public float2 ndcMin;
    public float2 ndcMax;
    public float nearestDepth; // reverse-Z の最大値(最も近い)
    public bool valid;
};

public ProjectedPointBounds MakeProjectedPointBounds()
{
    ProjectedPointBounds b;
    b.ndcMin = float2(1e30, 1e30);
    b.ndcMax = float2(-1e30, -1e30);
    b.nearestDepth = 0.0;
    b.valid = true;
    return b;
}

public void AccumulateProjectedPoint(inout ProjectedPointBounds b, float4 clip)
{
    if (clip.w <= 1e-6)
    {
        b.valid = false;
        return;
    }
    const float2 ndc = clip.xy / clip.w;
    b.ndcMin = min(b.ndcMin, ndc);
    b.ndcMax = max(b.ndcMax, ndc);
    b.nearestDepth = max(b.nearestDepth, clip.z / clip.w);
}

// 点の矩形の HZB の判定の準備(尾部は球と同じ FinishHzbProbeSetup = ClampToScreen・ProbeTexels・粗さの閾値の bit が同じに効く)。
// 矩形は Hi-Z の 1 テクセル + 丸めの分だけ外へ(ジッタ。下)、最近点の深度は相対 2^-10 だけ手前へ広げる(ラスタの頂点の丸め・深度の補間の丸めで、
// 自分自身が書いた深度より奥と判定しないため。平らな面を正面から見ると全画素の深度が頂点の深度に等しい)。
public HzbProbeSetup ComputeHzbProbeFromPointBounds(ProjectedPointBounds b, uint occlusionEnabled,
    uint hzbWidth, uint hzbHeight, uint hzbMipCount, uint occlusionMinHzbTexels)
{
    HzbProbeSetup s = MakeEmptyHzbProbeSetup();
    if (occlusionEnabled == 0) { s.reason = 1; return s; }
    if (!b.valid) { s.reason = 3; return s; }
    s.nearestDepth = b.nearestDepth * (1.0 + 1.0 / 1024.0);
    // 矩形は Hi-Z の mip 0 の 1 テクセル(NDC で 2 / 幅。1080p では 1.9 × 1.05 画素)だけ外へ広げる: Hi-Z の元の深度は TAA の
    // ジッタ付きの行列でラスタしているが、判定はジッタなしの行列で投影する(ずれは 0.5 画素以内)。ほかに丸めの余裕(相対 1e-3 + 1e-6)。
    const float2 pad = 1e-3 * (b.ndcMax - b.ndcMin) + 1e-6 + 2.0 / float2(max(hzbWidth, 1u), max(hzbHeight, 1u));
    FinishHzbProbeSetup(s, b.ndcMin - pad, b.ndcMax + pad, hzbWidth, hzbHeight, hzbMipCount, occlusionMinHzbTexels);
    return s;
}

// ---- クラスタの遮蔽の箱(r.VisBuffer.Occlusion.ClusterBox。Docs/Design/RenderPipeline.md §2-1-h・MeshletCookQuality.md §32)----
// cook の MeshletOcclusionBox(8 B)= 描画の球 (c, r) の外接立方体を各軸 255 等分した格子へ外向きに丸めた u8 × 6。
// packed.x = minX | minY << 8 | minZ << 16 | maxX << 24、packed.y = maxY | maxZ << 8。minX > maxX = 箱なし。
public struct ClusterBox
{
    public float3 lo; // ローカル空間(余裕込み)
    public float3 hi;
    public bool valid;
};

// 復号(cook の DecodeMeshletOcclusionBox と同じ式)して外へ広げる: 演算の丸めの差(FMA の有無)の分 = r·2^-12 + max(|lo|, |hi|)·2^-18
// (後者 = 原点から遠いローカル座標で、8 隅の変換 c0·x + c1·y + c2·z + c3 が大きな項の打ち消しになるときの丸め。ラスタの頂点の変換も
// 同じ大きさの丸めを独立に受けるので、その数 ulp 分を局所の箱で先に覆う)、slackLocal = 風の変位の上界(ローカル。0 = 動かない)。
// lo / hi は中心・半幅へ変換しない(遠い座標の細い箱が丸めで縮むため)。
public ClusterBox DecodeClusterBox(float4 sphereLocal, uint2 packed, float slackLocal)
{
    ClusterBox box;
    const uint3 qMin = uint3(packed.x & 0xFFu, (packed.x >> 8) & 0xFFu, (packed.x >> 16) & 0xFFu);
    const uint3 qMax = uint3(packed.x >> 24, packed.y & 0xFFu, (packed.y >> 8) & 0xFFu);
    box.valid = qMin.x <= qMax.x;
    const float3 c = sphereLocal.xyz;
    const float r = sphereLocal.w;
    const float3 lo = c + r * (float3(qMin) * (2.0 / 255.0) - 1.0);
    const float3 hi = c + r * (float3(qMax) * (2.0 / 255.0) - 1.0);
    const float padBase = r * (1.0 / 4096.0) + slackLocal;
    const float3 pad = padBase + max(abs(lo), abs(hi)) * (1.0 / 262144.0);
    box.lo = lo - pad;
    box.hi = hi + pad;
    return box;
}

// 箱の 8 隅(lo / hi の成分の組)をアフィン変換(列 c0..c3。非一様スケール・せん断・鏡映を含んでよい)してから viewProj で投影した
// 矩形と最も近い深度。箱の中の点の投影は隅の投影の凸包に入り(w > 0 の側)、reverse-Z の z/w(正射影なら z)の最大は隅で取る。
// 隅のどれかが w <= 1e-6 なら valid = false(判定しない)。
public ProjectedPointBounds ProjectClusterBoxCorners(ClusterBox box, float3 c0, float3 c1, float3 c2, float3 c3, float4x4 viewProj)
{
    ProjectedPointBounds b = MakeProjectedPointBounds();
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const float3 p = float3((i & 1) != 0 ? box.hi.x : box.lo.x, (i & 2) != 0 ? box.hi.y : box.lo.y, (i & 4) != 0 ? box.hi.z : box.lo.z);
        AccumulateProjectedPoint(b, mul(viewProj, float4(c0 * p.x + c1 * p.y + c2 * p.z + c3, 1.0)));
    }
    return b;
}

// 箱の HZB の判定の準備(透視・正射影の reverse-Z の主ビュー)。尾部は点の矩形と同じ(余裕・ClampToScreen・ProbeTexels・粗さの閾値)。
// 箱なし(valid = false)は reason 1 と同じく判定しない(呼び出し側は球の結果のまま)。
public HzbProbeSetup ComputeHzbProbeFromClusterBox(ClusterBox box, float3 c0, float3 c1, float3 c2, float3 c3, float4x4 viewProj,
    uint occlusionEnabled, uint hzbWidth, uint hzbHeight, uint hzbMipCount, uint occlusionMinHzbTexels)
{
    if (!box.valid)
    {
        HzbProbeSetup s = MakeEmptyHzbProbeSetup();
        s.reason = 1;
        return s;
    }
    return ComputeHzbProbeFromPointBounds(ProjectClusterBoxCorners(box, c0, c1, c2, c3, viewProj), occlusionEnabled,
        hzbWidth, hzbHeight, hzbMipCount, occlusionMinHzbTexels);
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
