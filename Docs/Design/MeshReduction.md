# メッシュの簡約の設定(資産から見える形)

作成: 2026-11-13。状態: **段 1 = 実装済(2026-11-13)/ 段 2・段 3 = 設計(未実装・ユーザー判断待ち)**。
関連: `MeshletCookQuality.md`(簡約器と DAG の計測の記録。§117〜§118 が High の構成の根拠)/ `MeshVertexCompression.md`(製品の大きさ)/
`MeshStreaming.md` / `ZnMeshCook/MeshReduction.h`(型の真実はコード)。

## 0. 何を整理したか

クラスタ LOD の cook の設定は、計測の足場がそのまま API になっていた:
- cook の内部設定 `MeshletBuildOptions` が約 90 欄、`HoppeSimplifySettings` が約 40 欄。
- 実験の印(`SN+H+HWD+…` の約 70 種)をプロセス全体の状態(`--meshlet-variant`)で渡す。
- 資産から触れるのは `Lod0KeepRatio` と `AggregateLod` だけ。検証した高品質の構成を資産で選ぶ道が無い。

一般的な簡約の道具は、**「何を作るか」(目標と大事にするもの)だけを見せ、「どう作るか」(手法の摘み)は見せない**:

| | 見せているもの(公開ドキュメント・エディタの設定の観察) |
|---|---|
| Simplygon | 目標(三角形の割合 / 枚数 / 最大のずれ / 画面上の大きさ)+ 重要度(形・材質の境・UV・陰影・頂点色)+ 前処理(溶接・法線の作り直し) |
| Nanite | 資産ごとに数個: 残す三角形の割合・許容する相対誤差・フォールバックの割合と誤差 |

Zen もこの形に揃える。層を 3 つに分け、値の入口をそれぞれ 1 つにする。

## 1. 3 つの層

| 層 | 型 / 場所 | 誰が触るか | 中身 |
|---|---|---|---|
| A. 資産の設定 | `MeshReductionSettings`(`MeshReduction.h`)/ C# `StaticMeshAsset` の欄 | ユーザー(詳細パネル・`assets set`) | 何を作るか: 品質の段・残す割合・集合体か |
| B. cook の内部設定 | `MeshletBuildOptions`(`RenderMesh.h`) | エンジン | どう作るか: 簡約器・グループ化・誤差の式・クラスタ化 |
| C. 実験の印 | `ApplyMeshletBuildVariant` | 計測とテストだけ | B への上書き(`--meshlet-variant`) |

- **A → B の入口は `MakeMeshletBuildOptions(const MeshReductionSettings&)` の 1 つ**。cook ホスト(`MeshCookHostApi.cpp` の `CookMeshletOptions`)・テスト・計測が同じ関数を通る。
- C は A → B の結果に後から掛ける。製品の cook は C を使わない(空 = 上書きなし)。
- 実行時の許容誤差 T(`r.Meshlet.*`)はこの文書の外(場面全体の品質の設定)。資産ごとの許容は段 2。

## 2. 層 A: 資産の設定(段 1・実装済)

```cpp
enum class MeshReductionQuality : uint8_t { Standard = 0, High = 1 };   // wire 値は凍結(C# と同番号)
struct MeshReductionSettings final
{
    MeshReductionQuality quality{ MeshReductionQuality::Standard };
    float keepTriangleRatio{ 1.0f };   // 最細段に残す元の三角形の割合(0.05 以上 1 未満で効く)
    bool aggregate{ false };           // 集合体(葉など非連結の小要素)として統合で粗くする
};
```

| 欄 | C# の資産の欄 | 他の道具での呼び名 | 意味 |
|---|---|---|---|
| `quality` | `StaticMeshAsset.ReductionQuality`(新設) | —(手法は 1 つに固定されている) | Standard = 既定の簡約器(速い)。High = ウェッジごとの二次形式 + 最適配置の簡約器 |
| `keepTriangleRatio` | `Lod0KeepRatio`(既存) | Nanite の残す三角形の割合 / Simplygon の三角形の割合の目標 | 細かすぎる元メッシュを最細段ごと軽くする。集合体では無視 |
| `aggregate` | `AggregateLod`(既存) | Nanite の形状を保つ設定(植生向け)に近い役割 | 辺縮約ではなく近い要素の統合(面積保存) |

