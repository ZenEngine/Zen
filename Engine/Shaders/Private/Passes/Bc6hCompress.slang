// **リアルタイム BC6H(UF16)圧縮**。HDR キューブマップ(プローブ/スカイの GGX プリフィルタ結果)を
// GPU 上で BC6H へ圧縮し、VRAM とライティング時のサンプル帯域を 1/8(RGBA16F 64bpp → 8bpp)にする。
// BC フォーマットは UAV に書けないため、出力は 1 ブロック = 1 texel の R32G32B32A32_Uint テクスチャ
// (幅/4 × 高さ/4)。呼び出し側がバッファ経由コピーで実 BC6H テクスチャへ流し込む。
//
// アルゴリズム(出典下記):
//  - mode 11(端点 10bit + 4bit インデックス×16)を基本とし、RGB bbox → log2 空間インセット →
//    「選ばれたインデックスに対する端点の最小二乗最適化」で品質を上げる。
//  - encodeP2=1(品質プリセット)で 2 パーティションモード(7.6 / 9.5 デルタ端点)も試し、
//    32 パターンから「2 本の線分への距離和」が最小のものを選んで MSLE の良い方を採用する。
//  - 誤差は MSLE(log 空間・輝度重み)= HDR はトーンマップ後に見るので暗部の誤差を重く扱う。
//  - 圧縮は one-shot(プローブ再キャプチャ時のみ)前提。毎フレームコストはゼロ。
//
// 出典 / ライセンス: Krzysztof Narkowicz, "Real-Time BC6H Compression on GPU"(GDC 2016)、
// 実装は https://github.com/knarkowicz/GPURealTimeBC6H(MIT License, Copyright (c) 2015
// Krzysztof Narkowicz)の compress.hlsl を Slang / bindless へ移植したもの。
// 変更点: Gather+サンプラ → Load 16 発(サンプラ依存を排除)、ENCODE_P2 プリプロセッサ →
// ランタイム定数 encodeP2、キューブ 6 面を Z 次元で一括処理。

// パス定数(b2)。C++ は生成ミラー(Bc6hCompress.CsBc6hCompress.g.h)を充填する。
struct Bc6hCompressConstants
{
    uint sourceSrv;     // Texture2DArray<float4>(単一 mip ビュー・6 slices = キューブ面)
    uint blocksUav;     // RWTexture2DArray<uint4>(blocksPerSide² × 6。1 texel = BC6H 1 ブロック)
    uint blocksPerSide; // mipSize / 4
    uint encodeP2;      // 1 = 2 パーティションモードも試す(品質プリセット。one-shot 用)
};
ConstantBuffer<Bc6hCompressConstants> gBc6hCompress : register(b2);

static const float kHalfMax = 65504.0;
static const uint kPatternCount = 32;

// 誤差メトリクス: log 空間 MSE + 輝度重み(HDR はトーンマップ後に見る = 暗部の誤差が重い)。
float CalcMSLE(float3 a, float3 b)
{
    const float3 delta = log2((b + 1.0) / (a + 1.0));
    const float3 deltaSq = delta * delta * float3(0.299, 0.587, 0.114);
    return deltaSq.x + deltaSq.y + deltaSq.z;
}

// 2 パーティションパターンの fixup インデックス(パーティション 1 のアンカー texel)。
uint PatternFixupID(uint i)
{
    uint ret = 15;
    ret = ((3441033216u >> i) & 0x1) != 0 ? 2 : ret;
    ret = ((845414400u >> i) & 0x1) != 0 ? 8 : ret;
    return ret;
}

// パターン p の texel i のパーティション ID(0/1)。32 パターン × 16 texel をビット表で持つ。
uint Pattern(uint p, uint i)
{
    const uint p2 = p / 2;
    const uint p3 = p - p2 * 2;

    uint enc = 0;
    enc = p2 == 0 ? 2290666700u : enc;
    enc = p2 == 1 ? 3972591342u : enc;
    enc = p2 == 2 ? 4276930688u : enc;
    enc = p2 == 3 ? 3967876808u : enc;
    enc = p2 == 4 ? 4293707776u : enc;
    enc = p2 == 5 ? 3892379264u : enc;
    enc = p2 == 6 ? 4278255592u : enc;
    enc = p2 == 7 ? 4026597360u : enc;
    enc = p2 == 8 ? 9369360u : enc;
    enc = p2 == 9 ? 147747072u : enc;
    enc = p2 == 10 ? 1930428556u : enc;
    enc = p2 == 11 ? 2362323200u : enc;
    enc = p2 == 12 ? 823134348u : enc;
    enc = p2 == 13 ? 913073766u : enc;
    enc = p2 == 14 ? 267393000u : enc;
    enc = p2 == 15 ? 966553998u : enc;

    enc = p3 != 0 ? enc >> 16 : enc;
    return (enc >> i) & 0x1;
}

