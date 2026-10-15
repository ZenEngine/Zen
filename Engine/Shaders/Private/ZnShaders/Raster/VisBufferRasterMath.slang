// VisBuffer SW ラスタの **純粋幾何関数**(リソース/groupshared 非依存)。
// シェーダ本体(VisBufferSwRaster.slang)から分離した理由 = **CPU 単体テスト可能にするため**:
// Slang CPU ターゲット(host-callable)で RendererTests から直接実行し、near クリップ・固定小数点スナップ・
// top-left 規則の正しさを GPU を起こさず検証する(SW ラスタで踏んだ near またぎ穴/精度バグの回帰網)。
// **凍結契約**: 固定小数点 24.8 + top-left 規則で HW(DirectX ラスタライズ規則)と一致させる。
module "ZnShaders.Raster.VisBufferRasterMath";

// メッシュレット頂点の投影結果。fp = 24.8 固定小数点ピクセル座標(スナップ済み)、z = NDC 深度(reverse-Z)。
// **固定小数点+top-left 規則で HW(DirectX ラスタライズ規則)と一致させる**: float エッジ関数は隣接三角形の
// 共有エッジで数値非対称になり pinhole/二重ヒットが出る。
// 出典:
//  - Microsoft "Rasterization Rules"(D3D 仕様。top-left 規則・ピクセル中心サンプル・最小サブピクセル精度)
//  - [Pineda 1988] "A Parallel Algorithm for Polygon Rasterization"(エッジ関数ラスタの原典)
//  - [Giesen 2013] "Triangle rasterization in practice"(固定小数点スナップ+top-left バイアスの実装形)
//  - REAC 2025 Capcom スライド 32: SW ラスタは「DirectX ラスタライズ規則テストを満たす=HW と完全一致」が
//    必須で、より速いスキャンライン式をアーティファクト理由に不採用(本実装が規則準拠に倒す根拠)
public struct ProjectedVertex
{
    public int2 fp; // 24.8 固定小数点(256 サブピクセル = D3D の最小サブピクセル精度と同じ)
    public float z;
};

// ガードバンド(ピクセル)。固定小数点差分を int32・エッジ積を int64 に収める上限(HW の guard band 相当)。
// これを超える頂点はクランプされ、画面 4 枚分を超える巨大三角形のカバレッジが僅かに歪む(near クリップ済みの
// 実用ジオメトリでは実質発生しない。ハイブリッド運用では SW 対象は小クラスタのみ)。
public static const float kGuardBandPixels = 16384.0;

// 24.8 固定小数点エッジ関数(int64。オーバーフローなし: 差分 <= 2^23・積 <= 2^46)。
// 符号規約は従来の float EdgeArea と同一(前面 = 負)。
public int64_t EdgeFixed(int2 a, int2 b, int2 p)
{
    return (int64_t)(b.x - a.x) * (int64_t)(p.y - a.y) - (int64_t)(b.y - a.y) * (int64_t)(p.x - a.x);
}

// top-left 規則(前面 = 負面積の規約)。エッジ a→b の内側は EdgeFixed(a,b,p) < 0 の側:
//   top  = 水平(a.y==b.y)かつ左向き(b.x<a.x)= 内側が下(画面 Y 下向き)にある上辺
//   left = 下向き(b.y>a.y)= 内側が右にある左辺
// D3D 規則: top/left エッジ上のピクセル中心(e==0)は被覆に含め、right/bottom は除外する。
public bool IsTopLeftEdge(int2 a, int2 b)
{
    return (a.y == b.y && b.x < a.x) || (b.y > a.y);
}

// ---- スキャンライン版(r.VisBuffer.SwRaster.Scanline / r.Shadow.Meshlet.SwRaster.Scanline。Docs/Design/RenderPipeline.md §2-1-l) ----
// 包む矩形の全画素を辺関数で判定する代わりに、行ごとに 3 辺の不等式から x の区間を解いて区間の画素だけを書く
// (手法の出典: Karis 2021 "A Deep Dive into Nanite Virtualized Geometry" の SW ラスタのスキャンライン版)。
// 区間は割り算の見積もりを**同じ辺関数の整数の値で 1 段だけ補正**して求めるので、区間の画素の集合は矩形版の判定
// (EdgeFixed + top-left のバイアス)とちょうど同じ = 共有辺の画素はちょうど一方の三角形に入る(継ぎ目の扱いは矩形版と同じ規則で決まる)。
// 浮動小数の交点をそのまま使う形(Nanite・Kenzel ら 2018 "A High-Performance Software Graphics Pipeline Architecture for the GPU" 5 章は
// 共有辺で同じ演算列にそろえて交点を一致させる)は、ここでは補正が交点の丸めを消すので要らない。
// 区画の値は int32: 矩形の辺が kScanlineMaxSpanFp 未満なら、矩形の中の画素中心での辺関数は |Δ| < 2^14 の積の差 < 2^29 に収まる。
// それより大きい三角形(ハイブリッドの SW 担当ではまず無い)は矩形版で描く。
public static const int kScanlineMaxSpanFp = 16384; // 64 画素(24.8)

