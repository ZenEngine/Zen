<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで gt7_tone_mapping のコードを参考にした箇所(// @thirdparty Begin - gt7_tone_mapping 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>gt7_tone_mapping</Name>
  <Location>Engine/Sources/Renderer/Private/Post/</Location>
  <Function>UCS トーンマップ(r.Tonemap 3)の CPU 参照実装とパラメータ生成。カーブ・ST 2084 の符号化・ICtCp 変換・混合の手順と既定値を、SIGGRAPH 2025 Physically Based Shading コースの補足資料 gt7_tone_mapping.cpp 1.0(https://blog.selfshadow.com/publications/s2025-shading-course/pdi/supplemental/gt7_tone_mapping.cpp)から移植した。</Function>
  <Files>
    <File>UcsToneMapping.cpp</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright (c) 2025 Polyphony Digital Inc.</Copyright>
  <LicenseText>UcsToneMapping.cpp の @thirdparty ブロック冒頭に許諾文の全文を保持</LicenseText>
</TpsData>
