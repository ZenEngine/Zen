// SSAO の 2 つ目の手法(r.SSAO.Method 1): 画面空間の近傍を「円形の遮蔽物」の集まりで近似し、それに対して半球のレイ 16 本を引く。
// GTAO(Ssao.slang。地平線の角度を追う)と違い、視線に対して傾いた面でもスライスが歪まない。
// パス構成: プリパス(線形深度 + 粗い法線を 32 bit に詰めた MIP 列)→ メイン(遮蔽率)→ 疎なフィルタ(テンポラル蓄積の前処理)。
// C++ 側は Renderer/Private/Lighting/CircularOccluderAoPass.cpp。出力の契約は GTAO と同じ(R8_Uint・可視率 × 255)。
//
// エンジン依存の層(このファイルの @thirdparty ブロックの外):
//  - 法線は G-Buffer(RG16F oct・ワールド空間)から読み、view 空間へ回す。元実装の view 空間は Zen と同じ右手系(-Z 前方)なので反転は要らない。
//  - シェーダモデルが 6.6(整数フォーマットの SampleLevel / Gather が無い)なので、元実装の README の回避策どおり
//    詰めたバッファは R32_Float に置いて asuint / asfloat で読み書きする。遮蔽 LUT は 3D テクスチャでなくバッファに置き、
//    最近傍 + 端で止める読み方を添字の計算で書く(結果は同じ)。
//  - 元実装が求める「範囲外 = 0 を返す border サンプラ」は静的サンプラに無いので、PointClamp + 範囲外の判定で同じ値を返す。
import ZnShaders.Core.Math;
import ZnShaders.Core.Normal;

// パス定数(b2)。C++ は生成ミラー(SsaoCircularOccluder.*.g.h の gOccluderAoCB)を充填する。
// 入出力インデックスの割り当てはパスごとに異なる:
//                Prepass                    Main                         Filter
//  input0Index   NDC 深度 SRV(D32)         詰めたバッファ SRV(全 MIP)   詰めたバッファ SRV
//  input1Index   G-Buffer 法線 SRV          G-Buffer 法線 SRV            メインの遮蔽率 SRV(R8_Unorm)
//  input2Index   (未使用)                   遮蔽 LUT(ByteAddressBuffer) (未使用)
//  output0Index  詰めたバッファ MIP0 UAV    遮蔽率 UAV(下の writeFinalTerm) AO term UAV(R8_Uint)
//  output1..7    詰めたバッファ MIP1..7 UAV (未使用)                     (未使用)
struct OccluderAoPassConstants
{
    // WorldToView の回転 3x3(列優先の列 0..2、w は 0)。ワールド空間法線 → view 空間用。
    float4 viewRotCol0;
    float4 viewRotCol1;
    float4 viewRotCol2;
    float4 unprojectParams;  // uv → view 空間の方向(深度 1 あたり)。xy = 傾き、zw = 切片
    float4 projectionParams; // view 空間 → uv(NDC → テクスチャ座標の変換を含む)

    uint packedResolution; // 幅 | 高さ << 16
    float depthScale;      // 1 / viewZ = depth * depthScale + depthOffset
    float depthOffset;
    uint randomSeed;       // テンポラル蓄積が走るフレームだけ毎フレーム変える

    uint mipCount;         // 詰めたバッファの MIP 数(1..8)
    float normalBias;
    float radius;          // 遮蔽を探す最大半径(view 空間 = ワールドの長さ)
    float mipBias;

    float maxApparentCircleRadiusCoefficient;
    float inverseMaxSlopeCompensation;
    float backfaceThreshold;
    float backfaceBoost;

    float filterDepthSensitivity;
    float filterNormalSensitivity;
    uint writeFinalTerm;   // Main: 1 = フィルタ無し。output0 は最終の AO term(R8_Uint)。0 = フィルタ用の R8_Unorm
    uint input0Index;

    uint input1Index;
    uint input2Index;
    uint output0Index;
    uint output1Index;

    uint output2Index;
    uint output3Index;
    uint output4Index;
    uint output5Index;

    uint output6Index;
    uint output7Index;
    uint pad0; // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad1;
};
ConstantBuffer<OccluderAoPassConstants> gOccluderAo : register(b2);

// GlobalRootSignature の静的サンプラ s0 = PointClamp。
SamplerState gOccluderAoPointClamp : register(s0);

// 遮蔽 LUT の寸法(Renderer/Private/Lighting/SsaoOccluderRayTable.h と一致させること)。
static const uint3 kOccluderTableSize = uint3(24, 24, 16);

//----------------------------------------------------------------------------------------------------------------
// エンジン依存の読み書き(元実装の「コールバック」に当たる層)。資源の index は定数バッファの固定位置 = wave 内で一様。