// BC6H の端点量子化(half ビットパターン空間の線形スケール)。
float3 Quantize7(float3 x) { return (float3(f32tof16(x)) * 128.0) / (0x7bff + 1.0); }
float3 Quantize9(float3 x) { return (float3(f32tof16(x)) * 512.0) / (0x7bff + 1.0); }
float3 Quantize10(float3 x) { return (float3(f32tof16(x)) * 1024.0) / (0x7bff + 1.0); }
float3 Unquantize7(float3 x) { return (x * 65536.0 + 0x8000) / 128.0; }
float3 Unquantize9(float3 x) { return (x * 65536.0 + 0x8000) / 512.0; }
float3 Unquantize10(float3 x) { return (x * 65536.0 + 0x8000) / 1024.0; }

// デコーダ再現(重み補間 → half ビットパターン → float)。MSLE 計算用。
float3 FinishUnquantize(float3 endpoint0Unq, float3 endpoint1Unq, float weight)
{
    const float3 comp = (endpoint0Unq * (64.0 - weight) + endpoint1Unq * weight + 32.0) * (31.0 / 4096.0);
    return f16tof32(uint3(comp));
}

uint ComputeIndex3(float texelPos, float endPoint0Pos, float endPoint1Pos)
{
    const float r = (texelPos - endPoint0Pos) / (endPoint1Pos - endPoint0Pos);
    return uint(clamp(r * 6.98182 + 0.00909 + 0.5, 0.0, 7.0));
}

uint ComputeIndex4(float texelPos, float endPoint0Pos, float endPoint1Pos)
{
    const float r = (texelPos - endPoint0Pos) / (endPoint1Pos - endPoint0Pos);
    return uint(clamp(r * 14.93333 + 0.03333 + 0.5, 0.0, 15.0));
}

void SignExtend(inout float3 v1, uint mask, uint signFlag)
{
    int3 v = int3(v1);
    v.x = (v.x & int(mask)) | (v.x < 0 ? int(signFlag) : 0);
    v.y = (v.y & int(mask)) | (v.y < 0 ? int(signFlag) : 0);
    v.z = (v.z & int(mask)) | (v.z < 0 ? int(signFlag) : 0);
    v1 = float3(v);
}

// 端点精緻化: log2 RGB 空間で bbox をインセットする(外れ値 1 点に端点を引っ張られない)。
void InsetColorBBoxP1(float3 texels[16], inout float3 blockMin, inout float3 blockMax)
{
    float3 refinedBlockMin = blockMax;
    float3 refinedBlockMax = blockMin;

    for (uint i = 0; i < 16; ++i)
    {
        // 成分毎 select(元 HLSL の vector 三項演算子と同義): min/max を作った成分自身は除外して
        // 「2 番目に極端な値」まで bbox を縮める余地を測る。
        refinedBlockMin = min(refinedBlockMin, select(texels[i] == blockMin, refinedBlockMin, texels[i]));
        refinedBlockMax = max(refinedBlockMax, select(texels[i] == blockMax, refinedBlockMax, texels[i]));
    }

    const float3 logRefinedBlockMax = log2(refinedBlockMax + 1.0);
    const float3 logRefinedBlockMin = log2(refinedBlockMin + 1.0);

    float3 logBlockMax = log2(blockMax + 1.0);
    float3 logBlockMin = log2(blockMin + 1.0);
    const float3 logBlockMaxExt = (logBlockMax - logBlockMin) * (1.0 / 32.0);

    logBlockMin += min(logRefinedBlockMin - logBlockMin, logBlockMaxExt);
    logBlockMax -= min(logBlockMax - logRefinedBlockMax, logBlockMaxExt);

    blockMin = exp2(logBlockMin) - 1.0;
    blockMax = exp2(logBlockMax) - 1.0;
}

