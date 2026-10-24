// Deferred ライティングの共有ヘルパ(ブルートフォースの DeferredLighting.slang と
// クラスタ版 ClusteredLighting.slang が共有する)。グローバル(b2/b1)へは依存しない純関数のみ。
module "ZnShaders.Shading.DeferredCommon";
import ZnShaders.Shading.Brdf;
import ZnShaders.Core.Normal; // OctEncode(プローブ深度モーメントの方向→テクセル)
import ZnShaders.Core.Sh;     // ShBasis(SH9 基底の正典=書き側 ProbeBake/SkyLightCapture と同一順)

// C++ ZnRenderer/GpuLight.h と一致(Directional 32B / Point 48B / Spot 64B)。
public struct GpuDirectionalLight
{
    public float3 color;
    public float intensity;
    public float3 direction; // 進行方向
    public float angularRadius; // 光源円盤の角半径(rad。0 = 点方向。実太陽 ≈ 0.00465)
};

public struct GpuPointLight
{
    public float3 color;
    public float intensity;
    public float3 position;
    public float radius;       // 減衰半径
    public float sourceRadius; // 発光体の半径(0 = 点光源)
};

public GpuDirectionalLight LoadDirectionalLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 32;
    GpuDirectionalLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.direction = asfloat(buffer.Load3(base + 16));
    l.angularRadius = asfloat(buffer.Load(base + 28));
    return l;
}

public GpuPointLight LoadPointLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 48;
    GpuPointLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.position = asfloat(buffer.Load3(base + 16));
    l.radius = asfloat(buffer.Load(base + 28));
    l.sourceRadius = asfloat(buffer.Load(base + 32));
    return l;
}

// ポイント/スポットライトの距離減衰。intensity は candela(光度)前提なので物理的な逆二乗 1/d² を返す。
// radius は影響範囲のソフトカットオフ(= カリング距離)で、Karis/Frostbite 型の窓関数 (1-(d/r)^4)^2 を掛けて
// 端で滑らかに 0 へ落とす。d→0 の特異点は eps でクランプ。返り値 × intensity[cd] = 照度[lux]。
public float PointAttenuation(float dist, float radius)
{
    const float invSquare = 1.0 / max(dist * dist, 1e-4);
    const float window = saturate(1.0 - pow(dist / max(radius, 1e-4), 4.0));
    return invSquare * window * window;
}

// C++ ZnRenderer/GpuLight.h の GpuSpotLight と一致(64B)。
public struct GpuSpotLight
{
    public float3 color;
    public float intensity;
    public float3 position;
    public float radius;
    public float3 direction; // 円錐の進行方向
    public float cosInner;
    public float cosOuter;
    public float sourceRadius; // 発光体の半径(0 = 点光源)
};

public GpuSpotLight LoadSpotLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 64;
    GpuSpotLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.position = asfloat(buffer.Load3(base + 16));
    l.radius = asfloat(buffer.Load(base + 28));
    l.direction = asfloat(buffer.Load3(base + 32));
    l.cosInner = asfloat(buffer.Load(base + 44));
    l.cosOuter = asfloat(buffer.Load(base + 48));
    l.sourceRadius = asfloat(buffer.Load(base + 52));
    return l;
}

// 円錐の減衰係数(1=内角内, 0=外角外, 縁は smooth)。lightDir は面→光源の正規化方向、
// spotDir は円錐の進行方向。光源→面(=-lightDir)と spotDir の角度で判定する。
public float SpotConeAttenuation(float3 spotDir, float3 lightDir, float cosInner, float cosOuter)
{
    const float cd = dot(normalize(spotDir), -lightDir);
    return smoothstep(cosOuter, cosInner, cd);
}

// 直接光の BRDF 評価(GGX スペキュラ + Lambert ディフューズ)。l は光源へ向かう正規化方向。
// 返り値に光源の放射輝度(color × intensity × 減衰)を掛けて加算する。
public float3 EvaluateDirectBrdf(float3 n, float3 v, float3 l, float nDotV, float3 diffuseColor, float3 f0, float alpha)
{
    float3 diffuse;
    float3 specular;
    EvaluateDirectBrdfSplit(n, v, l, nDotV, diffuseColor, f0, alpha, diffuse, specular);
    return diffuse + specular;
}