float3 OccluderAoLoadViewNormal(int2 pixel)
{
    DescriptorHandle<Texture2D<float4>> normalHandle = (DescriptorHandle<Texture2D<float4>>)gOccluderAo.input1Index;
    Texture2D<float4> normalTex = normalHandle;
    const float3 worldNormal = OctDecode(normalTex.Load(int3(pixel, 0)).xy);
    // ワールド → view 空間(回転のみ: n_view = col0*x + col1*y + col2*z)。
    return gOccluderAo.viewRotCol0.xyz * worldNormal.x
         + gOccluderAo.viewRotCol1.xyz * worldNormal.y
         + gOccluderAo.viewRotCol2.xyz * worldNormal.z;
}

// 詰めたバッファを最近傍で読む。画面の外は 0(= 空と同じ扱いで、どの半球にも入らない)。
uint OccluderAoSamplePacked(float2 texCoords, float mipLevel)
{
    if (any(texCoords < 0.0) || any(texCoords >= 1.0))
    {
        return 0u;
    }
    DescriptorHandle<Texture2D<float>> packedHandle = (DescriptorHandle<Texture2D<float>>)gOccluderAo.input0Index;
    Texture2D<float> packedTex = packedHandle;
    return asuint(packedTex.SampleLevel(gOccluderAoPointClamp, texCoords, mipLevel));
}

// 詰めたバッファの 2x2 を 1 回で読む(Gather の並び: [0]=(x-1,y) [1]=(x,y) [2]=(x,y-1) [3]=(x-1,y-1)。x,y = pixelCoords + offset)。
// 画面の外のテクセルは 0 にする(PointClamp は端のテクセルを返すので、座標で判定して消す)。
uint4 OccluderAoGatherPacked(float2 texCoords, int2 pixelCoords, int2 offset, int2 resolution)
{
    DescriptorHandle<Texture2D<float>> packedHandle = (DescriptorHandle<Texture2D<float>>)gOccluderAo.input0Index;
    Texture2D<float> packedTex = packedHandle;
    const uint4 packedData = asuint(packedTex.GatherRed(gOccluderAoPointClamp, texCoords, offset));
    const int2 hi = pixelCoords + offset;
    const int2 lo = hi - 1;
    const bool2 loInside = and(lo >= 0, lo < resolution);
    const bool2 hiInside = and(hi >= 0, hi < resolution);
    const bool4 inside = bool4(loInside.x && hiInside.y, hiInside.x && hiInside.y, hiInside.x && loInside.y, loInside.x && loInside.y);
    return select(inside, packedData, uint4(0u, 0u, 0u, 0u));
}

float4 OccluderAoGatherOcclusion(float2 texCoords, int2 offset)
{
    DescriptorHandle<Texture2D<float>> occlusionHandle = (DescriptorHandle<Texture2D<float>>)gOccluderAo.input1Index;
    Texture2D<float> occlusionTex = occlusionHandle;
    return occlusionTex.GatherRed(gOccluderAoPointClamp, texCoords, offset);
}

// 遮蔽 LUT(3D・最近傍・端で止める)。1 要素 32 bit(下位 16 bit がレイのビット列)で x + y * 幅 + z * 幅 * 高さ の並び。
uint OccluderAoLoadRayTable(float3 texCoords)
{
    ByteAddressBuffer table = (DescriptorHandle<ByteAddressBuffer>)gOccluderAo.input2Index;
    const int3 size = int3(kOccluderTableSize);
    const int3 cell = clamp(int3(floor(texCoords * float3(size))), int3(0, 0, 0), size - 1);
    return table.Load(uint(cell.x + cell.y * size.x + cell.z * size.x * size.y) * 4u);
}

void OccluderAoWritePacked(int2 pixel, int mipLevel, uint data)
{
    uint index = gOccluderAo.output0Index;
    switch (mipLevel)
    {
    case 1: index = gOccluderAo.output1Index; break;
    case 2: index = gOccluderAo.output2Index; break;
    case 3: index = gOccluderAo.output3Index; break;
    case 4: index = gOccluderAo.output4Index; break;
    case 5: index = gOccluderAo.output5Index; break;
    case 6: index = gOccluderAo.output6Index; break;
    case 7: index = gOccluderAo.output7Index; break;
    default: break;
    }
    DescriptorHandle<RWTexture2D<float>> outHandle = (DescriptorHandle<RWTexture2D<float>>)index;
    RWTexture2D<float> outTex = outHandle;
    outTex[pixel] = asfloat(data);
}