// 端点精緻化: 現在のインデックス割り当てに対する最小二乗で端点を解き直す。
void OptimizeEndpointsP1(float3 texels[16], inout float3 blockMin, inout float3 blockMax,
    float3 blockMinNonInset, float3 blockMaxNonInset)
{
    float3 blockDir = blockMax - blockMin;
    blockDir = blockDir / (blockDir.x + blockDir.y + blockDir.z);

    const float endPoint0Pos = float(f32tof16(dot(blockMin, blockDir)));
    const float endPoint1Pos = float(f32tof16(dot(blockMax, blockDir)));

    float3 alphaTexelSum = float3(0.0, 0.0, 0.0);
    float3 betaTexelSum = float3(0.0, 0.0, 0.0);
    float alphaBetaSum = 0.0;
    float alphaSqSum = 0.0;
    float betaSqSum = 0.0;

    for (int i = 0; i < 16; i++)
    {
        const float texelPos = float(f32tof16(dot(texels[i], blockDir)));
        const uint texelIndex = ComputeIndex4(texelPos, endPoint0Pos, endPoint1Pos);

        const float beta = saturate(float(texelIndex) / 15.0);
        const float alpha = 1.0 - beta;

        const float3 texelF16 = float3(f32tof16(texels[i].xyz));
        alphaTexelSum += alpha * texelF16;
        betaTexelSum += beta * texelF16;
        alphaBetaSum += alpha * beta;
        alphaSqSum += alpha * alpha;
        betaSqSum += beta * beta;
    }

    const float det = alphaSqSum * betaSqSum - alphaBetaSum * alphaBetaSum;
    if (abs(det) > 0.00001)
    {
        const float detRcp = rcp(det);
        blockMin = clamp(f16tof32(uint3(clamp(detRcp * (alphaTexelSum * betaSqSum - betaTexelSum * alphaBetaSum), 0.0, kHalfMax))),
            blockMinNonInset, blockMaxNonInset);
        blockMax = clamp(f16tof32(uint3(clamp(detRcp * (betaTexelSum * alphaSqSum - alphaTexelSum * alphaBetaSum), 0.0, kHalfMax))),
            blockMinNonInset, blockMaxNonInset);
    }
}

// 2 パーティション版の最小二乗(パーティション別に独立して解く)。
void OptimizeEndpointsP2(float3 texels[16], uint pattern, uint patternSelector, inout float3 blockMin, inout float3 blockMax)
{
    float3 blockDir = blockMax - blockMin;
    blockDir = blockDir / (blockDir.x + blockDir.y + blockDir.z);

    const float endPoint0Pos = float(f32tof16(dot(blockMin, blockDir)));
    const float endPoint1Pos = float(f32tof16(dot(blockMax, blockDir)));

    float3 alphaTexelSum = float3(0.0, 0.0, 0.0);
    float3 betaTexelSum = float3(0.0, 0.0, 0.0);
    float alphaBetaSum = 0.0;
    float alphaSqSum = 0.0;
    float betaSqSum = 0.0;

    for (int i = 0; i < 16; i++)
    {
        if (Pattern(pattern, uint(i)) == patternSelector)
        {
            const float texelPos = float(f32tof16(dot(texels[i], blockDir)));
            const uint texelIndex = ComputeIndex3(texelPos, endPoint0Pos, endPoint1Pos);

            const float beta = saturate(float(texelIndex) / 7.0);
            const float alpha = 1.0 - beta;

            const float3 texelF16 = float3(f32tof16(texels[i].xyz));
            alphaTexelSum += alpha * texelF16;
            betaTexelSum += beta * texelF16;
            alphaBetaSum += alpha * beta;
            alphaSqSum += alpha * alpha;
            betaSqSum += beta * beta;
        }
    }

    const float det = alphaSqSum * betaSqSum - alphaBetaSum * alphaBetaSum;
    if (abs(det) > 0.00001)
    {
        const float detRcp = rcp(det);
        blockMin = f16tof32(uint3(clamp(detRcp * (alphaTexelSum * betaSqSum - betaTexelSum * alphaBetaSum), 0.0, kHalfMax)));
        blockMax = f16tof32(uint3(clamp(detRcp * (betaTexelSum * alphaSqSum - alphaTexelSum * alphaBetaSum), 0.0, kHalfMax)));
    }
}