// EdgeFixed の int32 版(|b - a|・|p - a| が kScanlineMaxSpanFp 未満のときだけ。値は EdgeFixed と同じ)。
public int EdgeFixed32(int2 a, int2 b, int2 p)
{
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

// 三角形の 3 辺(e0 = v1→v2、e1 = v2→v0、e2 = v0→v1。矩形版と同じ番号)の、矩形の左上の画素中心からの辺関数と増分。
public struct ScanlineEdges
{
    public int3 rowStart; // 今の行の左端(bbMin.x)の画素中心での辺関数
    public int3 stepX;    // 右へ 1 画素の増分 = -(b.y - a.y)·256
    public int3 stepY;    // 下へ 1 画素の増分 = (b.x - a.x)·256
    public int3 bias;     // top-left 規則のバイアス(top / left の辺 = 0、他 = 1。条件は e + bias <= 0)
    public float3 invStepX; // 1 / stepX(区間の見積もりだけに使う。stepX = 0 の辺は使わない)
};

// 前面の向きにそろえた三角形(符号付き面積 < 0)から行の走査の準備をする。bbMin = 矩形版と同じ画素の矩形の左上。
public ScanlineEdges SetupScanlineEdges(ProjectedVertex v0, ProjectedVertex v1, ProjectedVertex v2, int2 bbMin)
{
    const int2 p = bbMin * 256 + 128;
    ScanlineEdges s;
    s.rowStart = int3(EdgeFixed32(v1.fp, v2.fp, p), EdgeFixed32(v2.fp, v0.fp, p), EdgeFixed32(v0.fp, v1.fp, p));
    s.stepX = int3(v1.fp.y - v2.fp.y, v2.fp.y - v0.fp.y, v0.fp.y - v1.fp.y) * 256;
    s.stepY = int3(v2.fp.x - v1.fp.x, v0.fp.x - v2.fp.x, v1.fp.x - v0.fp.x) * 256;
    s.bias = int3(IsTopLeftEdge(v1.fp, v2.fp) ? 0 : 1, IsTopLeftEdge(v2.fp, v0.fp) ? 0 : 1, IsTopLeftEdge(v0.fp, v1.fp) ? 0 : 1);
    s.invStepX = float3(1.0, 1.0, 1.0) / float3(s.stepX);
    return s;
}

// 辺 1 本の区間の端: stepX·k <= c を満たす k の範囲を [0, width - 1] の中で返す(x = bbMin.x + k)。
// 見積もり c / stepX の誤差は |k| <= 64 の範囲で 2^-15 未満(c は float への変換、1/stepX は除算で各々相対 2^-23 程度)=
// floor / ceil が外れても高々 1 なので、整数の積で 1 段だけ補正すれば正確な値になる(範囲の外の値は端へ寄せてから補正する)。
// stepX > 0: 条件を満たす最大の k(無ければ -1)。
public int ScanlineEdgeUpper(int c, int stepX, float invStepX, int width)
{
    int k = int(clamp(floor(float(c) * invStepX), -1.0, float(width - 1)));
    if (k >= 0 && stepX * k > c)
    {
        k -= 1; // 見積もりが 1 大きい
    }
    else if (k < width - 1 && stepX * (k + 1) <= c)
    {
        k += 1; // 見積もりが 1 小さい
    }
    return k;
}

// stepX < 0: 条件を満たす最小の k(無ければ width)。
public int ScanlineEdgeLower(int c, int stepX, float invStepX, int width)
{
    int k = int(clamp(ceil(float(c) * invStepX), 0.0, float(width)));
    if (k > 0 && stepX * (k - 1) <= c)
    {
        k -= 1; // 見積もりが 1 大きい
    }
    else if (k < width && stepX * k > c)
    {
        k += 1; // 見積もりが 1 小さい
    }
    return k;
}

// 今の行(s.rowStart)の被覆の区間 [lo, hi](bbMin.x からのずれ。lo > hi は空)。width = 矩形の幅(画素)。
// 区間の画素 = 矩形版で「3 辺とも e + bias <= 0」の画素(辺関数は x に 1 次なので、各辺の条件は半直線 = 3 本の共通部分は区間)。
public int2 ScanlineRowSpan(ScanlineEdges s, int width)
{
    int lo = 0;
    int hi = width - 1;
    [unroll]
    for (uint i = 0; i < 3; ++i)
    {
        const int c = -(s.rowStart[i] + s.bias[i]);
        const int stepX = s.stepX[i];
        if (stepX > 0)
        {
            hi = min(hi, ScanlineEdgeUpper(c, stepX, s.invStepX[i], width));
        }
        else if (stepX < 0)
        {
            lo = max(lo, ScanlineEdgeLower(c, stepX, s.invStepX[i], width));
        }
        else if (c < 0)
        {
            hi = -1; // 水平な辺の外側の行
        }
    }
    return int2(lo, hi);
}

// clip 空間頂点を透視除算 → ガードバンドへクランプ → 24.8 固定小数点へスナップ。
// near クリップ後は w>=near>0 が保証されるので除算は安全。丸めは **round() = round-to-nearest-even**
// (D3D 仕様の HW ラスタ固定小数点変換と同一。GDC2026 Anvil 実測: floor(+0.5)→round() 化で SW/HW
// ピクセル差 10→2・性能同等。GPU DXIL の round() が nearest-even であることは
// RhiTest.ComputeRoundIsNearestEven で実機確定済み)。
// 注意: Slang CPU JIT(slang-llvm)の round() は away-from-zero で GPU と .5 ちょうどのタイだけ挙動が
// 割れる(RoundIsAwayFromZeroOnCpuJitKnownDivergence 参照)。CPU 単体テストでタイちょうどの入力を
// ビット厳密で主張しないこと。出荷経路は GPU のみなので実行時は常に nearest-even。
public ProjectedVertex ProjectClip(float4 clip, float2 screenSize)
{
    const float3 ndc = clip.xyz / clip.w;
    float2 screen = float2((ndc.x * 0.5 + 0.5) * screenSize.x, (-ndc.y * 0.5 + 0.5) * screenSize.y);
    screen = clamp(screen, float2(-kGuardBandPixels, -kGuardBandPixels), screenSize + kGuardBandPixels);

    ProjectedVertex pv;
    pv.fp = int2(round(screen * 256.0));
    pv.z = ndc.z; // reverse-Z 深度(screen 空間で線形 = 透視補正不要)
    return pv;
}

// 三角形を **near 平面**で Sutherland-Hodgman クリップ(1平面)。可視側 = `d = w - z >= 0`
// (D3D reverse-Z: near で z_ndc=1 ⇔ z_clip=w_clip。手前 = z_ndc>1 = d<0 を除去)。**near 距離は
// 射影行列に埋まっているので clip 値だけで判定でき、near 定数の受け渡し不要**。カメラ背後(w<0)も
// この同次判定で正しく落ちる。出力は最大4頂点(= 扇で最大2三角形)。戻り値 = 頂点数(0/3/4)。
public int ClipTriangleNear(float4 v0, float4 v1, float4 v2, out float4 poly[4])
{
    poly[0] = float4(0, 0, 0, 0);
    poly[1] = poly[0];
    poly[2] = poly[0];
    poly[3] = poly[0];
    float4 src[3] = { v0, v1, v2 };
    int count = 0;
    [unroll]
    for (int i = 0; i < 3; ++i)
    {
        const int j = (i + 1) % 3;
        const float di = src[i].w - src[i].z;
        const float dj = src[j].w - src[j].z;
        if (di >= 0.0)
        {
            poly[count] = src[i];
            ++count;
        }
        if ((di >= 0.0) != (dj >= 0.0)) // 辺が near 平面をまたぐ = 交点を挿入
        {
            // 交点は辺の向きに依存しない正準順(可視側→不可視側)で計算する。隣接三角形は同じ辺を
            // 逆向きに歩くため、向きなりに lerp すると浮動小数の丸めが辺ごとに違い、24.8 スナップ後に
            // 別サブピクセルへ落ちて共有辺に針穴が開く(水密契約の破れ)。
            const bool iInside = di >= 0.0;
            const float4 a = iInside ? src[i] : src[j];
            const float4 b = iInside ? src[j] : src[i];
            const float da = iInside ? di : dj;
            const float db = iInside ? dj : di;
            poly[count] = lerp(a, b, da / (da - db));
            ++count;
        }
    }
    return count; // 0(全部手前)/ 3(切れなし or 三角のまま)/ 4(四角形 = 2三角形)
}