// メインの出力。フィルタが続くときは R8_Unorm(Gather で読むため)、続かないときは最終の AO term(R8_Uint・可視率 × 255)。
void OccluderAoWriteOcclusion(int2 pixel, float occlusion)
{
    if (gOccluderAo.writeFinalTerm != 0u)
    {
        DescriptorHandle<RWTexture2D<uint>> outHandle = (DescriptorHandle<RWTexture2D<uint>>)gOccluderAo.output0Index;
        RWTexture2D<uint> outTex = outHandle;
        outTex[pixel] = uint(saturate(occlusion) * 255.0 + 0.5);
    }
    else
    {
        DescriptorHandle<RWTexture2D<float>> outHandle = (DescriptorHandle<RWTexture2D<float>>)gOccluderAo.output0Index;
        RWTexture2D<float> outTex = outHandle;
        outTex[pixel] = occlusion;
    }
}

void OccluderAoWriteFinalTerm(int2 pixel, float occlusion)
{
    DescriptorHandle<RWTexture2D<uint>> outHandle = (DescriptorHandle<RWTexture2D<uint>>)gOccluderAo.output0Index;
    RWTexture2D<uint> outTex = outHandle;
    outTex[pixel] = uint(saturate(occlusion) * 255.0 + 0.5);
}

// @thirdparty Begin - CORTAO
// 以下(このブロックの終わりまで)は CORTAO Reference Implementation v1.0.3(src/shaders/CORTAOBase.h / CORTAOPrepass.h /
// CORTAOMainPass.h / CORTAOFilterPass.h の HLSL・透視投影・32 bit 演算の経路)を Slang へ移植したもの。
// 変更点:
//  - マクロの型と「コールバック」をやめ、上の OccluderAo* 関数を直接呼ぶ。標本数はジェネリックの値引数(ループを展開するため)。
//  - 遮蔽率だけを出す(bent normal・デバッグ用フック・正射影・16 bit 演算・LUT 無しの経路は移植していない)。
//  - 空の画素にも遮蔽なし(1)を書く(元実装は書かずに戻る。プールから来たテクスチャの中身を残さないため)。
//  - 接ベクトルの組み立てで法線の z が -1 のときの 0 除算を避ける(元実装は NaN になる)。
//  - LUT の記述子を先に読んでおく最適化(元実装の標本数 > 4 のときの 1 回の空読み)は入れていない(読む値は 0 で結果は同じ)。
//
// MIT License
//
// Copyright (c) 2026 Daniel Isheden
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

static const int kOccluderPackedNormalBits = 10; // 詰めたバッファの下位に置く法線のビット数(成分あたり 5 bit)
static const uint kOccluderRayCount = 16;        // 遮蔽 LUT のレイ数と一致させること
static const float kOccluderGoldenAngle = 2.3999632297286533222315555066336; // PI * (3 - sqrt(5))

uint OccluderSeed(uint2 coords)
{
    const uint2 q = coords * uint2(1719413u * 929u, 140473u * 2467u * 11u);
    return q.x ^ q.y;
}

uint OccluderHash(uint n)
{
    return n * (n ^ (n >> 15u));
}

uint2 OccluderHash(uint2 n)
{
    return n * (n ^ (n >> 15u));
}

uint2 OccluderUnpack16(uint x)
{
    return uint2(x & 0xFFFFu, x >> 16u);
}

uint OccluderEncodeNormal(float3 normal, float2 dither)
{
    const uint bitsPerComponent = uint(kOccluderPackedNormalBits / 2);
    const uint componentMask = (1u << bitsPerComponent) - 1u;
    const uint componentMax = componentMask >> 1u;

    const float2 encodedNormal = normal.xy * rsqrt(normal.z * 2.0 + 2.0);
    const int2 values = int2(floor(encodedNormal * float(componentMax) + dither));
    return (uint(values.x) & componentMask) | ((uint(values.y) & componentMask) << bitsPerComponent);
}

float3 OccluderDecodeNormal(uint packedData)
{
    const int bitsPerComponent = kOccluderPackedNormalBits / 2;
    const uint componentMax = ((1u << uint(bitsPerComponent)) - 1u) >> 1u;

    // 符号付きの 2 成分を、左へ寄せてから算術右シフトで取り出す。
    const int2 leftShift = int2(32 - bitsPerComponent, 32 - bitsPerComponent * 2);
    const int2 rightShift = int2(32 - bitsPerComponent, 32 - bitsPerComponent);
    const int2 values = (int2(int(packedData), int(packedData)) << leftShift) >> rightShift;

    const float2 e = float2(values) * (1.0 / float(componentMax));
    const float z = -e.x * e.x + (-e.y * e.y + 1.0);
    return float3(e * (2.0 * sqrt(z)), z * 2.0 - 1.0);
}

