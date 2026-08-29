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
