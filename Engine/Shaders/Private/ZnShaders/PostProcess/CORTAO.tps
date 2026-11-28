<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで CORTAO のコードを参考にした箇所(// @thirdparty Begin - CORTAO 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>CORTAO</Name>
  <Location>Engine/Shaders/Private/ZnShaders/PostProcess/</Location>
  <Function>SSAO の 2 つ目の手法(r.SSAO.Method 1。円形の遮蔽物に対する画面空間レイトレースの遮蔽率)の GPU 実装。CORTAO Reference Implementation v1.0.3(Daniel Isheden)の src/shaders/CORTAOBase.h・CORTAOPrepass.h・CORTAOMainPass.h・CORTAOFilterPass.h(HLSL・透視投影・遮蔽率のみ)を Slang へ移植した。</Function>
  <Files>
    <File>SsaoCircularOccluder.slang</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright (c) 2026 Daniel Isheden</Copyright>
  <LicenseText>SsaoCircularOccluder.slang の @thirdparty ブロックに許諾文の全文を保持</LicenseText>
</TpsData>