float OccluderUnpackDepth(uint packedData)
{
    return asfloat(packedData);
}

float4 OccluderUnpackDepth(uint4 packedData)
{
    return asfloat(packedData);
}

//----------------------------------------------------------------------------------------------------------------
// プリパス: 線形深度の下位ビットへ粗い法線を詰め、同じスレッドが MIP 列も書く(各 MIP は 2x2 のうち乱数で選んだ 1 画素の値)。

void OccluderAoPrepass(uint2 pixelCoords)
{
    uint2 resolution = OccluderUnpack16(gOccluderAo.packedResolution);
    if (pixelCoords.x >= resolution.x || pixelCoords.y >= resolution.y)
    {
        return;
    }

    DescriptorHandle<Texture2D<float>> depthHandle = (DescriptorHandle<Texture2D<float>>)gOccluderAo.input0Index;
    Texture2D<float> depthTex = depthHandle;
    const float depth = depthTex.Load(int3(pixelCoords, 0));

    uint packedData = 0u;

    const float skyBoxDepth = float(gOccluderAo.depthScale < 0.0); // 通常の深度と reverse-Z の両方に対応
    if (depth != skyBoxDepth)
    {
        const float linearDepth = 1.0 / (depth * gOccluderAo.depthScale + gOccluderAo.depthOffset);

        const float3 normal = OccluderAoLoadViewNormal(int2(pixelCoords));

        // 球面マップで符号化した法線を詰める(ディザで量子化の段を散らす)。
        const uint seed = OccluderHash(OccluderSeed(pixelCoords) + gOccluderAo.randomSeed);
        const float2 dither = float2(OccluderUnpack16(seed)) * (1.0 / float(0xFFFFu));
        const uint mask = (1u << uint(kOccluderPackedNormalBits)) - 1u;
        const uint packedNormal = OccluderEncodeNormal(normal, dither);

        packedData = (asuint(linearDepth) & ~mask) | (packedNormal & mask);
    }

    OccluderAoWritePacked(int2(pixelCoords), 0, packedData);

    [ForceUnroll]
    for (int mipLevel = 1; mipLevel < 8; mipLevel++)
    {
        const uint2 nextCoords = pixelCoords >> 1u;

        const uint2 dither = uint2(gOccluderAo.randomSeed, gOccluderAo.randomSeed) >> uint2(uint(mipLevel * 2), uint(mipLevel * 2 + 1));

        const bool wrongPixel = (((pixelCoords.x ^ nextCoords.y ^ dither.x) | (pixelCoords.y ^ nextCoords.x ^ dither.y)) & 0x1u) != 0u;

        pixelCoords = nextCoords;
        resolution = max(resolution >> 1u, uint2(1u, 1u));

        if (uint(mipLevel) >= gOccluderAo.mipCount || wrongPixel || pixelCoords.x >= resolution.x || pixelCoords.y >= resolution.y)
        {
            return;
        }

        OccluderAoWritePacked(int2(pixelCoords), mipLevel, packedData);
    }
}

//----------------------------------------------------------------------------------------------------------------
// メイン: 黄金角の渦巻きで近傍を標本し、各標本を円形の遮蔽物とみなして、半球のレイのどれを遮るかを LUT で引く。

float3 OccluderUnprojectWithOffset(float4 unprojectParameters, float2 texCoords, float linearDepth, float3 offset)
{
    // 視錐台の角の方向の補間(角どうしの差を先に計算してある)。方向 × 深度 + offset。
    const float2 direction = texCoords * unprojectParameters.xy + unprojectParameters.zw;
    return float3(direction, -1.0) * linearDepth + offset;
}