// mode 11(単一パーティション・端点 10bit・インデックス 4bit)でエンコードする。
void EncodeP1(inout uint4 block, inout float blockMSLE, float3 texels[16])
{
    // 端点 = RGB bbox の min/max。
    float3 blockMin = texels[0];
    float3 blockMax = texels[0];
    for (uint i = 1; i < 16; ++i)
    {
        blockMin = min(blockMin, texels[i]);
        blockMax = max(blockMax, texels[i]);
    }

    const float3 blockMinNonInset = blockMin;
    const float3 blockMaxNonInset = blockMax;
    InsetColorBBoxP1(texels, blockMin, blockMax);
    OptimizeEndpointsP1(texels, blockMin, blockMax, blockMinNonInset, blockMaxNonInset);

    float3 blockDir = blockMax - blockMin;
    blockDir = blockDir / (blockDir.x + blockDir.y + blockDir.z);

    float3 endpoint0 = Quantize10(blockMin);
    float3 endpoint1 = Quantize10(blockMax);
    float endPoint0Pos = float(f32tof16(dot(blockMin, blockDir)));
    float endPoint1Pos = float(f32tof16(dot(blockMax, blockDir)));

    // fixup texel(index0)の MSB が 0 になるよう端点をスワップ(BC6H の暗黙ビット節約)。
    const float fixupTexelPos = float(f32tof16(dot(texels[0], blockDir)));
    const uint fixupIndex = ComputeIndex4(fixupTexelPos, endPoint0Pos, endPoint1Pos);
    if (fixupIndex > 7)
    {
        const float tmpPos = endPoint0Pos; endPoint0Pos = endPoint1Pos; endPoint1Pos = tmpPos;
        const float3 tmpEp = endpoint0; endpoint0 = endpoint1; endpoint1 = tmpEp;
    }

    uint indices[16];
    for (uint i = 0; i < 16; ++i)
    {
        const float texelPos = float(f32tof16(dot(texels[i], blockDir)));
        indices[i] = ComputeIndex4(texelPos, endPoint0Pos, endPoint1Pos);
    }

    // 圧縮誤差(デコーダ再現で MSLE)。
    const float3 endpoint0Unq = Unquantize10(endpoint0);
    const float3 endpoint1Unq = Unquantize10(endpoint1);
    float msle = 0.0;
    for (uint i = 0; i < 16; ++i)
    {
        const float weight = floor((float(indices[i]) * 64.0) / 15.0 + 0.5);
        const float3 texelUnc = FinishUnquantize(endpoint0Unq, endpoint1Unq, weight);
        msle += CalcMSLE(texels[i], texelUnc);
    }

    // mode 11 のビットパッキング。
    blockMSLE = msle;
    block = uint4(0x03, 0, 0, 0);
    block.x |= uint(endpoint0.x) << 5;
    block.x |= uint(endpoint0.y) << 15;
    block.x |= uint(endpoint0.z) << 25;
    block.y |= uint(endpoint0.z) >> 7;
    block.y |= uint(endpoint1.x) << 3;
    block.y |= uint(endpoint1.y) << 13;
    block.y |= uint(endpoint1.z) << 23;
    block.z |= uint(endpoint1.z) >> 9;

    block.z |= indices[0] << 1;
    block.z |= indices[1] << 4;
    block.z |= indices[2] << 8;
    block.z |= indices[3] << 12;
    block.z |= indices[4] << 16;
    block.z |= indices[5] << 20;
    block.z |= indices[6] << 24;
    block.z |= indices[7] << 28;
    block.w |= indices[8] << 0;
    block.w |= indices[9] << 4;
    block.w |= indices[10] << 8;
    block.w |= indices[11] << 12;
    block.w |= indices[12] << 16;
    block.w |= indices[13] << 20;
    block.w |= indices[14] << 24;
    block.w |= indices[15] << 28;
}

float DistToLineSq(float3 pointOnLine, float3 lineDirection, float3 point)
{
    const float3 w = point - pointOnLine;
    const float3 x = w - dot(w, lineDirection) * lineDirection;
    return dot(x, x);
}

