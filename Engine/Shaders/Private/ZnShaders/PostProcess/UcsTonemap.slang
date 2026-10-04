// UCS トーンマップ(r.Tonemap 3)。チャンネルごとのカーブ(色相が少しねじれる)と、均等色空間 ICtCp で
// 明るさに応じて彩度を落とした色を混ぜる。SDR と HDR で中間調の絶対輝度を揃え、HDR ではピークだけを伸ばす。
// 入出力 = リニア Rec.2020・1.0 = 100 nits(表示リニアの基準。Core.Color の kDisplayReferenceNits)。
// パラメータ(カーブの係数・彩度フェードの基準)は CPU(Renderer/Private/Post/UcsToneMapping.cpp)が出力ごとに
// 計算して渡す。CPU 版が同じ式の参照実装で、RendererTests/UcsToneMappingTest が両者と元実装の値を照合する。
// 設計 = Docs/Design/HdrOutput.md §4。
module "ZnShaders.PostProcess.UcsTonemap";

import ZnShaders.Core.Color; // PqToNits(PQ の EOTF の正典)

// CPU が詰めるパラメータ(UcsToneMapping.h の UcsToneMappingParams と同じ並び。16B 単位)。
public struct UcsTonemapParams
{
    public float peak;          // 出力のピーク(1.0 = 100 nits の単位)
    public float midPoint;      // トゥとリニア区間の境
    public float linearSection; // リニア区間の終わり(peak 比)
    public float toeStrength;   // トゥの指数
    public float kA;            // ショルダー: kA + kB * exp(x * kC)
    public float kB;
    public float kC;
    public float blendRatio;    // UCS 側の混合比
    public float fadeStart;     // 彩度フェード(明るさ / ピークの明るさ)の開始
    public float fadeEnd;       // 同 終了
    public float peakUcsI;      // ピーク白の ICtCp の I
    public float outputScale;   // 出力倍率(SDR = 100 / SDR 紙白、HDR = 1)
};

// @thirdparty Begin - gt7_tone_mapping
// カーブ(収束するショルダー付き)・ST 2084 の符号化・ICtCp 変換・混合の手順は Polyphony Digital が
// SIGGRAPH 2025 の Physically Based Shading コースで公開したサンプル実装(gt7_tone_mapping.cpp 1.0)を移植した。
// 変更点: Slang へ移植、ICtCp のみ(Jzazbz は未移植)、負の入力は 0 に寄せる(元実装は NaN になる)、
// パラメータは CPU が計算して渡す。
//
// MIT License
//
// Copyright (c) 2025 Polyphony Digital Inc.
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

float UcsSmoothStep(float x, float edge0, float edge1)
{
    const float t = (x - edge0) / (edge1 - edge0);
    if (x < edge0) { return 0.0; }
    if (x > edge1) { return 1.0; }
    return t * t * (3.0 - 2.0 * t);
}

float UcsCurve(float x, UcsTonemapParams p)
{
    if (x < 0.0) { return 0.0; }
    const float weightLinear = UcsSmoothStep(x, 0.0, p.midPoint);
    const float weightToe = 1.0 - weightLinear;
    const float shoulder = p.kA + p.kB * exp(x * p.kC);
    if (x < p.linearSection * p.peak)
    {
        const float toeMapped = p.midPoint * pow(x / p.midPoint, p.toeStrength);
        return weightToe * toeMapped + weightLinear * x;
    }
    return shoulder;
}

// PQ の逆 EOTF(1.0 = 100 nits の値 → 信号)。元実装どおり 10000 nits を超えても飽和させない
// (正典の NitsToPq は飽和させる = 明るい入力で ICtCp の I が変わるので、ここだけは別の式を持つ)。
float UcsInversePq(float v)
{
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    const float y = v * 100.0 / 10000.0;
    const float ym = pow(y, m1);
    return exp2(m2 * (log2(c1 + c2 * ym) - log2(1.0 + c3 * ym)));
}


// リニア Rec.2020 → ICtCp(ITU-T T.302)。
public float3 UcsRgbToICtCp(float3 rgb)
{
    const float l = (rgb.r * 1688.0 + rgb.g * 2146.0 + rgb.b * 262.0) / 4096.0;
    const float m = (rgb.r * 683.0 + rgb.g * 2951.0 + rgb.b * 462.0) / 4096.0;
    const float s = (rgb.r * 99.0 + rgb.g * 309.0 + rgb.b * 3688.0) / 4096.0;
    const float lPq = UcsInversePq(l);
    const float mPq = UcsInversePq(m);
    const float sPq = UcsInversePq(s);
    return float3(
        (2048.0 * lPq + 2048.0 * mPq) / 4096.0,
        (6610.0 * lPq - 13613.0 * mPq + 7003.0 * sPq) / 4096.0,
        (17933.0 * lPq - 17390.0 * mPq - 543.0 * sPq) / 4096.0);
}

// ICtCp → リニア Rec.2020(負は 0)。
float3 UcsICtCpToRgb(float3 ictcp)
{
    const float l = ictcp.x + 0.00860904 * ictcp.y + 0.11103 * ictcp.z;
    const float m = ictcp.x - 0.00860904 * ictcp.y - 0.11103 * ictcp.z;
    const float s = ictcp.x + 0.560031 * ictcp.y - 0.320627 * ictcp.z;
    // PQ の EOTF(信号は [0,1] に飽和)→ 1.0 = 100 nits の値。
    const float3 lms = PqToNits(float3(l, m, s)) / kDisplayReferenceNits;
    const float lLin = lms.x;
    const float mLin = lms.y;
    const float sLin = lms.z;
    return float3(
        max(3.43661 * lLin - 2.50645 * mLin + 0.0698454 * sLin, 0.0),
        max(-0.79133 * lLin + 1.9836 * mLin - 0.192271 * sLin, 0.0),
        max(-0.0259499 * lLin - 0.0989137 * mLin + 1.12486 * sLin, 0.0));
}

// リニア Rec.2020(1.0 = 100 nits)→ トーンマップ後のリニア Rec.2020(同単位 × outputScale)。
public float3 UcsTonemap(float3 rgb2020, UcsTonemapParams p)
{
    const float3 rgb = max(rgb2020, 0.0);
    const float3 ucs = UcsRgbToICtCp(rgb);
    const float3 skewed = float3(UcsCurve(rgb.r, p), UcsCurve(rgb.g, p), UcsCurve(rgb.b, p));
    const float3 skewedUcs = UcsRgbToICtCp(skewed);
    const float chromaScale = 1.0 - UcsSmoothStep(ucs.x / p.peakUcsI, p.fadeStart, p.fadeEnd);
    const float3 scaledRgb = UcsICtCpToRgb(float3(skewedUcs.x, ucs.y * chromaScale, ucs.z * chromaScale));
    const float3 blended = (1.0 - p.blendRatio) * skewed + p.blendRatio * scaledRgb;
    return p.outputScale * min(blended, p.peak);
}
// @thirdparty End - gt7_tone_mapping
