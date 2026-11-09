<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで FidelityFX SDK のコードを参考にした箇所(// @thirdparty Begin - FidelityFX-SDK 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>FidelityFX-SDK</Name>
  <Location>Engine/Shaders/Private/ZnShaders/Shading/</Location>
  <Function>スクリーン空間の Hi-Z 走査の本体(SSR と水面が共有。Docs/Design/RenderPipeline.md §2-1-n。2026-11-09 に Zen 版から置き換え)。AMD FidelityFX SDK v1.1.4 の SSSR の階層走査(sdk/include/FidelityFX/gpu/sssr/ffx_sssr_intersect.h の FFX_SSSR_InitialAdvanceRay / FFX_SSSR_AdvanceRay / FFX_SSSR_HierarchicalRaymarch)を Slang へ移し、Zen の深度ピラミッド(mip0 = 半解像度)への写像・mip 上限・終わり方の分類を足したもの。ヒットの最終判定は Zen のものを使う。</Function>
  <Files>
    <File>HiZTrace.slang</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright (C) 2024 Advanced Micro Devices, Inc.</Copyright>
  <LicenseText>Engine/Shaders/Private/Passes/SsrDenoise.slang の @thirdparty ブロックに許諾文の全文を保持(元の全文は SDK の LICENSE.txt)</LicenseText>
</TpsData>