- **Standard は従来の cook と同じ**: `MakeMeshletBuildOptions(MeshReductionSettings{})` = `MeshletBuildOptions{}`。場面の cook(1,337 ファイル)がこの入口を通す前とバイト単位で一致することを確かめた。
- **High の構成は 1 か所**: `kMeshReductionHighPreset = "SN+H+HWD+HA0+HM+HWG+HSU+HLR+HOL2+HEM+G16"`(計測で使ってきた印の列をそのまま通す = 計測した構成と製品の構成が食い違わない)。
  効果と費用(Venice・`MeshletCookQuality.md` §117.6〜§118.2): 同じ T で三角形はほぼ同じ・法線の画の差 −16〜−34%・ベースカラーの差 −6〜−28%、cook の CPU 時間は Standard の約 7 倍、
  頂点 +48%(製品の大きさは段 A の頂点の形で約 1.3 倍の見込み・未計測)。
- **High は opt-in**(既定は Standard のまま)。既定を High にするかはユーザー判断(§5)。SkinnedMesh は Standard 固定(頂点を動かす簡約はウェイトの並列配列を運べない)。
- 欄の既定値・範囲の出どころ: 残す割合の下限 0.05 = `kMeshReductionKeepTriangleRatioMin`(C# の `MeshCookInterop.Lod0KeepRatioMin` と同じ値)。範囲外・非有限は 1(全部残す)。
- cook ホストの入口 `ZenCookStaticMesh` は `reductionQuality`(u32)を受け取り、知らない値は引数不正(1)で失敗する(黙って Standard にしない)。資産の欄は cook のキーに入る
  (資産の内容ハッシュ)。

## 3. 層 B: cook の内部設定の分類(今の `MeshletBuildOptions` の約 90 欄)

資産から触らない。段 3 で「残す / 計測専用 / 消す」に分ける。今の見立て(消す前に個別に確認する):

| 分類 | 例 | 数の目安 | 扱い |
|---|---|---|---|
| 資産から来る | `aggregateGeometry` / `lod0KeepRatio` | 2 | A から入る。直接書かない |
| 品質の段が決める | `simplifier` / `hoppe.*`(採用した構成の欄)/ `softNormalsWithinCharts` / `hoppeErrorFromMeshopt` / `groupTargetClusters` | 約 15 | プリセットの定数。印の列ではなく名前付きの構造体の初期化にする(段 3) |
| エンジンの既定(検証済みで固定) | 属性の重み 4 つ・`simplifyPermissive` / `simplifySparse` / `groupErrorMax` / `wholeMeshDag` / `sloppyFallback` / クラスタの上限 | 約 20 | 残す。既定値の出どころは構造体の 1 か所 |
| 診断の出力 | `diagnostics` / `hoppeTraceSink` / `viewImportanceRecords` / `groupTermDumpFile` / `errorScaleFile` / `levelOverrideFile` | 約 10 | 別の構造体(`MeshletBuildDebug`)へ分ける。製品の cook は空 |
| 否定済み・保留の実験 | 被覆の誤差(`coverageError*`)・見る向きの重要度(`viewImportance*`)・`groupBudgetBalance` / `groupBudgetGlobal` / `levelErrorGrowth` / `firstLevelTargetRatio` / 位置の当てはめ(`positionFit*`)・属性の取り直し(`attributeResolve*`)・グラフ分割(`graphCut*`)・`refit` / `vertexUpdate*` / `quadricSimplify` | 約 40 | 段 3 で消す候補。記録は `MeshletCookQuality.md` に残っている |

`HoppeSimplifySettings`(約 40 欄)も同じ分類をする(採用 = memoryless・輪の辺の積み直し・重みの尺度・誤差の尺度。否定 = 法線の重みの倍率・位相の規則を外さない・UV の線形補間など)。

## 4. 段 2(設計・未実装): 目標と重要度

一般的な道具にあって Zen にまだ無いもの。どれも形式か検証が要るので、段 1 には入れていない。

- **資産ごとの許容誤差の倍率**(Nanite の許容する相対誤差 / Simplygon の最大のずれ に当たる): `MeshReductionSettings::errorScale`(既定 1)。cook がクラスタの `lodError` / `parentError` に
  掛けて焼く = 実行時の形式は変えない(同じ T でこの資産だけ早く / 遅く粗くなる)。1 より小さい値は「この資産は崩れが目立つ」、大きい値は「背景なので粗くてよい」。
  要検証: 影の切り口・ストリーミングの優先度が同じ誤差を使うので、倍率が両方に同じ向きで効くこと。
- **重要度**(Simplygon の重要度に当たる): `normalImportance` / `uvImportance` / `vertexColorImportance`(既定 1 = エンジンの重み)。内部の属性の重みに掛ける。
  要検証: High は重みの尺度をグループの辺長から決める(`HWG`)ので、倍率の効き方を Standard と揃える。法線の重みを上げると三角形が増える(§117.6 の `HNS`)ので範囲を 0.5〜2 に限る。
- **最粗段の目標**(フォールバック / 代用形状): 今は DAG の根と代用形状(RT・コリジョン)が別々に決まっている。`fallbackTriangleRatio` で 1 つにまとめられるかは未調査。
- **エディタの表示**: 詳細パネルに cook 後の統計(最細段の三角形・段数・製品の大きさ・cook 時間)を出す。設定を変えた結果が見えないと摘みを回せない。

## 5. 段 3(設計・未実装): 内部の掃除と、決めること

- 実験の印をプロセス全体の状態で渡すのをやめる: `ZenSetMeshletCookVariant`(グローバル)→ cook の引数(`ZenCookStaticMesh` の 1 引数)。並列 cook で資産ごとに違う構成を渡せるようになる。
- High の構成を印の列から名前付きの初期化に移す(印の解釈器は計測用に残す)。否定済みの欄・印・コードを消す(§3 の最下段。個別に確認してから)。
- 診断の出力の欄を別の構造体に分ける。
- **ユーザー判断が要ること**:
  1. 既定の品質の段。High を既定にするなら、Verify 全体・RenderChecks・場面の画質の測り直し(`/fp:fast` で変わった 73 ファイルを含む)が前提。
  2. `SN`(UV の島の中の法線を滑らかにして溶接)は構造体の既定では off だが、ここまでの「既定」の計測は全部 `SN` を付けた世界で行っている。Standard に入れるかどうか。
     入れると全メッシュが焼き直しになり、平坦な法線で取り込んだ資産の見た目が変わる(§96)。
  3. 段 2 の欄をどこまで入れるか(許容誤差の倍率だけ先に入れる案を推す)。

## 6. 検証の記録(段 1・2026-11-13)

- `Zen-RendererTests`(Debug)`MeshReductionSettings.*` 6 件 PASS: Standard = 引数なしの `BuildMeshlets` と同じ出来上がり(クラスタ・誤差の memcmp)/ High = 印の列を既定に当てたもの /
  High で DAG が妥当(最細段は元のまま・誤差が単調)/ 残す割合の範囲と集合体での無視 / 残す割合で最細段が減る / wire 値の凍結。
- `ZenEditor.Tests` `MeshAuthoringTests` + `AssetsSetReflectedTests` 11 件 PASS(`ReductionQuality` の既定・往復・wire 値を追加)。
- 場面の cook(Venice の閉包・`SN+GM`): 入口を通す前の cook(`a119_mM`)と 1,337 ファイルがバイト単位で一致。
- 未実施: Verify 全体・RenderChecks・High を資産で選んだ cook の通し(印で同じ構成を渡した cook は §118.2 で実施済み)・エディタの詳細パネルでの目視。
