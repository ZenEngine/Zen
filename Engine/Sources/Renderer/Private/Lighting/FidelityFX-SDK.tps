<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで FidelityFX SDK のコードを参考にした箇所(// @thirdparty Begin - FidelityFX-SDK 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>FidelityFX-SDK</Name>
  <Location>Engine/Sources/Renderer/Private/Lighting/</Location>
  <Function>SSR のレイ生成のブルーノイズ(Docs/Design/RenderPipeline.md §2-1-n・r.SSR.BlueNoise)。AMD FidelityFX SDK v1.1.4 の SSSR のブルーノイズの表(sdk/src/components/sssr/samplerBlueNoiseErrorDistribution_128x128_OptimizedFor_2d2d2d2d_1spp.cpp。Eric Heitz の SIGGRAPH 2019 Talk の標本器)から、ffx_sssr_prepare_blue_noise_texture.h が毎フレーム計算する基底値(標本 0・次元 0 と 1)を 128×128 × 2 の 8 bit に前計算して埋め込んだもの。</Function>
  <Files>
    <File>SsrBlueNoiseTable.cpp</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright (C) 2024 Advanced Micro Devices, Inc.</Copyright>
  <LicenseText>Engine/Shaders/Private/Passes/SsrDenoise.slang の @thirdparty ブロックに許諾文の全文を保持(元の全文は SDK の LICENSE.txt)</LicenseText>
</TpsData>