uint OccluderComputeRayOcclusion<let SAMPLE_COUNT : int>(
    float offsetDither,
    float3x3 offsetTransform,
    float3x3 tangentSpaceTransform,
    float mipBias,
    float3 viewPosition,
    float3 normal,
    float3 viewDirection,
    float maxRadius)
{
    uint rayBits = 0u;

    [ForceUnroll]
    for (int i = 0; i < SAMPLE_COUNT; i++)
    {
        // ここからは展開後に定数になる。

        // 黄金角の渦巻きの向き。
        const float a = float(i) * kOccluderGoldenAngle;
        const float2 spiral = float2(cos(a), sin(a));

        const float inverseSampleCount = 1.0 / float(SAMPLE_COUNT);

        // 標本を中心へどれだけ寄せるか。
        const float skew = 3.5;

        // この標本の内側と外側の半径。ディザでこの間の半径を選ぶ。
        const float innerRadius = pow((float(i) + 0.0) * inverseSampleCount, skew * 0.5);
        const float outerRadius = pow((float(i) + 1.0) * inverseSampleCount, skew * 0.5);

        const float2 innerSpiral = spiral * innerRadius;
        const float2 outerSpiral = spiral * outerRadius;

        // 標本が動き回る帯の面積(円に対する割合)。重みは半径へ掛けるので平方根を取る。
        const float sampleArea = outerRadius * outerRadius - innerRadius * innerRadius;
        const float sampleWeight = sqrt(sampleArea);

        // MIP は中心からの距離で決まる。
        const float sampleMipmap = log2(outerRadius);

        // ここからは画素ごとの値。

        const float2 sampleOffset = (outerSpiral - innerSpiral) * offsetDither + innerSpiral;

        // 標本の変換行列を掛けて透視除算。
        const float3 projectedCoords = mul(float3(sampleOffset, 1.0), offsetTransform);
        const float2 sampleCoords = projectedCoords.xy / projectedCoords.z;

        const float mipmap = mipBias + sampleMipmap;

        const uint packedData = OccluderAoSamplePacked(sampleCoords, mipmap);
        const float sampleDepth = OccluderUnpackDepth(packedData);

        // 標本の view 空間の位置(中心の画素からの相対)。
        const float3 dPos = OccluderUnprojectWithOffset(gOccluderAo.unprojectParams, sampleCoords, sampleDepth, -viewPosition);

        // 半球の外(半径と法線の判定)は打ち切る。空と画面の外は線形深度 0 = 必ず半球の外。
        const float lengthSqrd = dot(dPos, dPos);
        if (lengthSqrd < maxRadius * maxRadius && dot(dPos, normal) > 0.0)
        {
            const float inverseLength = rsqrt(lengthSqrd);
            float3 direction = dPos * inverseLength;

            const float3 sampleNormal = OccluderDecodeNormal(packedData);

            // 面の傾きの補正(傾いた面は画面上で小さく写るので遮蔽物を広げる)と、正規化した見かけの半径。
            const float slopeCompensation = rsqrt(max(dot(sampleNormal, viewDirection), gOccluderAo.inverseMaxSlopeCompensation));
            float occluderRadius = (maxRadius * sampleWeight) * (slopeCompensation * inverseLength);

            // 裏面の遮蔽物かどうかを経験則で判定する。
            const float sampleDot = dot(sampleNormal, direction);
            if (sampleDot < gOccluderAo.backfaceThreshold)
            {
                // 裏面でない。自己遮蔽を避けるため、遮蔽物の円を法線の逆向きへ半径 1 つぶん物体の中へずらす。
                const float adjustedOffset = -occluderRadius / max(1.0 - occluderRadius * occluderRadius * 0.5, 0.000001);
                direction = normalize(sampleNormal * adjustedOffset + direction);
            }
            else
            {
                // 裏面。ずらさず、光漏れを抑えるために傾きの補正を強める(任意)。
                occluderRadius *= lerp(1.0, slopeCompensation, gOccluderAo.backfaceBoost);
            }

            // 遮蔽物の向きをレイの接空間へ。
            const float3 hemisphereDirection = mul(tangentSpaceTransform, direction);

            // 向きを球面マップで符号化し、半径と合わせて LUT の座標にする。
            const float sphereScale = rsqrt(hemisphereDirection.z * 8.0 + 8.0);
            const float2 sphereMapCoordinates = hemisphereDirection.xy * sphereScale + 0.5;
            const float3 lookupCoords = float3(sphereMapCoordinates, occluderRadius * sqrt(0.5));

            // 球面マップは接空間の向きが (0, 0, -1) のとき破綻するので、そのときの読みは捨てる。
            const uint occluderRayBits = OccluderAoLoadRayTable(lookupCoords) & (hemisphereDirection.z > -0.99 ? 0xFFFFFFFFu : 0u);

            rayBits |= occluderRayBits;
        }
    }

    return rayBits;
}

// Frisvad の正規直交基底(正規化なし)。
void OccluderConstructBasis(float3 normal, out float3 tangent, out float3 bitangent)
{
    const float a = 1.0 / (1.0 + max(normal.z, -0.9999)); // z = -1 の 0 除算を避ける(上の「変更点」)
    const float b = normal.x * normal.y * a;
    tangent = float3(normal.x * normal.x * a - 1.0, b, normal.x);
    bitangent = float3(b, normal.y * normal.y * a - 1.0, normal.y);
}

float OccluderResolveOcclusion(uint rayBits)
{
    // 1 - 遮られたレイ数 / 全レイ数
    return float(countbits(rayBits)) * (-1.0 / float(kOccluderRayCount)) + 1.0;
}

