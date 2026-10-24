<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで agfx のコードを参考にした箇所(ソース中の // @thirdparty Begin - agfx 〜 End で囲んだ範囲)の記録。 -->
<!-- agfx のシェーダ本体は参照しておらず、テストの記述と golden の画素から場面を組み直している。 -->
<TpsData>
  <Name>agfx</Name>
  <Location>Engine/Sources/RhiTests/Shaders/</Location>
  <Function>golden 照合テストの場面(形状・色・定数)を、agfx の src/agfx/agfx_tests/tests と data/tests/golden を参考に組み直した。</Function>
  <Files>
    <File>Aliasing.slang</File>
    <File>Blend.slang</File>
    <File>ComputeGolden.slang</File>
    <File>ComputeGoldenBuffer.slang</File>
    <File>Depth.slang</File>
    <File>Indirect.slang</File>
    <File>MeshDraw.slang</File>
    <File>Mrt.slang</File>
    <File>PassActions.slang</File>
    <File>Pipeline.slang</File>
    <File>Raster.slang</File>
    <File>RasterIndexed.slang</File>
    <File>RasterParams.slang</File>
    <File>RayQueryGolden.slang</File>
    <File>SampleGolden.slang</File>
    <File>SceneCommon.slang</File>
    <File>StartInstance.slang</File>
    <File>TwoTriangles.slang</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright 2026 Amélie Heinrich</Copyright>
  <LicenseText>Engine/Sources/RhiTests/Golden/LICENSE</LicenseText>
</TpsData>
