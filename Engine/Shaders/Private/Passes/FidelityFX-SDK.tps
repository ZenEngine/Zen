<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで FidelityFX SDK のコードを参考にした箇所(// @thirdparty Begin - FidelityFX-SDK 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>FidelityFX-SDK</Name>
  <Location>Engine/Shaders/Private/Passes/</Location>
  <Function>SSR の denoiser(Docs/Design/RenderPipeline.md §2-1-m・r.SSR.Denoiser 1)。AMD FidelityFX SDK v1.1.4 の反射 denoiser(sdk/include/FidelityFX/gpu/denoiser/ffx_denoiser_reflections_{common,reproject,prefilter,resolve_temporal,config}.h)から、履歴の再投影の選択(反射面 / 交点の視差)・ディスオクルージョンの重み・分散と標本数・8×8 の平均放射輝度・法線 / 深度 / 放射輝度の差で重みを付けた 15 タップの空間フィルタ・履歴の箱クリップとテンポラル蓄積の構成と定数を Slang へ移した。</Function>
  <Files>
    <File>SsrDenoise.slang</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright (C) 2024 Advanced Micro Devices, Inc.</Copyright>
  <LicenseText>SsrDenoise.slang の @thirdparty ブロックに許諾文の全文を保持(元の全文は SDK の LICENSE.txt)</LicenseText>
</TpsData>