// 同上を拡散/鏡面へ分けて返す(両方 nDotL 乗算済み)。サブサーフェス(肌)は拡散だけを別バッファへ
// 分離してスクリーンスペースでぼかすため、合算前の値が要る。
public void EvaluateDirectBrdfSplit(float3 n, float3 v, float3 l, float nDotV, float3 diffuseColor, float3 f0, float alpha,
    out float3 outDiffuse, out float3 outSpecular)
{
    EvaluateDirectBrdfSplitArea(n, v, l, l, 0.0, nDotV, diffuseColor, f0, alpha, outDiffuse, outSpecular);
}

/**
* 球面積光源の鏡面用の代表点。
*
* 参考:
*  - B. Karis, "Real Shading in Unreal Engine 4", SIGGRAPH 2013 Course notes(representative point とエネルギー正規化)
*    https://cdn2.unrealengine.com/Resources/files/2013SiggraphPresentationsNotes-26915738.pdf
*  - G. de Carpentier, K. Ishiyama, "Decima Engine: Advances in Lighting and AA", SIGGRAPH 2017 Advances in Real-Time Rendering
*    (球面上で N·H を最大化する点を、Karis 点を初期値に Newton 1 反復で解く)
*    https://www.guerrilla-games.com/read/decima-engine-advances-in-lighting-and-aa
*
* GGX のピークは H = N(N·H が最大)なので、選ぶべき代表点は「反射ベクトルに最も近い点」(Karis)ではなく
* 「N·H を最大にする球面上の点」。両者は鏡面に近い面では一致するが、粗い面・斜め視線でずれてハイライトの
* 位置と形が狂う。ここでは光源円錐(半角 α: sin α = r/d)の縁を φ で 1 パラメータ化し、
*   f(φ) = N·H(φ) = (n·v + n·l(φ)) / sqrt(2 + 2 v·l(φ))
* の停留条件 g(φ) = (n·l)'(2 + 2 v·l) − (n·v + n·l)(v·l)' = 0 を、φ0 = Karis 点 から Newton 1 反復で解く
* (基底 T を Karis 点の接線成分に取るので φ0 = 0)。反射ベクトルが円錐の内側なら H = N が取れるので反射ベクトルそのもの。
*
*  toLight = 面→光源中心(非正規化)、dist = その長さ、sourceRadius = 発光体半径(0 = 点光源: 中心方向をそのまま返す)。
* 返り値 = 鏡面評価に使う正規化ライト方向。outWiden = エネルギー正規化に使う sin α / 2(0 = 点光源)。
*/
public float3 SphereLightSpecularDir(float3 n, float3 v, float3 toLight, float dist, float sourceRadius, out float outWiden)
{
    outWiden = 0.0;
    const float3 lc = toLight / max(dist, 1e-4); // 光源中心方向
    if (sourceRadius <= 0.0)
    {
        return lc;
    }
    const float sinAlpha = saturate(sourceRadius / max(dist, 1e-4));
    const float cosAlpha = sqrt(saturate(1.0 - sinAlpha * sinAlpha));
    outWiden = 0.5 * sinAlpha;

    // 反射ベクトルが光源円錐の内側 = H = N を実現できる(N·H = 1)。
    const float3 r = reflect(-v, n);
    if (dot(r, lc) >= cosAlpha)
    {
        return r;
    }

    // Karis の初期値: 反射**レイ**に最も近い球面上の点。t を 0 で下限クランプする(レイであって直線ではない:
    // 反射方向の反対側に球があるとき、直線の最近点は面の裏側の -r 方向になり、N·H 最大化の初期値として
    // 最悪になる。クランプすると「面から見て最も近い球面点」= 中心方向の手前側になり、Newton が正しい山へ登る)。
    // CPU 参照(20000 ケース × 円錐縁 720 分割の総当たり)で、クランプ無しは 30% のケースで N·H が 0.01 以上不足、
    // クランプ + Newton 1 反復で不足 p99 = 0.003(r ≤ 0.25d)/ 0.012(r ≤ 0.9d)。
    const float3 centerToRay = max(dot(toLight, r), 0.0) * r - toLight;
    const float3 karis = normalize(toLight + centerToRay * saturate(sourceRadius / max(length(centerToRay), 1e-4)));

    // 円錐の縁 l(φ) = cosα·lc + sinα·(cosφ·T + sinφ·B)。T = Karis 点の接線成分(φ0 = 0)。
    float3 tangent = karis - dot(karis, lc) * lc;
    const float tangentLen = length(tangent);
    if (tangentLen < 1e-4)
    {
        return karis; // 反射レイが中心軸上(縁のどこでも同値)。
    }
    tangent /= tangentLen;
    const float3 bitangent = cross(lc, tangent);

    const float nv = dot(n, v);
    const float nLc = dot(n, lc);
    const float vLc = dot(v, lc);
    const float nT = dot(n, tangent);
    const float nB = dot(n, bitangent);
    const float vT = dot(v, tangent);
    const float vB = dot(v, bitangent);

    // φ = 0 での各量(cos0 = 1, sin0 = 0)。
    const float nl = cosAlpha * nLc + sinAlpha * nT;   // n·l
    const float vl = cosAlpha * vLc + sinAlpha * vT;   // v·l
    const float nl1 = sinAlpha * nB;                   // d(n·l)/dφ
    const float vl1 = sinAlpha * vB;                   // d(v·l)/dφ
    const float nl2 = -sinAlpha * nT;                  // d²(n·l)/dφ²
    const float vl2 = -sinAlpha * vT;                  // d²(v·l)/dφ²
    const float a = nv + nl;
    const float b = 2.0 + 2.0 * vl;
    const float g = nl1 * b - a * vl1;
    const float g1 = nl2 * b + nl1 * vl1 - a * vl2;

    // Newton 1 反復(g' ≈ 0 = 停留点付近 or 退化: 初期値のまま)。ステップは ±1 rad に抑える(発散防止)。
    float phi = 0.0;
    if (abs(g1) > 1e-6)
    {
        phi = clamp(-g / g1, -1.0, 1.0);
    }
    const float3 refined = cosAlpha * lc + sinAlpha * (cos(phi) * tangent + sin(phi) * bitangent);

    // Newton が悪化させた場合(非凸・大ステップ)は初期値へ戻す。
    const float3 hKaris = normalize(v + karis);
    const float3 hRefined = normalize(v + refined);
    return dot(n, hRefined) >= dot(n, hKaris) ? refined : karis;
}