// パターンの良し悪し = 「2 本の線分(パーティション別 bbox 対角)への距離二乗和」。
float EvaluateP2Pattern(uint pattern, float3 texels[16])
{
    float3 p0BlockMin = float3(kHalfMax, kHalfMax, kHalfMax);
    float3 p0BlockMax = float3(0.0, 0.0, 0.0);
    float3 p1BlockMin = float3(kHalfMax, kHalfMax, kHalfMax);
    float3 p1BlockMax = float3(0.0, 0.0, 0.0);

    for (uint i = 0; i < 16; ++i)
    {
        if (Pattern(pattern, i) == 0)
        {
            p0BlockMin = min(p0BlockMin, texels[i]);
            p0BlockMax = max(p0BlockMax, texels[i]);
        }
        else
        {
            p1BlockMin = min(p1BlockMin, texels[i]);
            p1BlockMax = max(p1BlockMax, texels[i]);
        }
    }

    const float3 p0BlockDir = normalize(p0BlockMax - p0BlockMin);
    const float3 p1BlockDir = normalize(p1BlockMax - p1BlockMin);

    float sqDistanceFromLine = 0.0;
    for (uint i = 0; i < 16; ++i)
    {
        if (Pattern(pattern, i) == 0)
        {
            sqDistanceFromLine += DistToLineSq(p0BlockMin, p0BlockDir, texels[i]);
        }
        else
        {
            sqDistanceFromLine += DistToLineSq(p1BlockMin, p1BlockDir, texels[i]);
        }
    }
    return sqDistanceFromLine;
}