void OccluderAoMainPass<let SAMPLE_COUNT : int>(uint2 pixelCoords)
{
    const uint2 resolution = OccluderUnpack16(gOccluderAo.packedResolution);
    if (pixelCoords.x >= resolution.x || pixelCoords.y >= resolution.y)
    {
        return;
    }

    const float2 texCoords = (float2(pixelCoords) + 0.5) / float2(resolution);

    const float linearDepth = OccluderUnpackDepth(OccluderAoSamplePacked(texCoords, 0.0));
    if (linearDepth == 0.0)
    {
        // 空の画素。遮蔽なしを書いて戻る(上の「変更点」)。
        OccluderAoWriteOcclusion(int2(pixelCoords), 1.0);
        return;
    }

    const float3 normal = OccluderAoLoadViewNormal(int2(pixelCoords));

    float3 viewPosition = OccluderUnprojectWithOffset(gOccluderAo.unprojectParams, texCoords, linearDepth, float3(0.0, 0.0, 0.0));

    // 画素ごとの乱数。
    const uint2 random = OccluderHash(OccluderSeed(pixelCoords) + OccluderUnpack16(gOccluderAo.randomSeed));

    const float randomSampleRotation = float(random.x) * (TWO_PI / float(0xFFFFFFFFu));
    const float offsetDither = float(random.y) * (1.0 / float(0xFFFFFFFFu));
    const float randomTangentRotation = float(random.x ^ random.y ^ gOccluderAo.randomSeed) * (TWO_PI / float(0xFFFFFFFFu));
    const float2 sampleRotation = float2(sin(randomSampleRotation), cos(randomSampleRotation));

    // 画面上の半径の上限を守るため、最大半径を深度の一次式で抑える。
    const float clampedRadius = min(gOccluderAo.radius, linearDepth * gOccluderAo.maxApparentCircleRadiusCoefficient);

    // 標本を取る球へ近づくと、球は地平線のぶんだけ大きな円に見える。球全体を覆うのに要る円の半径を求める。
    const float inverseCircleDistance = rsqrt(linearDepth * linearDepth - clampedRadius * clampedRadius);
    const float apparentCircleRadius = clampedRadius * inverseCircleDistance;
    const float circleRadius = apparentCircleRadius * linearDepth;

    const float3 viewDirection = -normalize(viewPosition);

    // MIP バイアスの定数部分。標本の配置は画面の端ほど引き伸ばされるので、そのぶん上げる。
    const float stretchMultiplier = rsqrt(viewDirection.z);
    const float baseMipBias = log2(apparentCircleRadius * stretchMultiplier) + gOccluderAo.mipBias;

    // 自己遮蔽を避けるため、中心の画素の位置を法線の向きへ少し押し出す。
    const float pixelSize = gOccluderAo.normalBias * linearDepth;
    viewPosition = normal * pixelSize + viewPosition;

    // 標本の 2D の回転行列(円の半径の拡大を含む)。行の並びは元実装の HLSL 経路と同じ(mul の順で転置として働く)。
    const float2 scaledRotation = sampleRotation * circleRadius;
    const float3x3 rotationScaleMatrix = float3x3(
        scaledRotation.x, -scaledRotation.y, 0.0,
        scaledRotation.y, scaledRotation.x, 0.0,
        0.0, 0.0, 1.0);

    // 標本を置く 3D の円の接ベクトル。
    float3 right;
    float3 up;
    OccluderConstructBasis(viewDirection, right, up);

    // 右向きを乱数で反転する(渦巻きの時計回り / 反時計回りを切り替えて誤差を打ち消す)。
    if ((random.x & 1u) == 0u)
    {
        right = -right;
    }

    // 2D の標本位置を 3D の円へ移す行列。
    const float3x3 circleMatrix = float3x3(right, up, viewPosition);

    // 切り詰めた射影行列(画角と中心のずれだけ。NDC → テクスチャ座標は CPU 側で定数へ含めてある)。
    const float3x3 projectionMatrix = float3x3(
        gOccluderAo.projectionParams.x, 0.0, 0.0,
        0.0, gOccluderAo.projectionParams.y, 0.0,
        gOccluderAo.projectionParams.z, gOccluderAo.projectionParams.w, -1.0);

    const float3x3 offsetTransform = mul(mul(rotationScaleMatrix, circleMatrix), projectionMatrix);

    // レイの向きの接空間。法線まわりに乱数で回す。
    float3 t;
    float3 bt;
    OccluderConstructBasis(normal, t, bt);
    const float s = sin(randomTangentRotation);
    const float c = cos(randomTangentRotation);
    const float3 tangent = c * t + s * bt;
    const float3 bitangent = c * bt - s * t;
    const float3x3 tangentSpaceTransform = float3x3(tangent, bitangent, normal);

    const uint rayBits = OccluderComputeRayOcclusion<SAMPLE_COUNT>(offsetDither, offsetTransform, tangentSpaceTransform,
        baseMipBias, viewPosition, normal, viewDirection, clampedRadius);

    OccluderAoWriteOcclusion(int2(pixelCoords), OccluderResolveOcclusion(rayBits));
}

