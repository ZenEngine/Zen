# SkinnedMesh 離散 LOD

FBX に含まれるアーティスト作成の LOD チェーン(LOD0..N)を **1 つの SkinnedMeshAsset** に束ね、
ランタイムが画面被覆率で切り替える。**対象は SkinnedMesh のみ** — StaticMesh の LOD は
meshlet LOD(自動生成・スクリーン誤差選択。`StaticMeshMeshletLod` / VisBuffer 計画)が担当し、
FBX の Static LOD 群は LOD0 のみ取り込む(設計の二重化を避ける)。

## 決定事項

- **グルーピング(Fbx2Asset)**: 次の 2 規則で「同一メッシュの LOD 群」を認識する。
  1. `FbxLODGroup` ノード — 子がそのまま LOD レベル(先頭が最詳細)。
  2. 命名規約 — `<base>(_|.|␣|-)LOD<N>`(大文字小文字不問)。`<base>` が同じものを N 昇順で束ねる。
     `LOD` の直前に区切り文字を必須にして誤爆(`BLOD2` 等)を防ぐ。
- **代表 = LOD0**。アセット名・マテリアル slot・Skeleton 参照・配置(Import Into Level の
  エンティティ)はすべて LOD0 のものを使う。LOD1+ の slot は LOD0 の slot 集合へ名前で写像し、
  欠けはエラー(fail-loud)。
- **切替メトリクス**: 境界球の画面被覆率(スクリーン高さに対する投影直径比)。しきい値は
  cook が自動算出(等比 0.5^i を既定)し、将来 `SkinnedMeshAsset.LodScreenSizes` で上書き可能にする。
- **ソース schema**(wire 互換を壊さない): `Geometry` = LOD0(既存のまま)。LOD1.. は
  `GeometryLods`(**List&lt;AssetBulkData&gt; = 可変個**)。AssetBulkMap を可変個スロット対応に拡張し、
  要素ごとに bulk 行 `GeometryLods[NNN]`(0 詰め 3 桁 = ordinal 順と数値順が一致)で束縛する。
  `Geometry` &lt; `GeometryLods[000]` の ordinal 順により LOD0 が常に bulk 行 0(native の bulk[0] 読みと互換)。
- **product**(`SkinnedMeshProduct` の ProductVersion 昇版=全 skinned 再 cook):
  per-LOD テーブル `ProductSpan<SkinnedMeshLodProduct>` を追加。各要素 =
  頂点/インデックス/メッシュレット各 count+bulk チャンク添字、skinJoint palette
  (pathHashes/inverseBind/jointBounds は **LOD ごと** — 影響 joint 集合が LOD で異なる)、
  skinWeightChunk、screenSize。量子化 AABB は全 LOD 共通(LOD0 の sweep 結果)。
- **ランタイム**: `ResSkinnedMesh` が per-LOD データを保持。SkinnedMesh feature が
  インスタンスごとに画面被覆率で LOD を選び、GPU スキニングも選択 LOD だけ dispatch する。
  スキン済み出力バッファは **LOD0 サイズで確保**(切替での再確保をしない=単純・安全)。
- **ビューア**: 既定 LOD0。強制 LOD(表示メニュー)と「LOD n: 頂点数/三角形数」表示は後段。

## フェーズ

- **A. ツール+マニフェスト**(実装済みならここに追記): Fbx2Asset が LOD 群を 1 論理メッシュに
  グルーピングし、geometry artifact を LOD ごとに出力。scene.json のノードに `lods`
  (LOD1.. の geometry 記述配列)を追加。C# `FbxSceneManifest` に対応フィールド。
  Static グループは LOD0 のみ出力(スキップログ)。
- **B. ソース schema+composer**: `SkinnedMeshAsset.GeometryLod1..3` 追加、
  `ISceneMeshComposer.ComposeInto` を LOD 配列受けに拡張、bulk 書き出し。
- **C. cook**: `ZenCookSkinnedMesh` が全 LOD bulk を読み、product v2(per-LOD テーブル)へ焼く。
  しきい値自動算出もここ。
- **D. ランタイム**: ResSkinnedMesh/ブリッジ/feature/スキニングの per-LOD 化+画面被覆率選択。
  CVar `r.SkinnedMesh.ForceLod`(-1=自動)。
- **E. ビューア/仕上げ**: プレビューの強制 LOD UI・LOD 統計表示・診断。
