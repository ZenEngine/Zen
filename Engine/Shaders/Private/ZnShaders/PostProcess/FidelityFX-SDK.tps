<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで FidelityFX SDK のコードを参考にした箇所(// @thirdparty Begin - FidelityFX-SDK 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>FidelityFX-SDK</Name>
  <Location>Engine/Shaders/Private/ZnShaders/PostProcess/</Location>
  <Function>既定の TAA(Docs/Design/TemporalAntiAliasing.md)の部品。AMD FidelityFX SDK v1.1.4 の FSR 3.1 アップスケーラ(sdk/include/FidelityFX/gpu/fsr3upscaler/ と fsr1/ffx_fsr1.h)から、前フレームの深度の再構成によるディスオクルージョン・蓄積カウンタ・Lanczos-2 の近似・YCoCg と可逆トーンマップ・楕円体のクリップと履歴の重み・RCAS の式を Slang へ移した。</Function>
  <Files>
    <File>TemporalAntiAliasing.slang</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright (C) 2024 Advanced Micro Devices, Inc.</Copyright>
  <LicenseText>TemporalAntiAliasing.slang の @thirdparty ブロックに許諾文の全文を保持(元の全文は SDK の sdk/LICENSE.txt)</LicenseText>
</TpsData>