//----------------------------------------------------------------------------------------------------------------
// フィルタ: 疎なぼかし(5 または 13 タップ)。雑音を消し切るのでなく、後段のテンポラル蓄積が均しやすい形にする。
// 1 スレッドが 2x2 画素を担い、Gather で 4 画素ぶんを一度に読む。

struct OccluderWeightParams
{
    float4 depthMul;
    float depthOffset;
    float4 deltaX;
    float4 deltaY;
    int4 centerNormalX;
    int4 centerNormalY;
    float normalErrorMul;
};

int4 OccluderUnpackNormalX(uint4 packedData)
{
    const int normalBits = kOccluderPackedNormalBits / 2;
    return (int4(packedData) << (32 - normalBits)) >> (32 - normalBits);
}

int4 OccluderUnpackNormalY(uint4 packedData)
{
    const int normalBits = kOccluderPackedNormalBits / 2;
    return (int4(packedData) << (32 - normalBits * 2)) >> (32 - normalBits);
}

float4 OccluderCalculateWeight(OccluderWeightParams params, uint4 packedData, int2 offset)
{
    const float4 sampleDepth = OccluderUnpackDepth(packedData) * params.depthMul + params.depthOffset;
    float4 error = abs(params.deltaX * float(offset.x) + (params.deltaY * float(offset.y) + sampleDepth));

    const int4 normalX = OccluderUnpackNormalX(packedData) - params.centerNormalX;
    const int4 normalY = OccluderUnpackNormalY(packedData) - params.centerNormalY;
    const float4 normalError = float4(normalX * normalX + normalY * normalY);
    error = normalError * params.normalErrorMul + error;

    return exp2(-error);
}

void OccluderAoFilterPass<let PAIR_COUNT : int>(uint2 threadCoords, bool symmetric)
{
    const uint2 resolution = OccluderUnpack16(gOccluderAo.packedResolution);

    const uint2 pixelCoords = (threadCoords << 1u) | uint2(1u, 1u);

    // ">" で正しい(pixelCoords.x - 1 にも書くため)。
    if (pixelCoords.x > resolution.x || pixelCoords.y > resolution.y)
    {
        return;
    }

    const float2 texCoords = float2(pixelCoords) / float2(resolution);

    const uint4 coords = uint4(pixelCoords - 1u, pixelCoords);
    const uint2 outputCoordArray[4] = { coords.xw, coords.zw, coords.zy, coords.xy };

    const uint4 centerPackedData = OccluderAoGatherPacked(texCoords, int2(pixelCoords), int2(0, 0), int2(resolution));

    if (centerPackedData.x == 0u && centerPackedData.y == 0u && centerPackedData.z == 0u && centerPackedData.w == 0u)
    {
        // 4 画素とも空(か画面の外)。遮蔽なしを書いて戻る(上の「変更点」)。
        [ForceUnroll]
        for (int i = 0; i < 4; i++)
        {
            const uint2 outputCoords = outputCoordArray[i];
            if (outputCoords.x < resolution.x && outputCoords.y < resolution.y)
            {
                OccluderAoWriteFinalTerm(int2(outputCoords), 1.0);
            }
        }
        return;
    }

    const float4 centerDepth = OccluderUnpackDepth(centerPackedData);
    const float4 inverseCenterDepth = 1.0 / centerDepth;

    // 2x2 の中の深度の傾き(近傍の重みで面の傾きを打ち消すのに使う)。
    const float4 deltaX = (centerDepth.xxww - centerDepth.yyzz) * inverseCenterDepth;
    const float4 deltaY = (centerDepth.wzzw - centerDepth.xyyx) * inverseCenterDepth;

    OccluderWeightParams weightParams;
    weightParams.depthMul = gOccluderAo.filterDepthSensitivity * inverseCenterDepth;
    weightParams.depthOffset = -gOccluderAo.filterDepthSensitivity;
    weightParams.deltaX = deltaX * gOccluderAo.filterDepthSensitivity;
    weightParams.deltaY = deltaY * gOccluderAo.filterDepthSensitivity;
    weightParams.centerNormalX = OccluderUnpackNormalX(centerPackedData);
    weightParams.centerNormalY = OccluderUnpackNormalY(centerPackedData);
    const uint normalBits = uint(kOccluderPackedNormalBits / 2);
    weightParams.normalErrorMul = gOccluderAo.filterNormalSensitivity * (1.0 / float(1u << normalBits));

    float4 occlusionSum = OccluderAoGatherOcclusion(texCoords, int2(0, 0));
    float4 weightSum = float4(1.0, 1.0, 1.0, 1.0);

    // 向かい合う 2 タップの組。5 タップ = 先頭の 2 組、13 タップ = 6 組。
    const int2 offsets[6] = { int2(3, 0), int2(0, 3), int2(6, 0), int2(3, 3), int2(0, 6), int2(3, -3) };

    [ForceUnroll]
    for (int i = 0; i < PAIR_COUNT; i++)
    {
        const int2 offset = offsets[i];

        float4 weightA = OccluderCalculateWeight(weightParams, OccluderAoGatherPacked(texCoords, int2(pixelCoords), -offset, int2(resolution)), -offset);
        float4 weightB = OccluderCalculateWeight(weightParams, OccluderAoGatherPacked(texCoords, int2(pixelCoords), +offset, int2(resolution)), +offset);

        if (symmetric)
        {
            // 向かい合う重みを小さい側へ揃える(核の重心が偏らない。接地影が保たれる代わりに縁の近くは均しが減る)。
            const float4 minWeight = min(weightA, weightB);
            weightA = minWeight;
            weightB = minWeight;
        }
        weightSum += weightA + weightB;

        occlusionSum = OccluderAoGatherOcclusion(texCoords, -offset) * weightA + occlusionSum;
        occlusionSum = OccluderAoGatherOcclusion(texCoords, +offset) * weightB + occlusionSum;
    }

    occlusionSum /= weightSum;

    [ForceUnroll]
    for (int i = 0; i < 4; i++)
    {
        const uint2 outputCoords = outputCoordArray[i];
        if (outputCoords.x < resolution.x && outputCoords.y < resolution.y)
        {
            // 空の画素は遮蔽なし(上の「変更点」。元実装は書かない)。
            OccluderAoWriteFinalTerm(int2(outputCoords), centerPackedData[i] != 0u ? occlusionSum[i] : 1.0);
        }
    }
}
// @thirdparty End - CORTAO