/**
* 平行光源(太陽)の円盤の鏡面代表方向。角半径 θ の光源円錐は「距離 1・半径 sin θ の球面光源」と同じ円錐なので
* SphereLightSpecularDir をそのまま使う(lightDir = 面→光源の正規化方向)。outWiden = sin θ / 2(エネルギー正規化用。
* θ = 0 は点方向 = lightDir と widen 0 を返す)。滑らかな面(水面 α ≈ 0.0025)では太陽の広がり ≈ 0.0023 が α と
* 同程度 = 点方向のままだとハイライトが実際の太陽より細く硬くなり、サブピクセルの光点がちらつく。
*/
public float3 DirectionalLightSpecularDir(float3 n, float3 v, float3 lightDir, float angularRadius, out float outWiden)
{
    return SphereLightSpecularDir(n, v, lightDir, 1.0, sin(clamp(angularRadius, 0.0, 1.5)), outWiden);
}

/**
* 球面積光源の GGX エネルギー正規化(Karis 2013)。代表点法はローブを動かすだけで積分エネルギーが増えるため、
* 分布を widen(alpha' = saturate(alpha + widen)、widen = sin α / 2 ≈ r/(2d))して (alpha / alpha')² で落とす。widen = 0 で 1(点光源)。
*/
public float SphereLightEnergy(float alpha, float widen)
{
    if (widen <= 0.0)
    {
        return 1.0;
    }
    const float alphaPrime = saturate(alpha + widen);
    const float ratio = alpha / max(alphaPrime, 1e-4);
    return ratio * ratio;
}

