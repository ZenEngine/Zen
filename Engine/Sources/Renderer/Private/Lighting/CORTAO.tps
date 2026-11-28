<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで CORTAO のコードを参考にした箇所(// @thirdparty Begin - CORTAO 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>CORTAO</Name>
  <Location>Engine/Sources/Renderer/Private/Lighting/</Location>
  <Function>SSAO の 2 つ目の手法(r.SSAO.Method 1。円形の遮蔽物に対する画面空間レイトレースの遮蔽率)の CPU 側。CORTAO Reference Implementation v1.0.3(Daniel Isheden)の src/CORTAOParameters.h の定数の計算を Zen の行列へ合わせて移植したものと、配布物の遮蔽 LUT(tables/occluder/24x24x16x16_R16_UINT.bin)をそのまま埋め込んだもの。</Function>
  <Files>
    <File>CircularOccluderAoPass.cpp</File>
    <File>SsaoOccluderRayTable.cpp</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright (c) 2026 Daniel Isheden</Copyright>
  <LicenseText>Engine/Shaders/Private/ZnShaders/PostProcess/SsaoCircularOccluder.slang の @thirdparty ブロックに許諾文の全文を保持</LicenseText>
</TpsData>