// 2 パーティションモード(7.6 / 9.5 デルタ端点)でエンコードし、mode 11 より良ければ差し替える。
void EncodeP2Pattern(inout uint4 block, inout float blockMSLE, uint pattern, float3 texels[16])
{
    float3 p0BlockMin = float3(kHalfMax, kHalfMax, kHalfMax);
    float3 p0BlockMax = float3(0.0, 0.0, 0.0);
    float3 p1BlockMin = float3(kHalfMax, kHalfMax, kHalfMax);
    float3 p1BlockMax = float3(0.0, 0.0, 0.0);

    for (uint i = 0; i < 16; ++i)
    {
        if (Pattern(pattern, i) == 0)
        {
            p0BlockMin = min(p0BlockMin, texels[i]);
            p0BlockMax = max(p0BlockMax, texels[i]);
        }
        else
        {
            p1BlockMin = min(p1BlockMin, texels[i]);
            p1BlockMax = max(p1BlockMax, texels[i]);
        }
    }

    OptimizeEndpointsP2(texels, pattern, 0, p0BlockMin, p0BlockMax);
    OptimizeEndpointsP2(texels, pattern, 1, p1BlockMin, p1BlockMax);

    float3 p0BlockDir = p0BlockMax - p0BlockMin;
    float3 p1BlockDir = p1BlockMax - p1BlockMin;
    p0BlockDir = p0BlockDir / (p0BlockDir.x + p0BlockDir.y + p0BlockDir.z);
    p1BlockDir = p1BlockDir / (p1BlockDir.x + p1BlockDir.y + p1BlockDir.z);

    float p0Endpoint0Pos = float(f32tof16(dot(p0BlockMin, p0BlockDir)));
    float p0Endpoint1Pos = float(f32tof16(dot(p0BlockMax, p0BlockDir)));
    float p1Endpoint0Pos = float(f32tof16(dot(p1BlockMin, p1BlockDir)));
    float p1Endpoint1Pos = float(f32tof16(dot(p1BlockMax, p1BlockDir)));

    const uint fixupID = PatternFixupID(pattern);
    const float p0FixupTexelPos = float(f32tof16(dot(texels[0], p0BlockDir)));
    const float p1FixupTexelPos = float(f32tof16(dot(texels[fixupID], p1BlockDir)));
    const uint p0FixupIndex = ComputeIndex3(p0FixupTexelPos, p0Endpoint0Pos, p0Endpoint1Pos);
    const uint p1FixupIndex = ComputeIndex3(p1FixupTexelPos, p1Endpoint0Pos, p1Endpoint1Pos);
    if (p0FixupIndex > 3)
    {
        const float tmpPos = p0Endpoint0Pos; p0Endpoint0Pos = p0Endpoint1Pos; p0Endpoint1Pos = tmpPos;
        const float3 tmpEp = p0BlockMin; p0BlockMin = p0BlockMax; p0BlockMax = tmpEp;
    }
    if (p1FixupIndex > 3)
    {
        const float tmpPos = p1Endpoint0Pos; p1Endpoint0Pos = p1Endpoint1Pos; p1Endpoint1Pos = tmpPos;
        const float3 tmpEp = p1BlockMin; p1BlockMin = p1BlockMax; p1BlockMax = tmpEp;
    }

    uint indices[16];
    for (uint i = 0; i < 16; ++i)
    {
        const float p0TexelPos = float(f32tof16(dot(texels[i], p0BlockDir)));
        const float p1TexelPos = float(f32tof16(dot(texels[i], p1BlockDir)));
        const uint p0Index = ComputeIndex3(p0TexelPos, p0Endpoint0Pos, p0Endpoint1Pos);
        const uint p1Index = ComputeIndex3(p1TexelPos, p1Endpoint0Pos, p1Endpoint1Pos);
        indices[i] = Pattern(pattern, i) == 0 ? p0Index : p1Index;
    }

    float3 endpoint760 = floor(Quantize7(p0BlockMin));
    float3 endpoint761 = floor(Quantize7(p0BlockMax));
    float3 endpoint762 = floor(Quantize7(p1BlockMin));
    float3 endpoint763 = floor(Quantize7(p1BlockMax));

    float3 endpoint950 = floor(Quantize9(p0BlockMin));
    float3 endpoint951 = floor(Quantize9(p0BlockMax));
    float3 endpoint952 = floor(Quantize9(p1BlockMin));
    float3 endpoint953 = floor(Quantize9(p1BlockMax));

    endpoint761 = endpoint761 - endpoint760;
    endpoint762 = endpoint762 - endpoint760;
    endpoint763 = endpoint763 - endpoint760;

    endpoint951 = endpoint951 - endpoint950;
    endpoint952 = endpoint952 - endpoint950;
    endpoint953 = endpoint953 - endpoint950;

    const float maxVal76 = 31.0; // 0x1F
    endpoint761 = clamp(endpoint761, -maxVal76, maxVal76);
    endpoint762 = clamp(endpoint762, -maxVal76, maxVal76);
    endpoint763 = clamp(endpoint763, -maxVal76, maxVal76);

    const float maxVal95 = 15.0; // 0xF
    endpoint951 = clamp(endpoint951, -maxVal95, maxVal95);
    endpoint952 = clamp(endpoint952, -maxVal95, maxVal95);
    endpoint953 = clamp(endpoint953, -maxVal95, maxVal95);

    const float3 endpoint760Unq = Unquantize7(endpoint760);
    const float3 endpoint761Unq = Unquantize7(endpoint760 + endpoint761);
    const float3 endpoint762Unq = Unquantize7(endpoint760 + endpoint762);
    const float3 endpoint763Unq = Unquantize7(endpoint760 + endpoint763);
    const float3 endpoint950Unq = Unquantize9(endpoint950);
    const float3 endpoint951Unq = Unquantize9(endpoint950 + endpoint951);
    const float3 endpoint952Unq = Unquantize9(endpoint950 + endpoint952);
    const float3 endpoint953Unq = Unquantize9(endpoint950 + endpoint953);

    float msle76 = 0.0;
    float msle95 = 0.0;
    for (uint i = 0; i < 16; ++i)
    {
        const uint paletteID = Pattern(pattern, i);

        const float3 tmp760Unq = paletteID == 0 ? endpoint760Unq : endpoint762Unq;
        const float3 tmp761Unq = paletteID == 0 ? endpoint761Unq : endpoint763Unq;
        const float3 tmp950Unq = paletteID == 0 ? endpoint950Unq : endpoint952Unq;
        const float3 tmp951Unq = paletteID == 0 ? endpoint951Unq : endpoint953Unq;

        const float weight = floor((float(indices[i]) * 64.0) / 7.0 + 0.5);
        const float3 texelUnc76 = FinishUnquantize(tmp760Unq, tmp761Unq, weight);
        const float3 texelUnc95 = FinishUnquantize(tmp950Unq, tmp951Unq, weight);

        msle76 += CalcMSLE(texels[i], texelUnc76);
        msle95 += CalcMSLE(texels[i], texelUnc95);
    }

    SignExtend(endpoint761, 0x1F, 0x20);
    SignExtend(endpoint762, 0x1F, 0x20);
    SignExtend(endpoint763, 0x1F, 0x20);

    SignExtend(endpoint951, 0xF, 0x10);
    SignExtend(endpoint952, 0xF, 0x10);
    SignExtend(endpoint953, 0xF, 0x10);

    const float p2MSLE = min(msle76, msle95);
    if (p2MSLE < blockMSLE)
    {
        blockMSLE = p2MSLE;
        block = uint4(0, 0, 0, 0);

        if (p2MSLE == msle76)
        {
            // mode 2(端点 7bit + デルタ 6bit)
            block.x = 0x1;
            block.x |= (uint(endpoint762.y) & 0x20) >> 3;
            block.x |= (uint(endpoint763.y) & 0x10) >> 1;
            block.x |= (uint(endpoint763.y) & 0x20) >> 1;
            block.x |= uint(endpoint760.x) << 5;
            block.x |= (uint(endpoint763.z) & 0x01) << 12;
            block.x |= (uint(endpoint763.z) & 0x02) << 12;
            block.x |= (uint(endpoint762.z) & 0x10) << 10;
            block.x |= uint(endpoint760.y) << 15;
            block.x |= (uint(endpoint762.z) & 0x20) << 17;
            block.x |= (uint(endpoint763.z) & 0x04) << 21;
            block.x |= (uint(endpoint762.y) & 0x10) << 20;
            block.x |= uint(endpoint760.z) << 25;
            block.y |= (uint(endpoint763.z) & 0x08) >> 3;
            block.y |= (uint(endpoint763.z) & 0x20) >> 4;
            block.y |= (uint(endpoint763.z) & 0x10) >> 2;
            block.y |= uint(endpoint761.x) << 3;
            block.y |= (uint(endpoint762.y) & 0x0F) << 9;
            block.y |= uint(endpoint761.y) << 13;
            block.y |= (uint(endpoint763.y) & 0x0F) << 19;
            block.y |= uint(endpoint761.z) << 23;
            block.y |= (uint(endpoint762.z) & 0x07) << 29;
            block.z |= (uint(endpoint762.z) & 0x08) >> 3;
            block.z |= uint(endpoint762.x) << 1;
            block.z |= uint(endpoint763.x) << 7;
        }
        else
        {
            // mode 6(端点 9bit + デルタ 5bit)
            block.x = 0xE;
            block.x |= uint(endpoint950.x) << 5;
            block.x |= (uint(endpoint952.z) & 0x10) << 10;
            block.x |= uint(endpoint950.y) << 15;
            block.x |= (uint(endpoint952.y) & 0x10) << 20;
            block.x |= uint(endpoint950.z) << 25;
            block.y |= uint(endpoint950.z) >> 7;
            block.y |= (uint(endpoint953.z) & 0x10) >> 2;
            block.y |= uint(endpoint951.x) << 3;
            block.y |= (uint(endpoint953.y) & 0x10) << 4;
            block.y |= (uint(endpoint952.y) & 0x0F) << 9;
            block.y |= uint(endpoint951.y) << 13;
            block.y |= (uint(endpoint953.z) & 0x01) << 18;
            block.y |= (uint(endpoint953.y) & 0x0F) << 19;
            block.y |= uint(endpoint951.z) << 23;
            block.y |= (uint(endpoint953.z) & 0x02) << 27;
            block.y |= uint(endpoint952.z) << 29;
            block.z |= (uint(endpoint952.z) & 0x08) >> 3;
            block.z |= uint(endpoint952.x) << 1;
            block.z |= (uint(endpoint953.z) & 0x04) << 4;
            block.z |= uint(endpoint953.x) << 7;
            block.z |= (uint(endpoint953.z) & 0x08) << 9;
        }

        block.z |= pattern << 13;
        const uint blockFixupID = PatternFixupID(pattern);
        if (blockFixupID == 15)
        {
            block.z |= indices[0] << 18;
            block.z |= indices[1] << 20;
            block.z |= indices[2] << 23;
            block.z |= indices[3] << 26;
            block.z |= indices[4] << 29;
            block.w |= indices[5] << 0;
            block.w |= indices[6] << 3;
            block.w |= indices[7] << 6;
            block.w |= indices[8] << 9;
            block.w |= indices[9] << 12;
            block.w |= indices[10] << 15;
            block.w |= indices[11] << 18;
            block.w |= indices[12] << 21;
            block.w |= indices[13] << 24;
            block.w |= indices[14] << 27;
            block.w |= indices[15] << 30;
        }
        else if (blockFixupID == 2)
        {
            block.z |= indices[0] << 18;
            block.z |= indices[1] << 20;
            block.z |= indices[2] << 23;
            block.z |= indices[3] << 25;
            block.z |= indices[4] << 28;
            block.z |= indices[5] << 31;
            block.w |= indices[5] >> 1;
            block.w |= indices[6] << 2;
            block.w |= indices[7] << 5;
            block.w |= indices[8] << 8;
            block.w |= indices[9] << 11;
            block.w |= indices[10] << 14;
            block.w |= indices[11] << 17;
            block.w |= indices[12] << 20;
            block.w |= indices[13] << 23;
            block.w |= indices[14] << 26;
            block.w |= indices[15] << 29;
        }
        else
        {
            block.z |= indices[0] << 18;
            block.z |= indices[1] << 20;
            block.z |= indices[2] << 23;
            block.z |= indices[3] << 26;
            block.z |= indices[4] << 29;
            block.w |= indices[5] << 0;
            block.w |= indices[6] << 3;
            block.w |= indices[7] << 6;
            block.w |= indices[8] << 9;
            block.w |= indices[9] << 11;
            block.w |= indices[10] << 14;
            block.w |= indices[11] << 17;
            block.w |= indices[12] << 20;
            block.w |= indices[13] << 23;
            block.w |= indices[14] << 26;
            block.w |= indices[15] << 29;
        }
    }
}

