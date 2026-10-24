// SPDX-FileCopyrightText: Copyright (c) 2010-2011 NVIDIA CORPORATION (FXAA 3.11 by Timothy Lottes)
// SPDX-FileCopyrightText: Copyright (c) 2000-2018 Morgan McGuire (G3D patches, BSD License)
// SPDX-License-Identifier: BSD-3-Clause
//
// FXAA(FXAA3 CONSOLE + G3D パッチ版)。Filament の materials/antiAliasing/fxaa からの Slang 移植。
// トーンマップ後の LDR(sRGB 符号化)へ掛ける。luma は**入力 RGB から自前で計算する**(Rec.601 の知覚 luma。
// green-as-luma より高品質)= 前段(Tonemap)の α に依存しない → Tonemap を差し替えても FXAA の入力契約は「LDR sRGB の RGB」だけ。
// サンプラはバイリニア+クランプ必須(s2 = LinearClamp)。

import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.Color; // LumaRec601(正典)

// パス定数(b2)。C++ は生成ミラー(.g.h の gFxaaConstantsCB)を充填し SetPassConstants で供給する。
struct FxaaPassConstants
{
    uint colorIndex;   // トーンマップ済みの色の SRV(SDR = sRGB 符号化の LDR / HDR = 表示リニア。α は使わない)
    float texelSizeX;  // 1 / 出力幅
    float texelSizeY;  // 1 / 出力高さ
    float hdrLumaScale; // 0 = SDR 入力。> 0 = HDR 入力(表示リニア × これ = 紙白 1.0)を sRGB 符号化してから luma を取る
};
ConstantBuffer<FxaaPassConstants> gFxaaConstants : register(b2);

SamplerState gFxaaLinearClampSampler : register(s2);