/**
* 面光源対応の分割評価: 拡散は光源中心方向 l(球の立体角は小さいので Lambert は中心で十分)、
* 鏡面は代表点方向 lSpec とエネルギー正規化(widen)。widen = 0 / lSpec = l で点光源と同じ。
*/
public void EvaluateDirectBrdfSplitArea(float3 n, float3 v, float3 l, float3 lSpec, float widen, float nDotV,
    float3 diffuseColor, float3 f0, float alpha, out float3 outDiffuse, out float3 outSpecular)
{
    outDiffuse = 0.0;
    outSpecular = 0.0;
    const float nDotL = saturate(dot(n, l));
    const float nDotLs = saturate(dot(n, lSpec));
    if (nDotL <= 0.0 && nDotLs <= 0.0)
    {
        return;
    }
    outDiffuse = diffuseColor * Diffuse() * nDotL;
    if (nDotLs <= 0.0)
    {
        return;
    }
    const float3 h = normalize(v + lSpec);
    const float nDotH = saturate(dot(n, h));
    const float lDotH = saturate(dot(lSpec, h));
    outSpecular = SpecularD(alpha, nDotH) * SpecularV(alpha, nDotV, nDotLs) * SpecularF(f0, lDotH) * nDotLs
        * SphereLightEnergy(alpha, widen);
}

// 放射照度 SH9 の評価(SkyLightCapture.slang の ShBasis と同一基底)。バッファ内の任意オフセット
// (プローブアトラス: probeIndex×144B)から読む。係数は cosine 畳み込みと 1/π を焼き込み済み。
public float3 EvaluateIrradianceShBuffer(ByteAddressBuffer sh, uint byteOffset, float3 n)
{
    float y[9];
    ShBasis(n, y);

    float3 irradiance = 0.0;
    for (uint i = 0; i < 9; ++i)
    {
        irradiance += asfloat(sh.Load4(byteOffset + i * 16).xyz) * y[i];
    }
    return max(irradiance, 0.0); // L2 近似のリンギングで負になり得る
}

// bufferIndex は wave 内で一様であること(定数バッファ由来)。
public float3 EvaluateIrradianceShAt(uint bufferIndex, uint byteOffset, float3 n)
{
    return EvaluateIrradianceShBuffer((DescriptorHandle<ByteAddressBuffer>)bufferIndex, byteOffset, n);
}

public float3 EvaluateIrradianceSh(uint bufferIndex, float3 n)
{
    return EvaluateIrradianceShAt(bufferIndex, 0, n);
}

// bufferIndex が画素ごとに変わりうる(バッファから読んだ index。例: クラスタの反射プローブ)とき。
public float3 EvaluateIrradianceShNonUniform(uint bufferIndex, float3 n)
{
    return EvaluateIrradianceShBuffer(nonuniform((DescriptorHandle<ByteAddressBuffer>)bufferIndex), 0, n);
}

/**
* 立体角平均の放射輝度(= (1/4π)∫L dω)。参加媒質の等方 in-scatter に使う入力。
*
* 係数は cosine 畳み込み(バンド 0 の畳み込み係数 = π)と 1/π を焼き込み済みなので、バンド 0 の
* 格納値は放射輝度 SH のバンド 0 係数そのもの。全球平均は c0 × Y0 で得られる。
* EvaluateIrradianceSh(方向) は入射角の余弦で重み付けした面向けの量なので、体積散乱には使えない
* (一様な半球の空で 2 倍の過小評価になり、空の角度分布によってずれ幅も変わる)。
*/
public float3 IsotropicRadianceShAt(uint bufferIndex, uint byteOffset)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer sh = handle;

    float y[9];
    ShBasis(float3(0.0, 1.0, 0.0), y); // y[0] = Y0(方向に依らない定数)
    return max(asfloat(sh.Load4(byteOffset).xyz) * y[0], 0.0);
}

public float3 IsotropicRadianceSh(uint bufferIndex)
{
    return IsotropicRadianceShAt(bufferIndex, 0);
}