// テスト/検証用: Texture2DArray の 1 面を float4 のまま raw バッファへダンプする(BC6H SRV の Load は
// ハードウェアデコード済みの値を返す = 圧縮往復の CPU 比較に使う。RGBA16F ソースにも同じ entry を使う)。
struct Bc6hDumpConstants
{
    uint sourceSrv;   // Texture2DArray<float4>(BC6H でも RGBA16F でもよい)
    uint outputUav;   // raw: float4 × sizePerSide²
    uint sizePerSide;
    uint face;
};
ConstantBuffer<Bc6hDumpConstants> gBc6hDump : register(b2);

[numthreads(8, 8, 1)]
[shader("compute")]
void CsBc6hDump(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 coord = dispatchThreadId.xy;
    if (any(coord >= gBc6hDump.sizePerSide))
    {
        return;
    }
    Texture2DArray<float4> source = (DescriptorHandle<Texture2DArray<float4>>)gBc6hDump.sourceSrv;
    RWByteAddressBuffer output = (DescriptorHandle<RWByteAddressBuffer>)gBc6hDump.outputUav;
    const float4 value = source.Load(int4(int2(coord), int(gBc6hDump.face), 0));
    const uint offset = (coord.y * gBc6hDump.sizePerSide + coord.x) * 16;
    output.Store4(offset, uint4(asuint(value.x), asuint(value.y), asuint(value.z), asuint(value.w)));
}

