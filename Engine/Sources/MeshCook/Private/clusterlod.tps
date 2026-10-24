<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで meshoptimizer の demo/clusterlod.h を参考にした箇所(// @thirdparty Begin - meshoptimizer clusterlod 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>meshoptimizer clusterlod</Name>
  <Location>Engine/Sources/MeshCook/Private/</Location>
  <Function>メッシュレットの階層カリングの木(DAG の段ごとにグループを葉とし、meshopt_spatialClusterPoints で 8 個ずつまとめて 1 段ずつ上へ積む森。meshoptimizer 1.2 の demo/clusterlod.h の clodBuildHierarchy。Docs/Design/MeshletHierarchyCull.md)と、クラスタ LOD の cook の品質(簡約誤差の辺の長さによる上限・簡約が止まったときの sloppy 簡約への退避・クラスタ分割。同 clusterlod.h の simplify / simplifyFallback / clodBuild。Docs/Design/MeshletCookQuality.md)。</Function>
  <Files>
    <File>BuildMeshlets.cpp</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright (c) 2016-2026 Arseny Kapoulkine</Copyright>
  <LicenseText>Engine/Sources/MeshCook/Private/clusterlod.LICENSE.txt(MIT License の全文。meshoptimizer の LICENSE.md の複製)</LicenseText>
</TpsData>