//----------------------------------------------------------------------------------------------------------------
// エントリ。

// プリパス。Dispatch: ((width + 7) / 8, (height + 7) / 8, 1)
[numthreads(8, 8, 1)]
[shader("compute")]
void CsOccluderAoPrepass(uint2 pixelCoords : SV_DispatchThreadID)
{
    OccluderAoPrepass(pixelCoords);
}

// グループ内のスレッドを Z 順に並べ替える(近い画素が近い標本を読む = キャッシュに乗りやすい。元実装の参照シェーダと同じ)。
uint2 OccluderAoDeinterleave(uint index)
{
    uint2 p = uint2(index, index) >> uint2(0u, 1u);
    p &= 0x5555u;
    p = (p ^ (p >> 1u)) & 0x3333u;
    p = (p ^ (p >> 2u)) & 0x0f0fu;
    p = (p ^ (p >> 4u)) & 0x00ffu;
    return p;
}

// メイン。品質(画素あたりの標本数)ごとにエントリを分ける(標本のループを展開するため、数はコンパイル時の定数)。
// Dispatch: ((width + 15) / 16, (height + 15) / 16, 1)
[numthreads(16, 16, 1)]
[shader("compute")]
void CsOccluderAoMainLow(uint2 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    OccluderAoMainPass<8>(groupId * 16u + OccluderAoDeinterleave(groupIndex));
}

[numthreads(16, 16, 1)]
[shader("compute")]
void CsOccluderAoMainMedium(uint2 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    OccluderAoMainPass<12>(groupId * 16u + OccluderAoDeinterleave(groupIndex));
}

[numthreads(16, 16, 1)]
[shader("compute")]
void CsOccluderAoMainHigh(uint2 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    OccluderAoMainPass<16>(groupId * 16u + OccluderAoDeinterleave(groupIndex));
}

[numthreads(16, 16, 1)]
[shader("compute")]
void CsOccluderAoMainUltra(uint2 groupId : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    OccluderAoMainPass<32>(groupId * 16u + OccluderAoDeinterleave(groupIndex));
}

// フィルタ。1 スレッドが 2x2 画素。Dispatch: ((width + 15) / 16, (height + 15) / 16, 1)
[numthreads(8, 8, 1)]
[shader("compute")]
void CsOccluderAoFilterSmall(uint2 threadCoords : SV_DispatchThreadID)
{
    OccluderAoFilterPass<2>(threadCoords, true);
}

[numthreads(8, 8, 1)]
[shader("compute")]
void CsOccluderAoFilterLarge(uint2 threadCoords : SV_DispatchThreadID)
{
    OccluderAoFilterPass<6>(threadCoords, true);
}
