<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで Houdini Development Kit のサンプル alligator.C を参考にした箇所(// @thirdparty Begin - HdkAlligatorSample 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>HdkAlligatorSample</Name>
  <Location>Engine/Shaders/Private/ZnShaders/VolumetricClouds/</Location>
  <Function>雲の 3D ノイズ(NoiseSet 1 = Nubis の 2023 年の講演のノイズ)の Alligator ノイズ 1 段ぶん。講演資料 [2023 p94] がリンクしている Houdini Development Kit のサンプル alligator.C(https://www.sidefx.com/docs/hdk/alligator_2alligator_8_c-example.html)のアルゴリズム(セルごとに 1 点、点の乱数 × smoothstep(1 - 距離)、最大 − 2 番目)を Slang で書き直した。乱数とタイルの折り返しは Zen のもの。</Function>
  <Files>
    <File>NoiseGen.slang</File>
  </Files>
  <License>HDK サンプルの再配布条件(BSD 系の 2 条項)。元のコメントは、Alligator Noise を Creative Commons Attribution-ShareAlike 4.0 International License(http://creativecommons.org/licenses/by-sa/4.0/)で許諾するとも書いている</License>
  <Copyright>Copyright (c) 2026 Side Effects Software Inc. All rights reserved.</Copyright>
  <LicenseText>NoiseGen.slang の @thirdparty ブロックに再配布条件の全文を保持(元の全文は上の URL のサンプルの冒頭)</LicenseText>
</TpsData>
