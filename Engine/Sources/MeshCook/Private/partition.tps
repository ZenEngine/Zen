<?xml version="1.0" encoding="utf-8"?>
<!-- このフォルダで meshoptimizer の src/partition.cpp を基にした箇所(// @thirdparty Begin - meshoptimizer partition 〜 End で囲んだ範囲)の記録。 -->
<TpsData>
  <Name>meshoptimizer partition</Name>
  <Location>Engine/Sources/MeshCook/Private/</Location>
  <Function>クラスタ LOD のグループ化(meshopt_partitionClusters の併合アルゴリズム)に、頂点ごとの重みと「共有の少ない隣接を切る」しきい値を足した書き下ろし(PartitionClustersWeighted。Docs/Design/MeshletCookQuality.md §11)。重みの式(前の段で固定した頂点 × 10・共有 5 未満を切る)は NVIDIA nv_cluster_lod_builder(Apache-2.0)の定数を参考にした(コードは使っていない)。</Function>
  <Files>
    <File>ClusterPartition.cpp</File>
  </Files>
  <License>MIT</License>
  <Copyright>Copyright (c) 2016-2026 Arseny Kapoulkine</Copyright>
  <LicenseText>Engine/Sources/MeshCook/Private/clusterlod.LICENSE.txt(MIT License の全文。meshoptimizer の LICENSE.md の複製)</LicenseText>
</TpsData>