/**
* 適応プローブボリューム(ブリック方式)の放射照度サンプル。
*
* データ契約(ProbeBakePass が生産。レコード 416B は ProbeBake.slang 冒頭のレイアウト表を参照):
*   - インデックス格子: セル寸 cellSizeWs(= 3 × 最小プローブ間隔)の一様格子。エントリ uint =
*     (brickIndex << 2) | level、0xFFFFFFFF = 無効。ジオメトリ密度に応じてレベルが変わる。
*   - ブリックメタ: float4{ originWs.xyz, probeSpacingWs } 配列。ブリック = 4×4×4 プローブで
*     ワールド範囲 3×spacing を覆う(レベル l の spacing = 最小間隔 × 3^l)。
*   - プローブプール: 416B/プローブ(SH9 + validity + skyVisibility + virtual offset + 深度モーメント)。
*     プローブ index = brickIndex×64 + x + 4*(y + 4*z)。SH9 の float4 の w はプローブの状態で、[3].w(+60)= 準備度。
*
* リーク対策: worldPos を法線方向へ normalBiasWs 押し出してからセル/ブリックを引き、各コーナーは
*   ① validity(1-裏面ヒット率。壁内プローブ≈0)
*   ② Chebyshev 可視性(深度モーメント: プローブ→シェード点方向の平均距離/分散と実距離を比較。
*      壁越しのプローブは平均距離より奥=遮蔽率が上がる。DDGI と同じ VSM 型テスト)
* で重み付けして正規化する。
* outWeight: 境界フェード×有効プローブ有無(0=採用不可。呼び出し側が空 SH へフォールバック)。
* outSkyVisibility: 空可視率(+148B)の加重平均(屋内≈0)。スペキュラ IBL(空キューブ)の遮蔽に使う。
*/
public float3 SampleProbeVolumeAdaptive(
    uint indexGridIndex, uint indexGridOffsetBytes,
    uint brickMetaIndex, uint brickMetaOffsetBytes,
    uint poolIndex,
    float3 gridOriginWs, float cellSizeWs, uint3 cellCounts,
    float3 worldPos, float3 n, float3 viewDir, float normalBiasWs,
    out float outWeight, out float outSkyVisibility)
{
    return SampleProbeVolumeCore(indexGridIndex, indexGridOffsetBytes, brickMetaIndex, brickMetaOffsetBytes, poolIndex,
        gridOriginWs, cellSizeWs, cellCounts, worldPos, n, viewDir, normalBiasWs, false, outWeight, outSkyVisibility);
}

/**
* 適応プローブボリュームの立体角平均の放射輝度(参加媒質の等方 in-scatter 用。IsotropicRadianceSh のボリューム版)。
* 面が無い点(froxel)を引くので、法線・視線のバイアスと裏面の重みは使わない。validity・Chebyshev・準備度・境界フェードは
* SampleProbeVolumeAdaptive と同じ。outWeight = 0 なら呼び出し側が空(IsotropicRadianceSh)へフォールバックする。
*/
public float3 SampleProbeVolumeIsotropic(
    uint indexGridIndex, uint indexGridOffsetBytes,
    uint brickMetaIndex, uint brickMetaOffsetBytes,
    uint poolIndex,
    float3 gridOriginWs, float cellSizeWs, uint3 cellCounts,
    float3 worldPos, out float outWeight)
{
    float skyVisibilityUnused;
    const float3 zero = float3(0.0, 0.0, 0.0);
    return SampleProbeVolumeCore(indexGridIndex, indexGridOffsetBytes, brickMetaIndex, brickMetaOffsetBytes, poolIndex,
        gridOriginWs, cellSizeWs, cellCounts, worldPos, zero, zero, 0.0, true, outWeight, skyVisibilityUnused);
}

