// Deferred ライティングの共有ヘルパ(ブルートフォースの DeferredLighting.slang と
// クラスタ版 ClusteredLighting.slang が共有する)。グローバル(b2/b1)へは依存しない純関数のみ。
module "ZnShaders.Shading.DeferredCommon";
import ZnShaders.Shading.Brdf;
import ZnShaders.Core.Normal; // OctEncode(プローブ深度モーメントの方向→テクセル)
import ZnShaders.Core.Sh;     // ShBasis(SH9 基底の正典=書き側 ProbeBake/SkyLightCapture と同一順)

// C++ ZnRenderer/GpuLight.h と一致(各 32B)。
public struct GpuDirectionalLight
{
    public float3 color;
    public float intensity;
    public float3 direction; // 進行方向
};

public struct GpuPointLight
{
    public float3 color;
    public float intensity;
    public float3 position;
    public float radius; // 減衰半径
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
    return l;
}

public GpuPointLight LoadPointLight(uint bufferIndex, uint index)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer buffer = handle;
    const uint base = index * 32;
    GpuPointLight l;
    l.color = asfloat(buffer.Load3(base));
    l.intensity = asfloat(buffer.Load(base + 12));
    l.position = asfloat(buffer.Load3(base + 16));
    l.radius = asfloat(buffer.Load(base + 28));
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
    outDiffuse = 0.0;
    outSpecular = 0.0;
    const float nDotL = saturate(dot(n, l));
    if (nDotL <= 0.0)
    {
        return;
    }
    const float3 h = normalize(v + l);
    const float nDotH = saturate(dot(n, h));
    const float lDotH = saturate(dot(l, h));

    outSpecular = SpecularD(alpha, nDotH) * SpecularV(alpha, nDotV, nDotL) * SpecularF(f0, lDotH) * nDotL;
    outDiffuse = diffuseColor * Diffuse() * nDotL;
}

// 放射照度 SH9 の評価(SkyLightCapture.slang の ShBasis と同一基底)。バッファ内の任意オフセット
// (プローブアトラス: probeIndex×144B)から読む。係数は cosine 畳み込みと 1/π を焼き込み済み。
public float3 EvaluateIrradianceShAt(uint bufferIndex, uint byteOffset, float3 n)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)bufferIndex;
    ByteAddressBuffer sh = handle;

    float y[9];
    ShBasis(n, y);

    float3 irradiance = 0.0;
    for (uint i = 0; i < 9; ++i)
    {
        irradiance += asfloat(sh.Load4(byteOffset + i * 16).xyz) * y[i];
    }
    return max(irradiance, 0.0); // L2 近似のリンギングで負になり得る
}

public float3 EvaluateIrradianceSh(uint bufferIndex, float3 n)
{
    return EvaluateIrradianceShAt(bufferIndex, 0, n);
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
*     プローブ index = brickIndex×64 + x + 4*(y + 4*z)。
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
    outWeight = 0.0;
    outSkyVisibility = 1.0;
    // シェード点バイアスは法線 2 : 視線 8(DDGI 標準)。法線だけだと掠め視線でバイアス点が面上に
    // 残り、Chebyshev の distNorm ≈ mean のノイズ境界でアクネ状の暗斑が出る。viewDir = 面→カメラ。
    const float3 biased = worldPos + (n * 0.2 + viewDir * 0.8) * normalBiasWs;
    const float3 local = (biased - gridOriginWs) / cellSizeWs; // セル座標

    // 境界フェード: 格子端の半セルで 1→0(外は 0)。
    const float3 edge = min(local, float3(cellCounts) - local);
    const float boundsWeight = saturate(min(edge.x, min(edge.y, edge.z)) / 0.5);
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
    [unroll]
    for (uint corner = 0; corner < 8; ++corner)
    {
        const uint3 offset = uint3(corner & 1u, (corner >> 1) & 1u, (corner >> 2) & 1u);
        const uint3 coord = base + offset;
        const float3 w3 = lerp(1.0 - f, f, float3(offset));
        // トライリニアはゼロで切らず微小フロア(DDGI 同様)。境界の不連続と全滅時のゼロ割れ防止。
        float w = max(w3.x * w3.y * w3.z, 0.001);
        const uint probeIndex = brickIndex * 64 + coord.x + 4 * (coord.y + 4 * coord.z);
        const uint byteAddress = probeIndex * 416;
        const float validity = asfloat(pool.Load(byteAddress + 144));
        w *= smoothstep(0.25, 0.6, validity); // 壁内プローブ(裏面率高)を除外
        if (w <= 0.0)
        {
            continue;
        }

        // 面の裏側にあるプローブを減衰(DDGI のスムーズ裏面重み)。薄壁の反対側のプローブは
        // validity も Chebyshev も通り得るため、この方向項が薄物リークの主防壁になる。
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
        // ソフトクラッシュ(DDGI): 低重みは 3 乗で押し潰すが、ゼロには切らない。
        w = max(w, 1.0e-6);
        const float crushThreshold = 0.2;
        if (w < crushThreshold)
        {
            w *= (w * w) / (crushThreshold * crushThreshold);
        }

        irradiance += w * EvaluateIrradianceShAt(poolIndex, byteAddress, n);
        skyVisibility += w * asfloat(pool.Load(byteAddress + 148));
        totalWeight += w;
    }
    if (totalWeight <= 1.0e-4)
    {
        return float3(0.0, 0.0, 0.0); // 周囲 8 プローブ全滅(全部壁内など) → 呼び出し側フォールバック
    }
    outWeight = boundsWeight;
    outSkyVisibility = skyVisibility / totalWeight;
    return irradiance / totalWeight;
}