// 1 スレッド = 1 ブロック(4×4 texel)。Z = キューブ面(6)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsBc6hCompress(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const uint2 blockCoord = dispatchThreadId.xy;
    const uint face = dispatchThreadId.z;
    if (any(blockCoord >= gBc6hCompress.blocksPerSide))
    {
        return;
    }

    Texture2DArray<float4> source = (DescriptorHandle<Texture2DArray<float4>>)gBc6hCompress.sourceSrv;
    RWTexture2DArray<uint4> blocks = (DescriptorHandle<RWTexture2DArray<uint4>>)gBc6hCompress.blocksUav;

    // 4×4 ブロックの texel を行優先で収集(BC6H の texel 順)。BC6H UF16 は負値を持てないためクランプ。
    float3 texels[16];
    const uint2 base = blockCoord * 4;
    for (uint y = 0; y < 4; ++y)
    {
        for (uint x = 0; x < 4; ++x)
        {
            const float3 value = source.Load(int4(int2(base + uint2(x, y)), int(face), 0)).rgb;
            texels[y * 4 + x] = clamp(value, 0.0, kHalfMax);
        }
    }

    uint4 block = uint4(0, 0, 0, 0);
    float blockMSLE = 0.0;
    EncodeP1(block, blockMSLE, texels);

    if (gBc6hCompress.encodeP2 != 0)
    {
        // ブロックに最適な 2 パーティションパターンを 1 つ選び、それだけエンコードして比較する。
        float bestScore = EvaluateP2Pattern(0, texels);
        uint bestPattern = 0;
        for (uint patternIndex = 1; patternIndex < kPatternCount; ++patternIndex)
        {
            const float score = EvaluateP2Pattern(patternIndex, texels);
            if (score < bestScore)
            {
                bestPattern = patternIndex;
                bestScore = score;
            }
        }
        EncodeP2Pattern(block, blockMSLE, bestPattern, texels);
    }

    blocks[uint3(blockCoord, face)] = block;
}