// isotropic = true: 面の無い点。バイアスと裏面の重みを使わず、各プローブは放射照度ではなく立体角平均の放射輝度を返す。
float3 SampleProbeVolumeCore(
    uint indexGridIndex, uint indexGridOffsetBytes,
    uint brickMetaIndex, uint brickMetaOffsetBytes,
    uint poolIndex,
    float3 gridOriginWs, float cellSizeWs, uint3 cellCounts,
    float3 worldPos, float3 n, float3 viewDir, float normalBiasWs, bool isotropic,
    out float outWeight, out float outSkyVisibility)
{
    outWeight = 0.0;
    outSkyVisibility = 1.0;
    // シェード点バイアスは法線 2 : 視線 8(DDGI 標準)。法線だけだと掠め視線でバイアス点が面上に
    // 残り、Chebyshev の distNorm ≈ mean のノイズ境界でアクネ状の暗斑が出る。viewDir = 面→カメラ。
    const float3 biased = isotropic ? worldPos : worldPos + (n * 0.2 + viewDir * 0.8) * normalBiasWs;
    const float3 local = (biased - gridOriginWs) / cellSizeWs; // セル座標

    // 境界フェード: 格子端の半セルで 1→0(外は 0)。smoothstep = 両端で傾き 0(線形だと GI の効く範囲の縁で明るさの
    // 傾きが折れてマッハバンドが出る。RendererTests GiProbeVolumeSampling.VolumeEdgeFadeHasNoStepsReversalsOrKinks)。
    const float3 edge = min(local, float3(cellCounts) - local);
    const float boundsWeight = smoothstep(0.0, 1.0, min(edge.x, min(edge.y, edge.z)) / 0.5);
    if (boundsWeight <= 0.0)
    {
        return float3(0.0, 0.0, 0.0);
    }

    const int3 cell = clamp(int3(floor(local)), int3(0, 0, 0), int3(cellCounts) - 1);
    const uint cellIndex = uint(cell.x) + cellCounts.x * (uint(cell.y) + cellCounts.y * uint(cell.z));

    DescriptorHandle<ByteAddressBuffer> indexHandle = (DescriptorHandle<ByteAddressBuffer>)indexGridIndex;
    ByteAddressBuffer indexGrid = indexHandle;
    const uint entry = indexGrid.Load(indexGridOffsetBytes + cellIndex * 4);
    if (entry == 0xFFFFFFFF)
    {
        return float3(0.0, 0.0, 0.0);
    }
    const uint brickIndex = entry >> 2;

    DescriptorHandle<ByteAddressBuffer> metaHandle = (DescriptorHandle<ByteAddressBuffer>)brickMetaIndex;
    ByteAddressBuffer brickMeta = metaHandle;
    const float4 meta = asfloat(brickMeta.Load4(brickMetaOffsetBytes + brickIndex * 16));

    // ブリック内プローブ空間(0..3)でトライリニア。
    const float3 t = clamp((biased - meta.xyz) / meta.w, 0.0, 3.0);
    const uint3 base = uint3(min(floor(t), float3(2.0, 2.0, 2.0)));
    const float3 f = saturate(t - float3(base));

    DescriptorHandle<ByteAddressBuffer> poolHandle = (DescriptorHandle<ByteAddressBuffer>)poolIndex;
    ByteAddressBuffer pool = poolHandle;

    float3 irradiance = 0.0;
    float skyVisibility = 0.0;
    float totalWeight = 0.0;
    float geometricWeight = 0.0; // 準備度を掛ける前の重みの和(準備度の重みつき平均の分母)
    [unroll]
    for (uint corner = 0; corner < 8; ++corner)
    {
        const uint3 offset = uint3(corner & 1u, (corner >> 1) & 1u, (corner >> 2) & 1u);
        const uint3 coord = base + offset;
        const float3 w3 = lerp(1.0 - f, f, float3(offset));
        // トライリニアはゼロで切らず微小フロア(DDGI 同様)。境界の不連続と全滅時のゼロ割れ防止。
        // 掛けるのは下のソフトクラッシュの**後**(クラッシュは可視性の重みだけに掛ける)。
        const float trilinear = max(w3.x * w3.y * w3.z, 0.001);
        // w = 可視性の重み(validity × 裏面 × Chebyshev)。
        float w = 1.0;
        const uint probeIndex = brickIndex * 64 + coord.x + 4 * (coord.y + 4 * coord.z);
        const uint byteAddress = probeIndex * 416;
        const float validity = asfloat(pool.Load(byteAddress + 144));
        w *= smoothstep(0.25, 0.6, validity); // 壁内プローブ(裏面率高)を除外
        if (w <= 0.0)
        {
            continue;
        }

        // 面の裏側にあるプローブを減衰(DDGI のスムーズ裏面重み)。薄壁の反対側のプローブは
        // validity も Chebyshev も通り得るため、この方向項が薄物リークの主防壁になる。面の無い点(isotropic)には裏が無い。
        if (!isotropic)
        {
            const uint2 packedOffsetDir = pool.Load2(byteAddress + 152);
            const float3 probeOffsetDir = float3(
                f16tof32(packedOffsetDir.x & 0xFFFF), f16tof32(packedOffsetDir.x >> 16), f16tof32(packedOffsetDir.y & 0xFFFF));
            const float3 probePos = meta.xyz + float3(coord) * meta.w + probeOffsetDir;
            const float3 toProbe = probePos - worldPos;
            const float3 probeDir = toProbe / max(length(toProbe), 1.0e-6);
            const float wrap = (dot(probeDir, n) + 1.0) * 0.5;
            w *= wrap * wrap + 0.2;
        }

        // ---- Chebyshev 可視性(DDGI 型)。プローブの実ベイク位置(virtual offset 込み)から
        // シェード点への方向・距離を、ベイク済み深度モーメント(平均/平均²)と比較する。
        // 実距離が平均より奥 = プローブとシェード点の間に面がある = 壁越し → 重みを潰す。 ----
        {
            const uint2 packedOffset = pool.Load2(byteAddress + 152);
            const float3 probeOffset = float3(
                f16tof32(packedOffset.x & 0xFFFF), f16tof32(packedOffset.x >> 16), f16tof32(packedOffset.y & 0xFFFF));
            const float3 probeWorldPos = meta.xyz + float3(coord) * meta.w + probeOffset;
            const float3 toPoint = biased - probeWorldPos;
            const float dist = length(toPoint);
            if (dist > 1.0e-4)
            {
                const float distNorm = saturate(dist / (meta.w * 2.0)); // ベイク側と同じ正規化
                // OctEncode は既に [0,1] を返す(ベイク側 DepthTexelIndex と同一マッピング。要同時変更)。
                const float2 octUv = OctEncode(toPoint / dist);
                const uint2 texel = min(uint2(octUv * 8.0), uint2(7, 7));
                const uint packedMoments = pool.Load(byteAddress + 160 + (texel.x + texel.y * 8) * 4);
                const float mean = f16tof32(packedMoments & 0xFFFF);
                const float meanSq = f16tof32(packedMoments >> 16);
                if (distNorm > mean)
                {
                    const float variance = max(meanSq - mean * mean, 1.0e-4);
                    const float delta = distNorm - mean;
                    const float chebyshev = variance / (variance + delta * delta);
                    // ^3 でリークを締めつつ 0.05 でフロア(DDGI 同様)。完全ゼロにすると 8 隅全滅時に
                    // 分母 0 → 呼び出し側が空 SH へフォールバックし、遮蔽された屋内が逆に明るく漏れる。
                    w *= max(chebyshev * chebyshev * chebyshev, 0.05);
                }
            }
        }
        // ソフトクラッシュ(DDGI): 低い**可視性の重み**は 3 乗で押し潰すが、ゼロには切らない。トライリニアの重みはその後で掛ける
        // (先に掛けてからクラッシュすると、セルの中ほどで全隅の重みが閾値を下回り、比が 3 乗で広がって最寄りのプローブだけが
        // 効く = プローブ間隔ごとの段々(テラス)になる。RendererTests GiProbeVolumeSampling.BrickBoundariesAreContinuous)。
        w = max(w, 1.0e-6);
        const float crushThreshold = 0.2;
        if (w < crushThreshold)
        {
            w *= (w * w) / (crushThreshold * crushThreshold);
        }
        w *= trilinear;
        // 準備度(+60 = SH[3].w。0 = 未更新・ゼロ埋め、1 = 準備済み)は下限処理とソフトクラッシュの**後**、最後に掛ける
        // (前に掛けると、準備度 0 の隅が下限で復活する)。幾何の validity とは別の量 = 「まだ値が無い」と「壁の中」を分ける。
        geometricWeight += w;
        w *= saturate(asfloat(pool.Load(byteAddress + 60)));

        irradiance += w * (isotropic ? IsotropicRadianceShAt(poolIndex, byteAddress) : EvaluateIrradianceShAt(poolIndex, byteAddress, n));
        skyVisibility += w * asfloat(pool.Load(byteAddress + 148));
        totalWeight += w;
    }
    if (totalWeight <= 1.0e-4)
    {
        return float3(0.0, 0.0, 0.0); // 周囲 8 プローブ全滅(全部壁内など) → 呼び出し側フォールバック
    }
    // 重みつき平均の準備度を掛ける = 未準備の領域は呼び出し側のフォールバック(空 SH)から GI へ連続に移る。
    outWeight = boundsWeight * saturate(totalWeight / max(geometricWeight, 1.0e-20));
    outSkyVisibility = skyVisibility / totalWeight;
    return irradiance / totalWeight;
}