[shader("vertex")]
FullscreenVsOut VsFxaa(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

// Filament 準拠の調整値(G3D_FXAA_PATCHES = 1)。
static const float kEdgeSharpness = 8.0;    // 8 = シャープ(既定) / 4 = ソフト
static const float kEdgeThreshold = 0.08;   // G3D パッチ版の既定(オリジナルは 0.125)
static const float kEdgeThresholdMin = 0.04; // 暗部の処理トリム(小さいほど暗部のエイリアスが減り遅い)
static const float kMediumpFltMin = 0.00006103515625; // 2^-14(dir 正規化の 0 除算ガード)

float FxaaLuma(float4 rgba)
{
    // Rec.601 の知覚 luma(sRGB 符号化値のまま = FXAA の想定どおり)。タップごとに 1 dot(旧: Tonemap が α へ事前計算)。
    // HDR 入力(HdrOutput.md §5)は紙白を 1.0 にして sRGB 符号化した値で測る = 閾値は SDR と同じ感度、紙白より明るい所は飽和。
    if (gFxaaConstants.hdrLumaScale > 0.0)
    {
        return LumaRec601(LinearToSrgb(saturate(rgba.rgb * gFxaaConstants.hdrLumaScale)));
    }
    return LumaRec601(rgba.rgb);
}

float4 FxaaTexTop(Texture2D<float4> tex, float2 uv)
{
    return tex.SampleLevel(gFxaaLinearClampSampler, uv, 0);
}

// FXAA3 CONSOLE 本体(G3D パッチ込み)。pos = ピクセル中心 uv、posPos = {xy: 左上コーナー, zw: 右下コーナー}。
float4 Fxaa(float2 pos, float4 posPos, Texture2D<float4> tex, float2 rcpFrameOpt, float2 rcpFrameOpt2)
{
    // 四隅の luma。
    const float lumaNw = FxaaLuma(FxaaTexTop(tex, posPos.xy));
    const float lumaSw = FxaaLuma(FxaaTexTop(tex, posPos.xw));
    const float lumaNe = FxaaLuma(FxaaTexTop(tex, posPos.zy));
    const float lumaSe = FxaaLuma(FxaaTexTop(tex, posPos.zw));

    // 中心の RGB + luma。
    const float4 rgbyM = FxaaTexTop(tex, pos);
    const float lumaM = FxaaLuma(rgbyM);

    // 四隅の最大/最小 luma。
    const float lumaMaxNwSw = max(lumaNw, lumaSw);
    const float lumaMinNwSw = min(lumaNw, lumaSw);
    const float lumaMaxNeSe = max(lumaNe, lumaSe);
    const float lumaMinNeSe = min(lumaNe, lumaSe);
    const float lumaMax = max(lumaMaxNeSe, lumaMaxNwSw);
    const float lumaMin = min(lumaMinNeSe, lumaMinNwSw);

    // エッジ判定の閾値(3x3 近傍のレンジがこれ未満なら AA 不要)。
    const float lumaMaxScaled = lumaMax * kEdgeThreshold;
    const float lumaMinM = min(lumaMin, lumaM);
    const float lumaMaxScaledClamped = max(kEdgeThresholdMin, lumaMaxScaled);
    const float lumaMaxM = max(lumaMax, lumaM);
    const float lumaMaxSubMinM = lumaMaxM - lumaMinM;
    if (lumaMaxSubMinM < lumaMaxScaledClamped)
    {
        return rgbyM;
    }

    // 対角勾配からエッジの接線方向を求める。
    const float dirSwMinusNe = lumaSw - lumaNe;
    const float dirSeMinusNw = lumaSe - lumaNw;
    const float2 dir = float2(
        dirSwMinusNe + dirSeMinusNw,  // == (SW+SE) - (NE+NW) ≈ S - N
        dirSwMinusNe - dirSeMinusNw); // == (SW+NW) - (SE+NE) ≈ W - E

    const float dirLength = length(dir);
    if (dirLength < kMediumpFltMin)
    {
        return rgbyM;
    }
    const float2 dir1 = dir / dirLength;

    // 接線方向へ ±1 テクセルの 2 タップ。
    const float4 rgbyN1 = FxaaTexTop(tex, pos - dir1 * rcpFrameOpt);
    const float4 rgbyP1 = FxaaTexTop(tex, pos + dir1 * rcpFrameOpt);

    // G3D パッチ: 追加の 2 タップは luma コントラストに応じて距離(ぼかし量)を伸ばす(最大 3 テクセル)。
    const float dirAbsMinTimesC = max(abs(dir1.x), abs(dir1.y)) * kEdgeSharpness * 0.015;
    const float2 dir2 = dir1 * min(lumaMaxSubMinM / dirAbsMinTimesC, 3.0);
    const float4 rgbyN2 = FxaaTexTop(tex, pos - dir2 * rcpFrameOpt2);
    const float4 rgbyP2 = FxaaTexTop(tex, pos + dir2 * rcpFrameOpt2);

    // 2 タップ平均(×2)と 4 タップ平均。
    const float4 rgbyA = rgbyN1 + rgbyP1;
    float4 rgbyB = ((rgbyN2 + rgbyP2) * 0.25) + (rgbyA * 0.25);

    // 4 タップ平均が近傍レンジ外なら 2 タップへ戻す(オブジェクト境界のリンギング/にじみ抑制)。
    if (FxaaLuma(rgbyB) < lumaMin || FxaaLuma(rgbyB) > lumaMax)
    {
        rgbyB.xyz = rgbyA.xyz * 0.5;
    }

    // G3D パッチ: 原色を 25% 残して細線の消失と過剰なぼかしを防ぐ。
    return lerp(rgbyB, rgbyM, 0.25);
}

[shader("pixel")]
float4 PsFxaa(FullscreenVsOut input) : SV_Target0
{
    DescriptorHandle<Texture2D<float4>> colorHandle = (DescriptorHandle<Texture2D<float4>>)gFxaaConstants.colorIndex;
    Texture2D<float4> color = colorHandle;

    const float2 texelSize = float2(gFxaaConstants.texelSizeX, gFxaaConstants.texelSizeY);
    const float2 texelCenter = input.position.xy * texelSize; // SV_Position はピクセル中心(+0.5)済み
    const float4 posPos = float4(texelCenter - texelSize * 0.5, texelCenter + texelSize * 0.5);

    // Filament と同じ係数: rcpFrameOpt = texelSize、rcpFrameOpt2 = 2 * texelSize。
    const float4 result = Fxaa(texelCenter, posPos, color, texelSize, 2.0 * texelSize);
    return float4(result.rgb, 1.0);
}
