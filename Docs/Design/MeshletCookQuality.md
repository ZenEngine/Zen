# クラスタ LOD の cook の品質(誤差の辺の長さによる上限・クラスタ分割・sloppy への退避・クラスタ内の並び)

状態: 実装・計測済み(2026-10-11)。採用 = §1(辺の上限。効果は中立)と §3(sloppy 退避)。不採用 = §2(Flex)と §4(並び)。結果は §5。参考: meshoptimizer 1.2 の demo `clusterlod.h`(MIT、Copyright (c) 2016-2026
Arseny Kapoulkine)。取り入れた箇所は `BuildMeshlets.cpp` の `@thirdparty Begin/End - meshoptimizer clusterlod` と `clusterlod.tps`。

## 0. 現在地と狙い
- cook(`BuildMeshlets.cpp`): サブメッシュごとに LOD0 を `meshopt_buildMeshlets`(128 頂点 / 128 三角形・cone 0.25)でクラスタ化し、
  `meshopt_partitionClusters`(目標 8 クラスタ)でグループ → `meshopt_simplifyWithAttributes`(目標 1/2・誤差上限なし・Permissive)→
  再クラスタ化、を段ごとに繰り返す。簡約が進まないグループは次の段へ持ち越し、最後まで進まなければ根(parentError = FLT_MAX)。
  継ぎ目(同じ位置の複製で UV0 / 色 / UV1 が違う位置)は固定せず値段づけ(2026-10-12 の段階 1。またいだ分の属性の飛びは簡約の返り値に
  = `MeshletBoundaryPricing.md` D1 / D2。不連続線のずれを §1 の下限に入れる D2' は 2026-10-13 から opt-in の実験経路で cook の既定は Off =
  同 §9.7)。DAG はサブメッシュごとで、サブメッシュ境界の位置は全段 Lock(段階 2 まで)。
- cook の既定の設定は `MeshCookHostApi.cpp` の `kCookMeshletOptions`(1 か所。2026-10-13 = D2' Off・属性の重みに辺長の係数を掛けない・
  重み 法線 0.5 / UV0 0.25 / 色 0.5 / UV1 0.25)。`MeshletBuildOptions` の構造体の既定(D2' Full・係数あり)は cook ホストを通らない生成
  (テスト・エディタのプレビュー・植生のランタイム生成)用に段階 1 のまま。
- 実行時の切り口は `自分の投影誤差 ≤ T < 親の投影誤差`。描く三角形数は「どの段で切り替わるか(誤差)」と「根に残るクラスタ数」で決まる。
- Sandbox の cook 済み(584 メッシュ。`MeshletCookedAssetAudit.DISABLED_CookedMeshStatistics`): クラスタ 107,187(LOD0 45,150・根 2,003・
  三角形 16 未満 1,741)、三角形 10.4M(LOD0 5.2M・根 136k)。
- 狙い: 遠景で描く三角形・クラスタを減らす(= 判定するスロットも減る)。見た目の基準は RenderChecks(しきい値は緩めない)。

## 1. 誤差の辺の長さによる上限(`kSimplifyErrorEdgeLimit = 1.0`)
- 1 段の誤差の式(`BuildDagLevel` の非集合体の経路。§3 の sloppy を含めて 1 本):
  `stepError = max(min(max(簡約の誤差, sloppy の誤差 × 2), 辺の上限), 削除した部品の誤差, 不連続線のずれ)`、`辺の上限 = max_tri(max(最短辺, 最長辺 / 2)) × 1.0`
  (元 = グループの三角形)。グループの誤差 = `子の最大 + stepError`。不連続線のずれの項は opt-in(`MeshletBuildOptions::discontinuityBound`。
  cook の既定 Off = 項なし。下の注)。
  - 辺の上限は面と属性の簡約誤差だけに掛ける。`PruneFreeComponents` が消した部品の誤差(部品の半径)と不連続線のずれは実際に測った距離で
    三角形の辺とは無関係なので下限として残す(細かい三角形でできた大きな部品が、まだ見える距離で消えない)。
  - 不連続線のずれ(2026-10-12 の段階 1。`MeshletBoundaryPricing.md` D2'。`DiscontinuityEdges` / `DiscontinuityDeviation`)。**2026-10-13 から
    opt-in の実験経路(既定 Off)**: Venice c01 で参照との差分画素を揃えると、この項を入れた cook は同じ画質に要る三角形と GPU 時間が多かった
    (`MeshletBoundaryPricing.md` §9.6 / §9.7)。`Full` = 下の式のまま、`EdgeCapped` = 辺の上限で頭打ち、`Off` = 測らない(簡約の結果は
    どれでも同じで、段の誤差だけが変わる)。以下は有効にしたときの中身: 継ぎ目は固定しない
    (Protect なし)ので、継ぎ目の辺(位置で同一視した辺のうち、共有する三角形のどれか 2 枚の端点の wedge が UV0 / 色 / UV1 で違う辺。色と UV1 は
    `vertexAttributeFlags` が立つときだけ)を種類ごと・端点を共有する連結成分ごとに、入力(グループの三角形)と出力(通常 / QEM 簡約 → 部品の削除 →
    sloppy の採用の後の `simplified`)で端点の共有で対応させ、二方向の標本距離を取る。対応があれば頭打ちなし(動いた線のずれそのもの)、
    対応の無い入力の成分(消えた線)= その成分の半径、対応の無い出力の成分(跳び)= 入力の同種の全辺までの距離。優先度(どの縮約を先に行うか)には
    入れない = 線に沿って潰す縮約は meshoptimizer では費用 0 で早く選ばれうるが、その段の誤差はこの項で大きくなる(保守的)。
    上位 12 メッシュの L1〜L5 で約半分のグループの段の誤差を決める(`MeshletBoundaryPricing.md` §5.3 の表)。
  - sloppy の ×2 は上限より先に掛ける = 上限に当たる場合は ×2 が効かない(参考実装と同じ順。上限は「三角形が 1 px 以下」の目安なので、
    その先まで切り替えを遅らせる必要はない)。
- 理由: 属性(法線・UV)の誤差が大きいグループは誤差が三角形の大きさに対して不釣り合いに大きくなり、三角形が 1 px 以下になっても
  細かい段を描き続ける。辺の長さ以下に抑えれば、その段の増分については「三角形が 1 px 以下なら粗い段を許す」になる。
  **保証ではない**(最終の誤差は子の累積 + 増分で、投影はグループ球の球面までの距離で割る)= 経験的な調整。`1.0` は暫定値で、
  画質(RenderChecks)と切り替え距離で見直す。
- 不変条件(変えない): 親 ≥ 子の誤差、親の LOD 球が子の LOD 球を包む、グループ内で誤差・球が同じ値(切り口が 1 本・亀裂なし)。
- 集合体(植生)の経路には掛けない(葉の統合は別の誤差の作り方)。
- テスト `MeshletCookTest.SimplifyErrorIsCappedByEdgeLength`: 平らな面 + 暴れる法線で、段の誤差 ≤ 辺の上限、かつ上限が効いたグループがある。

## 2. クラスタ分割を Flex に(`meshopt_buildMeshletsFlex`、最小 1/3・分割係数 2)— 不採用(定数 `kClusterFlex = false` で残す)
- `meshopt_buildMeshlets` → `meshopt_buildMeshletsFlex(max_vertices 128, min_triangles 42, max_triangles 128, cone 0.25, split_factor 2.0)`。
  境界が大きく広がるクラスタは min_triangles 以上なら分ける = クラスタの球が小さくなり、視錐台 / 遮蔽 / LOD の判定が細かく効く。
- 容量: meshlets の上限は `meshopt_buildMeshletsBound(index_count, max_vertices, min_triangles)`、頂点 / 三角形の配列は index_count。
- cone の重みは残す(実行時の法錐カリングを使っている。clusterlod は 0)。
- 影響: LOD0 のクラスタ数は増えうる(埋まり具合が下がる)。計測で三角形 / クラスタ / カリング時間を見る。
- 結果(§5): クラスタ +4.8%(16 三角形未満が 1,741 → 3,069)、主ビューの三角形 −2.5%、カリング +11%。描く量の減りよりカリングの
  増えが大きいので入れない(1 組の設定だけの比較。min / split を変えた再評価は別件)。

## 3. 簡約が目標に届かないときの sloppy 簡約への退避(誤差 ×2)
- `meshopt_simplifyWithAttributes`(+ PruneFreeComponents)の結果が目標 index 数を超えたら、**元のグループの三角形**(通常簡約の結果ではない)
  を `meshopt_simplifySloppy` で目標まで落とす(`SimplifySloppyFallback`)。
  - sloppy は疎な入力に対応しない(全頂点を渡すと頂点数に比例して重い)ので、グループの index 列を「index ごとに 1 頂点」の部分集合
    (位置だけ)に振り直して渡し、結果の番号を元の頂点番号へ戻す。**溶接はしない**(同じ位置の複製はそのまま = 属性の複製は失わない。
    sloppy の結果は元の頂点番号を参照するので属性も元のまま)。
  - ロックは部分集合の index ごとに元の頂点の `Lock` ビットだけを 1/0 で写す(グループ境界・サブメッシュ境界は動かない = 亀裂なし)。
    継ぎ目は通常簡約でも固定しない(2026-10-12 の段階 1 = `MeshletBoundaryPricing.md` D1)ので「守る / 守らない」の差は無い。ただし sloppy は
    位置だけで併合するので**属性の飛び(UV・色・UV1)は測られない**(通常簡約の返り値は通常簡約の結果に対する値で、sloppy が別に消した継ぎ目の
    費用は入らない。誤差 ×2 で代用 = 例外として残る。退避は通常簡約が止まったグループだけ。誤差 ×2 は切り替えを遅らせるが、辺の上限に当たれば
    効かない = 距離の保証ではない)。不連続線のずれ(§1 の D2'。opt-in で cook の既定は Off)を有効にしたときは sloppy の出力からも測る =
    線の移動と消失は段の誤差に入る(属性の補間のずれは入らない)。継ぎ目を守りたいメッシュのための除外は持たない。
  - 誤差は `meshopt_simplifyScale(部分集合)` で絶対値にし ×2。式は §1(辺の上限より先に ×2、削除した部品の誤差が下限)。
- **採用の条件 = 辺多様体のまま外周が変わらない**: sloppy は位相を保たない(`meshopt_simplifySloppy` の契約。ロックした頂点は
  動かないが、その間の辺が三角形ごと消えうる)。そこで `PositionEdgeProfile`(位置で同一視した辺の使用回数)で:
  1. 入力が辺多様体(どの辺も 2 回以下)でなければ退避しない(表裏を重ねた面 = 4 回・T 字 = 3 回は、外周の比較で中の穴を見分けられない)。
  2. メッシュ自体の開いた縁(LOD0 で隣の無い辺の両端。`BuildOpenBorderFlags`)の頂点もロックして sloppy に渡す(縁の辺が置き換わると
     外周の比較が成り立たない。頂点の印で辺を比較から除外する案は、縁の頂点どうしを結ぶ内部の辺が消えても見逃すので不採用)。
  3. 結果が辺多様体で、外周(1 回しか使われない辺の集合)が入力と**完全に一致**したときだけ採用。外周が同じ辺多様体には新しい縁(穴)が無い。
     折り返し(2 回使われる辺の両側が同じ向き)は起きうるが、頂点の移動は sloppy の誤差の範囲に収まる。
  有効にして `DagConvergesOnHardEdgedMesh` がこの検査なしで 1 グループの外周不一致を出した(2026-10-11)。食い違いの中身を数えると
  「辺が消えた」は 0 で、全部「新しい縁が増えた」(格子併合で退化した三角形の跡 = 穴・折り返し)だった。穴は遠くでは画素以下だが、
  ひび割れ・穴なしの契約(テストの外周一致)は緩めず、採用できる結果だけ使う(根まで縮む保証はない)。
- 切り替えは `MeshletBuildOptions::sloppyFallback`(既定 true)。テストが「簡約が止まった根」を作るとき(`pinnedVertexLock` で止める
  `DagKeepsBorderWithStalledRootsWatertight` / `PrunedComponentErrorIsNotCappedByEdgeLength`)と通常経路の出力だけを見るとき
  (`DiscontinuityDeviationEntersStepError`)に切る。退避の効きと外周の維持は `SloppyFallbackShortensGroupAndRejectsChangedBoundary`
  (公開関数 `SimplifySloppyIndices` に起伏の格子 1 枚を 1 グループとして直接渡す: 開いた縁を渡せば結果が短く外周一致・誤差 > 0、渡さなければ
  外周が変わるので採用しない = 空。継ぎ目を固定しなくなって「継ぎ目だらけで止まる領域」を DAG で作れないため、2026-10-12 に旧
  `SloppyFallbackReducesRootsOnSeamHeavyMeshWatertight`(退避なしより根が減る)を置き換えた)、辺多様体でない入力に掛からないことは
  `SloppyFallbackSkipsDoubleSidedMesh`、
  削除した部品の誤差が辺の上限で打ち消されないことは `PrunedComponentErrorIsNotCappedByEdgeLength`。採用判定そのものは公開関数
  `SloppyCandidateKeepsBoundary` に切り出し、`SloppyCandidateBoundaryCheckRejectsHolesAndNonManifold` が負例(縁の頂点どうしを結ぶ
  内部の辺の欠落・表裏の面・三角形の重複)を直接当てる(テストの `CountDagGroupsWithBoundaryMismatch` は通常簡約が縁をなぞるのを許す
  緩い規則なので、この契約の検証には使わない)。
- sloppy が空か通常簡約の結果より多い index を返したら通常簡約の結果(と誤差)を残す。退避の後も進まない(`simplified.size() >= 元`)・
  空になった(`BuildAndEmit` がクラスタを生まない)グループは従来どおり次の段へ持ち越す。
- 理由: 硬いエッジ・継ぎ目で止まるグループが根に残る(Sandbox で根 2,003 クラスタ・136k 三角形。
  [クラスタ数の下限 = 硬いエッジで簡約が止まる]のメモ)。根は「親で代替できない」クラスタで、自分の投影誤差 ≤ T のときに描く
  (粗すぎれば子が描く。MeshletCull.slang の cut)。根が多いほど遠景で描く量と常駐(ページ化の根ブロック)が増える。
- 集合体の経路には掛けない。

## 4. クラスタ内の並び(`meshopt_optimizeMeshletLevel` level 1)— 不採用(定数 `kOptimizeClusters = false` で残す)
- クラスタ化の直後に頂点 / 三角形の並びを最適化(fetch の局所性)。level 1 は三角形の角を回しうる = 先頭頂点(provoking vertex)が変わる。
  ラスタの per-primitive 値はすべてプリミティブ単位(payload・fade 等)。頂点出力の `nointerpolation` は全頂点 0 のダミー 1 つだけ
  (VisBufferRaster.slang)= 影響なし。
- 効果は GPU 側(頂点フェッチ)。カリングの数には影響しない。
- 結果(§5): クラスタ +0.2%・カリング +0.02 ms・描画全体 +0.1 ms(いずれも計測のばらつきの範囲)。測れる効果が無いので既定オフ。

## 5. 入れる順と計測(各段で cook し直して同じ手順で測る)
1. §1 → 2. §2 → 3. §3 → 4. §4。各段で:
   - `MeshletCookTest` / `FoliageMeshletTest`(cook の不変条件)。新しい経路を必ず踏むテスト: §1 `SimplifyErrorIsCappedByEdgeLength`、
     §3 は止まるメッシュ(硬いエッジ + 面ごとの UV)で根のクラスタ数が退避で減ること(`DagConvergesOnHardEdgedMesh` の条件を締める)。
   - `MeshletCookedAssetAudit.DISABLED_CookedMeshStatistics`(クラスタ・根・三角形・木のバイト数)。
   - Venice c01(`stats.Meshlet 100`・`r.Shadow.Meshlet.Occlusion 2`): 主ビュー / カスケードの描くクラスタ数・三角形数、カリングの時間、
     `r.Meshlet.HierarchyCull 0/1`(予約が減れば木の採算も変わる)。
   - RenderChecks(cook が変わる = 絵が変わりうる。Golden の更新は差分画像を添えてユーザーの承認)。
2. 効かない・悪化する段は戻して理由を書く。

### 結果(2026-10-11、Sandbox 584 メッシュ・Venice c01・`r.Meshlet.HierarchyCull 0`。累積 = 前の段の採用分の上に重ねる)
| 段 | クラスタ(根 / 16 未満) | 三角形(根) | ページ化の根プール | 主ビュー クラスタ / 三角形 | カスケード 2 三角形 | カリング合計 h0 / h1 |
|---|---|---|---|---|---|---|
| 前 | 107,187(2,003 / 1,741) | 10.43M(136k) | 5.15 MB | 45,729 / 4.315M | 4.32M | 2.34 / 2.54 ms |
| §1 辺の上限 | 107,187(2,003 / 1,741) | 10.43M(136k) | 5.15 MB | 45,680 / 4.311M | 4.32M | 2.32 / 2.51 ms |
| §2 Flex(§1 の上) | 112,288(2,070 / 3,069) | 10.43M(135k) | 5.18 MB | 46,011 / 4.202M | 4.16M | 2.57 / 2.73 ms |
| §3 sloppy 試行(§1 の上。§2 は戻す。採用判定 = 外周の頂点印で除外) | 103,801(1,403 / 1,649) | 10.35M(99k) | 3.73 MB | 45,702 / 4.315M | 4.34M | 2.10 / 2.21 ms |
| §4 並び(§1 + §3 試行の上) | 103,980(1,386 / 1,693) | 10.36M(98k) | 3.75 MB | 45,778 / 4.327M | 4.40M | 2.12 / 2.22 ms |
| **最終**(§1 + §3。採用判定 = 辺多様体 + 縁ロック + 外周の完全一致) | 107,179(1,681 / 1,715) | 10.44M(117k) | 5.15 MB | 45,705 / 4.316M | 4.33M | 2.32 / 2.53 ms |

- §1 は誤差値だけを変える(クラスタ数は不変)。c01 では切り替わる段がほぼ変わらず中立。式の整合(刈り込みの誤差の下限)のために残す。
- §3 の試行(外周の頂点に印を付けて辺を比較から除外する判定)は根 −30%・常駐の根プール −1.4 MB・カリング −0.2 ms だったが、
  レビューで「縁の頂点どうしを結ぶ内部の辺の欠落」「表裏を重ねた面の穴」を見逃す反例が示され、採用判定を厳密にした(§3)。
  厳密版では根 −16%(2,003 → 1,681)・根の三角形 −14% にとどまり、カリング時間と常駐の根プールは前と同じ(ページ化メッシュの
  止まるグループは辺多様体でないか縁に触れている = 退避が掛からない)。穴・ひび割れを作らない契約を優先してこの版を採用。
  主ビューの三角形は c01 では不変(根が効くのは遠景)。階層カリング(h1)は変わらず平らな判定(h0)より 0.2 ms 遅い = 既定オフのまま
  (MeshletHierarchyCull.md)。
- 各段 1 回ずつの計測(r1 / r2 は同じ cook での 2 回)。差が 0.05 ms 未満のものは判断に使わない。

## 6. 入れないもの(今回)
- `partition_size 16`(clusterlod の既定。今は 8): グループを大きくすると段数が減り根が減るが、切り口の粒度が粗くなる。別に測る。
- `simplify_threshold 0.85`(85% 以上残ったら根に確定): 今は持ち越しで次の段に組み直す機会を残している。sloppy の退避を入れた後に要否を見る。

## 7. 三角形数の差(UE の 2.7 倍)の切り分け(2026-10-11)
Venice c01(1080p・T = 1 px)で Zen が描く三角形は 4.32M、UE(Nanite)は 1.58M。原因を「同じ DAG で誤差値だけを変える」実験で切り分けた
(議論の記録 = Saved/CodexReview/meshlet-polygon-gap/)。計測は scratchpad の `c01_measure.py`(描く量・根の内訳・GPU 時間・スクリーンショット)、
画質は参照(T = 0.125・9.38M 三角形)との画素差を**水面(y ≥ 560)を除いて**数える(水面は時間で変わる。同じ設定を 2 回撮った差の床 = >8 が 4.9k 画素)。
実行時の統計(`stats.Meshlet`)は根(親で代替できないクラスタ)の内訳を出すようにし、cook 統計はページ化メッシュも根ブロックから数える。

| 実験(cook の定数) | 主ビュー クラスタ / 三角形 | うち根 | 参照との差(>8 / >32 画素) | GPU |
|---|---|---|---|---|
| 基準(加算・簡約の返り値 + 辺の上限) T=1 | 45,705 / 4.316M | 908 / 58k | 46.9k / 6.8k | 13.15 ms |
| 基準 T=1.5 | 38,503 / 3.527M | 1,101 | 66.6k / 11.9k | 12.71 ms |
| 基準 T=1.75 | 35,698 / 3.252M | 1,508 | 72.3k / 13.2k | 12.45 ms |
| 基準 T=2 | 34,143 / 3.082M | 1,661 | 77.6k / 14.5k | 12.40 ms |
| E1 `kGroupErrorMax`(max(子, 増分)) T=1 | 33,998 / 3.250M | 1,894 / 112k | 69.9k / 13.3k | (他セッションの負荷で参考外) |
| E2 `kLodErrorFromPositions`(位置の標本距離・辺の上限なし) T=1 | 45,599 / 4.173M | 1,344 / 94k | 75.4k / 12.3k | 13.49 ms |
| E3 = E1 + E2 T=1 | 36,071 / 3.092M | 2,518 / 189k | 123.8k / 23.9k | 12.43 ms |

- **E1(max)は「T を 1.75 にした基準」と同じ三角形数でほぼ同じ画質**(69.9k / 13.3k vs 72.3k / 13.2k。クラスタは 33,998 vs 35,698)。
  c01・この予算の 1 点では、積み方を変える利点を確認できなかった(曲線全体の不変性は未確認 = 他の予算・視点で E1 側も T を振れば分かる)。
  採用しない(この条件ではしきい値で同じことができる)。
- E2(位置の標本距離)は三角形がほぼ変わらず(マスクのクラスタが増え、壁などは粗くなる)、画質は悪化。属性込みの誤差 + 辺の上限より
  良い配分ではない。採用しない。E3 はさらに悪い。
- 根は c01 の主ビューでは 1〜2%(58k 三角形)で、三角形数の差の原因ではない(遠景と常駐量には効く)。
- 結論(今回の条件): 誤差の積み方・誤差の中身・根のどれも、同じ画質で UE の量に近づける手段にはならなかった。次に測るもの(Codex と合意):
  (1) 比較条件をそろえる(LOD 選択後と遮蔽後の量を分ける・材質別 / アセット別に差の上位を出す)、(2) 基準と E1 を複数の予算・視点で比べる、
  (3) 差を支配するアセットを単独で取り出し、同じ削減率で段ごとの幾何・属性・画像の誤差を測る、(4) 切り替えを止める親の r/d の分布。
  cook 統計のページ化メッシュの LOD0 クラスタ数は「自分の誤差 0」の近似(lods の先頭行は互換用に全クラスタを指す)。
- 影のしきい値(`r.Shadow.Meshlet.LodPixelError`、既定 1 = 影テクセル 1 個)の sweep(主ビューは T=1 のまま。基準との差は水面を除く):
  2 テクセルで影 3.39 → 2.63 ms(GPU 全体 13.15 → 12.53)、差 >8 が 10.2k 画素(床 4.9k)。4 テクセルで影 1.99 ms(GPU 11.33)、差 19.1k / >32 が 5.0k。
  既定の変更は見た目の判断(接地影・細い投影物・カスケード境界・カメラ移動)と RenderChecks の確認が要るので未変更(推奨 = 2)。
- 追加の実験(同日): E4 = 誤差を「段の出力と対応する LOD0 の面との両方向の標本距離」(`kLodErrorFromLod0`)にすると主ビュー 6.73M と
  **増えた**(LOD0 → 出力の距離 = 消えた凹凸・飾りまでの距離が大きい。今の累積誤差は幾何的には過大ではない)。cook 時間も 20 倍超(LOD0 側を
  間引いても 2 倍)。E5 = meshoptimizer 1.3 の `meshopt_SimplifyErrorClamped`(`kSimplifyErrorClamped`)は −0.2% で効果なし。
  1.3 への更新自体は基準で −1%(中立)。
- **UE と同じ条件の比較(時間変化する効果を切り、整数ピクセルで位置合わせ、水面を除く。参照 = しきい値 0.125)**:
  | | 参照 | しきい値 1 | 2 | 4 |
  |---|---|---|---|---|
  | UE クラスタ / 三角形 | 45,794 / 5.65M | 14,038 / 1.57M | — | 5,342 / 0.57M |
  | UE 参照との差(>8 画素。床 8.8k) | — | 9.7k | — | 10.2k |
  | Zen クラスタ / 三角形 | 85,203 / 9.37M | 45,105 / 4.26M | 33,632 / 3.03M | 25,593 / 2.19M |
  | Zen 参照との差(>8 画素。床 6) | — | 44.6k | 75.8k | 121.6k |
  UE はしきい値 4(三角形 1/10)でも参照と見分けがつかない(差は床と同じ)のに対し、Zen はしきい値 1 で既に 4.5 万画素が変わる。
  変わる場所は石の縁(凹凸の稜線)・手すりの細い棒・低木 = **細い形状と鋭い稜線の保ち方**(簡約の質)の差で、誤差値の尺度の差ではない。
  診断: `MeshletCookedAssetAudit.DISABLED_DagDiagnosticsOfLargestMeshes`(誤差の帯ごとのクラスタ数・距離 D での切り口・帯ごとの
  LOD0 までの実距離)。壁(sm_Elevation_03_01_Wall_401)では cook の誤差が LOD0 への片方向距離の 1〜15 倍だが、両方向では過大でない。
- 次の候補: 細い形状・稜線を守る簡約(1.3 の `simplify_dilate_borders` は植生向け。稜線は属性の重み・Protect の見直し、
  または段ごとの標本距離を「面積加重の P95」で評価して max を使わない)。UE の 1 px と同じ量に近づける前に、まず Zen の T=1 の差(4.5 万画素)を
  UE の床(1 万画素)に近づけるのが順序。
- 参考実装(meshoptimizer 1.3 demo/clusterlod.h・nanite.cpp)との設定差を一括で合わせた R1(グループ 16・UV の重み 0・辺の上限なし・
  誤差 max)も、同じ予算で同じ画質だった(R1 T=1: 3.14M / 差 74.1k vs 基準 T=2: 3.03M / 75.8k)。参考実装との差分で残るのは
  「止まったグループを根に確定(0.85)」と `meshopt_SimplifySparse`(性能のみ)。= c01 の約 3.1M の予算の 1 点では R1 の優位を確認できなかった(曲線全体・複数視点は未確認。
  その後の S1(尺度不変の重み)と SP(空間分割)は同じ三角形数で画質を動かしたので、「cook 設定に依らない」とは言えない)。次の切り分け = 同じ資産 1 つに参考実装(clodBuild)をそのまま掛け、
  Zen の DAG と「同じ三角形数での標本距離」を比べる(ライブラリの限界か Zen の使い方かを分ける)。
- Karis の HPG 2022 基調講演「Journey to Nanite」(https://www.highperformancegraphics.org/slides22/Journey_to_Nanite.pdf)で Zen と違う所として
  読める 2 点を測った(基準は TAA 変更後に撮り直し。基準 T=1 と参照 T=0.125 の差 = 64.2k 画素、同条件 2 回の床 = 3.2k):
  | 実験 | 主ビュー クラスタ / 三角形 | cook の根 | 参照との差(>8 / >32) | 基準 T=1 との差 | GPU / カリング |
  |---|---|---|---|---|---|
  | 基準 T=1(撮り直し) | 45,275 / 4.277M | 3,006 | 64.2k / 8.6k | — | 13.2 / 2.34 ms |
  | E6 法線の重み 0(`kNormalAttributeWeight`。Hindsight「属性と位置の周波数を結びつけるとコストが膨らむ」) | 32,516 / 2.631M | 3,074 | 253.8k / 84.6k | 247.6k | 12.0 / 2.34 ms |
  | E7 継ぎ目の Protect を全段で外す(`kProtectUvSeams` false。「恒久的に固定した境界は破綻する」) | 41,295 / 3.887M | 1,805 | 69.8k / 10.1k | 32.9k | 12.6 / 2.10 ms |
  - E6 は三角形 −39% だが画面全体の陰影が変わる(縮約で残る頂点の法線を再計算しないので、位置だけで選ぶと法線が面と合わない)。
    「属性を位置から切り離す」は粗い段の法線を面から作り直す(または属性を別の周波数で持つ)実装が要り、重みを 0 にするだけでは不可。
  - E7 は三角形 −9%・根 −40%・カリング −0.24 ms で、参照との差は +5.6k 画素(床 3.2k)。壁・窓枠・手すりの拡大(参照 / 基準 / E7)で
    テクスチャのずれは見えない。同じ三角形数をしきい値で作る(基準 T=1.5 = 3.53M で +20k)より良い配分。採用は継ぎ目の契約
    (VertexColorUv1.md §2.5 の「色の境界・UV1 の継ぎ目が粗い LOD でも残る」と MeshletCookTest)を変えるのでユーザー判断。
    中間案 = 近い段だけ守る(段数か誤差で Protect を外す)・UV の飛びが大きい継ぎ目だけ守る。
- **簡約器の型の比較(2026-10-11)**: Venice の元メッシュ(glTF、位置で溶接・属性なし)を meshoptimizer の簡約(既存の頂点へ潰すだけ。
  出力の位置は入力の部分集合)と Garland–Heckbert の QEM(Open3D の `simplify_quadric_decimation`。潰した後の頂点を二次誤差最小の位置へ置く)で
  同じ三角形数に落とし、両方向の標本距離(表面に各 2 万点、単位は m)の P99 を比べた(`E:/Temp/tb/simp/simp_cmp.py`。meshoptimizer は Zen の
  静的 lib を `mo.dll` に出して ctypes で呼ぶ):
  | 資産(LOD0 三角形) | 1/4 meshopt / QEM | 1/16 | 1/64 |
  |---|---|---|---|
  | Bridge_03_01(177,637。石の縁) | 0.0024 / 0.0010 | 0.0055 / 0.0031 | 0.0161 / 0.0093 |
  | GuardRail_01_01(13,376。細い棒) | 0.0030 / 0.0023 | 0.105 / 0.034(meshopt は目標に届かず 598 枚) | 0.185 / 0.42(どちらも棒が消える) |
  | Cornice_01_01(4,102。稜線) | 0.0032 / 0.0031 | 0.0192 / 0.0189 | 0.0725 / 0.0478(1/32) |
  - 石の橋では QEM が全比率で 1.7〜2.4 倍小さい誤差(平均は 3〜4 倍)。同じ誤差に揃えると三角形はおよそ半分で済む(0.0055 を QEM は約 5.5k 枚で
    出す。meshopt は 11.1k)。細い棒は 1/16 で 3 倍、稜線だけの小物は差が小さい。= 「頂点を動かさない縮約」が曲線を決めている、
    という仮説は石と細い棒で当たり。UE との 2.5 倍の差の大半はここで説明できる(全部ではない。UE の簡約器の中身は未公開)。
  - Forstmann の Fast Quadric Mesh Simplification(pip の fast-simplification)は既定(agg 7)で meshopt より悪く、品質優先(agg 1)は目標に届かない。
    比較の相手にしない。
  - 次 = Zen に属性込み QEM + 最適配置の簡約器を実装する(グループ境界の Lock・Permissive 相当の継ぎ目・集合体モードは今の DAG の仕組みのまま。
    置く位置は候補 3 つ = 二次誤差の最小解・両端・中点から誤差最小を選ぶ。Lock 頂点は端点に固定)。
- 実験の定数(`kGroupErrorMax` / `kLodErrorFromPositions` / `kLodErrorFromLod0` / `kSimplifyErrorClamped`)は既定 false で残す。位置の標本距離の実装(`MaxSampleDistance`)は
  cook の診断に使える(cook 時間 +15%)。

## 8. 簡約器の置き換え: 属性込み QEM + 最適配置(`QuadricSimplify.cpp`、`kQuadricSimplify`)

§7 の比較で、同じ三角形数での誤差を決めているのは meshoptimizer の「既存の頂点へ潰すだけ」の縮約だと分かった(石の橋で QEM の 1.7〜2.4 倍)。
通常簡約(グループ内の辺縮約)だけを自前の QEM に置き換える。DAG の積み方・グループ境界の Lock・継ぎ目の Protect・sloppy の退避・集合体モードは
そのまま(集合体と sloppy は meshoptimizer のまま)。

- **二次形式**: 三角形ごとに「位置 3 + 重み付き属性 m」次元の拡張二次形式(Garland & Heckbert 1998 の張る平面からの距離の 2 乗、面積で重み付け)。
  属性は法線・UV0・[色]・[UV1] を重み(§0 と同じ 0.5 / 0.25)で位置の単位に換算する。重み 0 の属性は誤差に入れず辺に沿って補間する。
- **ウェッジ**: 位置が同じ頂点(positionRemap)を 1 つの位置として縮約し、属性が違う複製(ウェッジ)は Hoppe 1999 のように各自の二次形式を持つ。
  辺 (a, b) の縮約では「同じ三角形に乗る a 側と b 側のウェッジ」を組にし、組の属性は辺上の補間(新しい位置の辺への射影 t)、
  相手のないウェッジは自分の属性のまま。属性を二次形式の最適解にすると段ごとに UV と法線が流れて壁一面に斑点状の差が出た(q3 = 画素差 70.0k・
  三角形 6.46M と両方悪化)ので、位置だけ最適化する。位置は平面の二次形式(Garland 1997)の和の最小解。特異なら両端・中点。
- **位相と外周の規則**(どれも外周一致テストで落ちた実例から): (1) リンク条件(a と b の共通の隣が消える三角形の第 3 頂点だけ)で辺多様体を保つ(段を重ねると折り返しが積み上がる)。(2) 消える三角形の第 3 頂点が三角形を失う縮約(部品が消える)はしない = 孤立した小部品は従来どおり prune が部品の半径を誤差にして消す。(3) 消える三角形が固定同士の辺を持ち、その辺を覆う三角形が残らない縮約はしない。(4) 3 枚以上が使う辺の頂点は動かさない。(5) 相手側から残す位置へ移ったウェッジは必ず新頂点にする(元の index を出すと古い位置の三角形が残る)。
- **移動量**: 位置ごとに入力からの累積の移動距離の上界(drift)を持ち、費用に `0.1 × drift²` を足す(平面や筒に沿った滑りは二次形式では 0 で、細い部品が縮んで消える)。段の誤差は `max(二次誤差の平方根, 移動量)` で、移動量は §1 の辺の長さの上限を掛けない(`displacement`。prune の誤差と同じ扱い。上限は meshoptimizer の属性誤差の過大評価に対するもの)。
- **固定**: Lock の頂点は位置も属性も動かさない(Lock 同士の辺は潰さない)。Protect(継ぎ目)の頂点は継ぎ目の辺(両端が Protect)に沿って
  端点へだけ潰す(属性はその頂点のまま = meshoptimizer の Permissive + Protect と同じ)。入力の開いた縁の頂点は縁の辺に沿って端点へだけ潰す
  (外周の折れ線を変えない = meshoptimizer と同じ契約。外周一致テストが見る)。最適解は a・b に触れる三角形の AABB に閉じ込める
  (遠くへ飛ぶ解とメッシュ AABB の外を防ぐ。足した頂点で AABB は包み直す)。三角形が裏返る縮約は捨てる。
- **誤差**: 組ごとの拡張二次形式の値の和を重み(面積)の和で割って距離の 2 乗に戻し、縮約の優先度と段の誤差(行った縮約の最大の平方根)に使う
  (組ごとに正規化して足すと組の数だけ膨らむ)
  (meshoptimizer の `result_error` と同じ尺度。§1 の辺の長さの上限はそのまま掛かる)。
- **出力**: 位置か属性が変わった頂点は mesh.vertices(と vertexAttributes)の末尾へ足す(法線は正規化・接線は新しい法線へ直交化)。
  位置が元のままの頂点は positionRemap の代表を元の代表にする(隣のグループが元の頂点で同じ位置を使うので、代表が食い違うと
  LockGroupBorders から漏れてひび割れる)。頂点バッファは粗い段のぶん増える(LOD0 の約 +100% が上限の目安。計測は下の表)。
- テスト: `MeshletCookTest.QuadricSimplifyAppendsVerticesOnTheSurface`(平らな格子で足した頂点が面の上・AABB の内側・法線が単位)、
  既存の外周一致・量子化・辺の上限のテストはそのまま通る。`KeepsMaterialSlotPartition` は足した頂点を除いて見る。

### 結果(Venice c01、TAA 変更後の条件。参照 = 同じ cook のしきい値 0.125、水面除外、床 3〜4k 画素)

| cook | T=1 クラスタ / 三角形 → 参照との差(>8) | T=2 | T=4 | cook の根 |
|---|---|---|---|---|
| meshoptimizer(base3) | 45,275 / 4.28M → 63.1k | 33,788 / 3.04M → 100.4k | 25,818 / 2.22M → 149.7k | 3,006 |
| QEM 初版 q3(属性も最適解で置き直す) | 62,242 / 6.46M → 64.1k | — | 40,033 / 3.89M → 142.5k | 5,062 |
| QEM q5(属性は補間、段の誤差 = max(√二次誤差, 移動量)) | 91,287 / 10.20M → 15.9k | 74,830 / 7.81M → 44.4k | 55,666 / 5.44M → 88.1k | 2,888 |

- q3: 属性を段ごとに最適解で置き直すと UV と法線が流れて壁一面に斑点状の差が出る。三角形も増える。
- q5: 根は減ったが、段の誤差に累積の移動量を使うと値が大きく(T=1 で LOD0 の 9.4M 近くまで描く)、縮約の順序に依存してばらつくので
  同じ三角形数での画質が meshoptimizer より悪い(5.44M で 88k vs 4.28M で 63k)。= 誤差の尺度が切り口の配分を決める。
| QEM q6(段の誤差 = √二次誤差(辺の上限あり)、移動量は最大辺長 × 2 で制限) | 72,172 / 7.56M → 63.4k | 55,226 / 5.31M → 109.6k | 41,263 / 3.61M → 174.5k | 2,878 |

- q6: 誤差を従来の尺度に戻しても、同じ三角形数での画質は meshoptimizer より悪い(5.31M で 110k vs 4.28M で 63k)。差分は窓枠・隅石・手すりで、
  QEM の方が細部が早く失われる(形の問題で、陰影の斑点ではない)。単体比較(§7、Open3D の QEM)と逆なので、原因は「自前 QEM の実装の質」か
  「DAG 側(グループ境界の固定が多く最適配置の余地が小さい・属性込みの誤差の正規化が meshoptimizer と違い配分が崩れる)」のどちらかで、
  未切り分け。切り分けの道具 = `MeshletCookedAssetAudit.DISABLED_QuadricVsMeshoptOnLargestMeshes`(cook 済みの最大メッシュに両方を直接掛けて
  標本距離を並べる。標本距離の計算が重く 1 メッシュ数分)。
- **単体の直接比較(DISABLED_QuadricVsMeshoptOnLargestMeshes、位置だけ、cook 済み LOD0、両方向の標本距離の最大)**: 自前 QEM は単体でも
  meshoptimizer より悪い = 原因は実装側(DAG 側ではない)。
  | 資産(LOD0) | 1/4 meshopt / QEM | 1/16 | 1/64 |
  |---|---|---|---|
  | e9fae31b(177,637) | 0.0171 / 0.0203 | 0.0169 / 0.0469 | 0.0296 / 0.210 |
  | fe47bad8(164,213) | 0.0097 / 0.0142 | 0.0206 / 0.0922 | 0.0929 / 0.620(目標に届かず 4,880 枚) |
  疑わしいのは細い部品のために足した移動量の罰(`kDriftWeight`)と移動量の上限(`kMaxDriftEdges`)で、大きく減らす段で頂点を動かせない。
  → 罰と上限を外しても改善しない(e9fae31b 1/16: 0.0571 / 0.0632 と悪化、1/64 も同じ値)。原因は移動量の扱いではなく、配置か費用の計算そのもの
  (未特定。候補 = 位置の二次形式の積み方、候補点の選び方、リンク条件などの制約で潰せる辺が偏る)。
- **サブメッシュ境界の固定が根に占める割合(DISABLED_SubmeshBoundaryShareOfRoots、plain メッシュ 986 個)**: 根の三角形 139.5k のうち
  複数サブメッシュのメッシュが 71.7k(51%)、そのうち境界の固定位置に触れる根が 40.3k(全体の 29%、クラスタ 578 / 971)。固定される位置は
  全位置の 0.5%(15,734 / 2.92M)。= マテリアル横断クラスタの効果の上限は plain の根の 3 割弱(ページ化メッシュは未集計)。根は c01 の主ビューの
  1〜2% なので近景の量には効かず、遠景と常駐向け。
- **訂正(同日夜)**: 上の「単体でも悪い」は最大距離だけで判断した誤り。入力と出力を OBJ に書き出して P99・平均で測ると(`E:/Temp/tb/simp/eval_obj.py`)、
  Open3D に倣って優先度を生の二次誤差(面積で正規化しない)にし、退化判定(面積比 0.1%)と縁の拘束の重み(三角形の面積)を揃え、特異判定を
  厳しく(1e-3)した版は meshoptimizer に明確に勝ち、Open3D と同等:
  | e9fae31b(177,637) | meshoptimizer | 自前 QEM | Open3D QEM |
  |---|---|---|---|
  | 1/16 両方向 P99 / 平均 | 0.0053 / 0.00097 | 0.0026 / 0.00032 | 0.0030 / 0.00034 |
  | 1/64 両方向 P99 / 平均 | 0.0198 / 0.00352 | 0.0127 / 0.00179 | 0.0088 / 0.00144 |
  最大距離は 1 点の外れ値(面の外へ滑った頂点)で、P99 には出ない。この版(移動量の罰と上限は無効)で Venice を測る(q7)。
- **Open3D 流に直した版の Venice(q7〜q10、参照 = 同じ cook の 0.125)**: 単体で勝っても Venice では meshoptimizer に届かない。
  | 版 | T=1 三角形 → 差 | T=2 | T=4 |
  |---|---|---|---|
  | meshoptimizer | 4.28M → 63.1k | 3.04M → 100.4k | 2.22M → 149.7k |
  | q7 自由配置 | 8.41M → 53.1k | 6.26M → 97.3k | 4.10M → 150.1k |
  | q8 辺上配置 | 8.44M → 60.1k | 6.28M → 96.1k | 4.09M → 151.8k |
  | q9 Protect を Lock 扱い | 8.76M → 47.5k | 6.91M → 79.4k | 5.10M → 122.3k |
  | q10 q9 + 属性の重み × 0.1 | 5.50M → 96.6k | 4.30M → 132.4k | 3.39M → 197.8k |
  差分の中身は窓の鎧戸(薄い羽根)の崩れで、UV ではなく**薄い形状が最適配置で厚みの中央へ潰れる**こと(meshoptimizer は頂点を動かさないので残る)。
  石の橋のように滑らかな形では QEM が勝ち、Venice の建物は薄い部品だらけなので画像の指標では負ける。
- **結論の更新(2026-10-11 深夜)**: 簡約器の核(位置の品質)は Open3D と同等まで来たが、Venice の画質を決めるのは薄い形状の扱いで、
  そこは最適配置が不利に働く。QEM を活かすには「薄い部品では頂点を面から離さない(両面の距離が小さい縮約を禁じる / 既存頂点へ潰す)」判定が要る。
  既定は meshoptimizer のまま(`quadricSimplify` false)。
- **PMP(pmp-library、MIT)の decimate を同じ尺度で比較(2026-10-11 夜、`E:/Temp/tb/simp/pmp_cmp.py`、PMP は DLL 経由)**:
  | 資産 | 1/4 meshopt / Open3D / PMP(P99) | 1/16 | 1/32 or 1/64 |
  |---|---|---|---|
  | Cornice(4,102) | 0.0032 / 0.0031 / 0.0038 | 0.0202 / 0.0189 / 0.0265 | 0.0725 / 0.0478 / 0.1031 |
  | GuardRail(13,376) | 0.0030 / 0.0023 / 0.0028 | 0.1035 / 0.0333 / 0.1090(670 枚で停止) | 0.1827 / 0.4207 / 0.1090 |
  | Bridge(177,637) | 0.0024 / 0.0010 / 失敗 | 0.0056 / 0.0031 / 失敗 | 0.0147 / 0.0094 / 失敗 |
  PMP は既定設定で meshoptimizer と同等か悪く、辺多様体でない頂点(Complex vertex)を持つ橋は halfedge 構造に載らず簡約できない
  (ゲーム資産は非多様体が普通)。核の候補からは外す。核として参考にするなら Open3D の QEM(Garland–Heckbert の最適配置、非多様体でも動く)。
- **結論(2026-10-11)**: `quadricSimplify` の既定は false(meshoptimizer)に戻し、QEM は opt-in の実験として残す。DAG の診断では cook の誤差は
  LOD0 までの実距離の 1.5〜14 倍(帯が粗いほど大きい = 段の加算)で、これは meshoptimizer と同じ傾向。

## 9. Nanite Deep Dive(SIGGRAPH 2021)の再精査で見つかった、Zen との差(2026-10-11 深夜)

簡約の質と誤差に直接関わるもの(優先順):
1. **属性は位置と一緒に解く**(Hoppe 1999 + Hoppe & Marschner 2000 の効率的な最小化 [64][65])。Zen の QEM 版は q3 で失敗して補間に逃げたが、
   Nanite は解いている。失敗の原因は手法ではなく実装(重みの空間と正規化)の可能性が高い。
2. **尺度不変の重み付け**: グループに渡すメッシュを「三角形の平均面積が定数」になるように拡縮してから簡約し、位置と属性の重みの釣り合いを
   資産の大きさや遠近に依らなくする(「これで描く三角形数がシーン間で一定になった」)。Zen は絶対単位(m)の重み 0.5 / 0.25 を全資産に当てていて、
   三角形が cm 級の Venice では属性が幾何を桁違いに上回る。E6 / q10 で重みを変えて効かなかったのは、尺度を揃えていないため配分が崩れたままだった可能性。
   **(2026-10-13 訂正)** この前提は meshoptimizer 1.3 には当てはまらない: 1.3 の属性誤差は既に局所の辺長に比例する(§13.5 の拡大テスト
   `MeshletCookTest.DISABLED_MeshoptAttributeErrorUnit`)= 絶対単位の重みのままで尺度不変。
3. **誤差の返し方**: 「縮約が最適化する指標と返す画素誤差を同じにする」「面積で正規化」「辺の長さの上限」「浮動小数の桁落ちに注意」。
   Zen は上限は持つが、正規化と同一指標は未整理(§8 の q5 で誤差の尺度が配分を決めることを実証)。
4. **初期クラスタ化と分割はグラフ分割(境界辺の最小化)**: Nanite は `buildMeshlets` 相当も METIS で「共有辺が最小」に切る。Zen の
   `meshopt_buildMeshlets` は球とコーン(カリング)の最適化で、境界辺の数は見ない = 毎段の固定が多い。グループは 8〜32 クラスタ(Zen は 8)。
5. **クラスタはマテリアル横断**(「単一マテリアルに縛るのは簡約に制約が強すぎ、ひび割れの扱いも複雑になる」= Zen の現状の構造そのもの)。
6. 影の LOD は既定 2 px の偏り(Zen は 1 テクセル。§7 で 2 を推奨済み)。

関わらないもの: 1 px 誤差 + TAA でポップを隠す(同じ)、親の誤差 ≥ 子(同じ)、根は 128 三角形で止まり遠景はインポスタ(Zen 未対応・別件)、
面の向きによる LOD は両者とも未対応。

### 「Nanite GPU Driven Materials」(Wihlidal、GDC 2024)の再精査
簡約・LOD・誤差の話は無く(冒頭で「cluster build / culling / rasterizer は扱わない」と明言)、三角形数の差には関わらない。関わるのは 2 点:
- **クラスタはマテリアル横断**の裏付け: raster binning は「クラスタごとに連続した三角形範囲 × マテリアル、最大 64、実際は 1〜2」で、
  複数マテリアルのクラスタは bin ごとに描き直し(範囲外の三角形を捨てる)。Zen がマテリアル横断にするなら、この「クラスタを bin の数だけ
  ラスタする」費用と、VisBuffer の解決で三角形 ID → マテリアル範囲を引く構造が要る。
- Masked(アルファ抜き)はラスタ側でマテリアルグラフを評価する(programmable raster)。UE との描画量比較で Masked クラスタの扱いが違う点に注意。
それ以外(shade binning・compute shading・2x2 software VRS・空ディスパッチの圧縮・Work Graphs)は描画パイプラインの性能の話で、別件の参考。

### §9 の実装と計測(2026-10-11 深夜〜)
- **尺度不変の重み(`MeshletBuildOptions::scaleInvariantWeights`、既定 true、`kAttributeWeightReferenceEdge`)**: meshoptimizer 経路で測定。
  | 基準辺長 | T=1 三角形 → 差 | T=2 | T=4 | 参照(0.125) |
  |---|---|---|---|---|
  | 絶対単位(base3) | 4.28M → 63.1k | 3.04M → 100.4k | 2.22M → 149.7k | 9.38M |
  | 1 m(base4。LOD0 で重み 1/20〜1/50) | 2.90M → 146.2k | 2.12M → 199.6k | 1.71M → 247.7k | 7.41M |
  | 5 cm(base5。LOD0 で従来と同じ、粗い段で辺長に比例) | 4.45M → 52.8k | 3.61M → 76.8k | 2.95M → 108.7k | 8.71M |
  基準 1 m は属性をほぼ無視して大きく悪化。5 cm は同じ三角形数で base3 と同等〜やや良い(3.6M で 77k vs 補間 85k)。釣り合いの絶対水準が
  結果を決め、Karis の「選んだ定数」がその水準。段ごとに重みが辺長に比例して増える効果は小さい。既定は 5 cm で残す(中立〜微増)。
- **QEM 版への適用(尺度不変 5 cm + 属性の同時解法 + 法線回転上限)**:
  | 版 | T=1 三角形 → 差 | T=2 | T=4 |
  |---|---|---|---|
  | meshoptimizer(base5、尺度不変 5 cm) | 4.45M → 52.8k | 3.61M → 76.8k | 2.95M → 108.7k |
  | q11 = q7 + 尺度不変 + 属性の同時解法(`kAttributeSolve`) | 6.85M → 53.5k | 5.26M → 82.7k | 3.88M → 120.8k |
  | q12 = q11 + 法線回転上限 60°(`kMaxNormalDeviationCos`) | 6.87M → 46.9k | 5.29M → 73.6k | 4.12M → 101.5k |
  属性の同時解法は(尺度不変の重みと合わせると)q3 のような斑点を出さず、q7 の 4.1M → 150k が q12 で 101k まで改善。法線回転上限で窓の鎧戸の崩れは
  ほぼ消えた(左上の 1 枚だけ透けが残る)。同じ三角形数では meshoptimizer(約 60k)に対してまだ 1.7 倍。QEM は T=1 で 6.9M 描く(誤差が大きい側に寄る)。
  | q13 = q12 + 段の誤差を幾何だけに(`kGeometricStepError`) | 4.85M → 75.9k | 3.14M → 120.9k | 2.12M → 182.5k |
  q13 は切り口が粗い側へ動くだけで、同じ三角形数の曲線は q12 と同じ(4.85M で 76k ≈ q12 の 5.29M で 74k)。
- **この回の結論**: 見落とし 6 点のうち簡約器に関わる 3 点(尺度不変・属性の同時解法・誤差の指標)を入れ、QEM 版は q7 → q12 で同じ三角形数の
  画素差を 150k → 101k(4.1M)まで改善し窓の崩れも解消したが、meshoptimizer(約 60k)にはまだ 1.7 倍届かない。尺度不変の重み(基準 5 cm)は
  meshoptimizer 経路でも効き(4.28M → 63k が 4.45M → 53k、3.6M で 77k vs 85k)、**既定 on**で残す。既定の簡約器は meshoptimizer のまま。
  残り = 境界辺を最小化する分割(§9 の 4)とマテリアル横断クラスタ(§9 の 5)。どちらも固定頂点の削減で、簡約器の質とは独立に効く。
- **(2026-10-13)cook の既定は尺度不変の係数を外した(`kCookMeshletOptions.scaleInvariantWeights = false`)**: 1.3 の属性誤差は局所の辺長に比例する
  (板を 10 倍にすると `result_error` も 10 倍、頂点配列の広がりだけ 10 倍では 0.97 倍 = §13.5)ので、`clamp(平均辺長 / 0.05 m)` の係数は辺長の
  二重掛け(実効値は辺長の 2 乗に比例。辺 1 cm の段で 1/5、辺 50 cm の段で 10 倍)。係数を外し D2' も Off にした cook(V3。重み 0.5 / 0.25 は同じ)は
  Venice c01 の同じ画質(参照との差分画素 > 8 を揃える)で、段階 1 の前の cook に対して主ビューの三角形 −1%・影の三角形 −14%・> 32 の差分 −32%・
  GPU 壁時計 −2.8 ms。係数を外した分だけの寄与(D2' Off だけの V1 との差)は影の三角形 −8%・> 32 の差分 −27%・GPU −0.36 ms
  (`MeshletBoundaryPricing.md` §9.7)。上の表の「5 cm で同等〜やや良い」は Protect がある条件の主ビューだけの比較で、影は見ていなかった。
  重みの絶対値(法線 1.0・UV0 16 = §13.1 A1)は影の三角形を 3〜4 割増やすので採らない(§13.5)。構造体の既定(`MeshletBuildOptions`)は true のまま
  (テスト・エディタのプレビュー・植生のランタイム生成。§0)。

## 10. クラスタ分割を空間分割に(`meshopt_buildMeshletsSpatial`。2026-10-12・計測済み・既定は従来のまま)
NVIDIA の nv_cluster_builder(archived。中身は meshoptimizer の `meshopt_buildMeshletsSpatial` に取り込まれた)の方式 = 軸平行の再帰二分割で、
費用 = SAH(空間)+ ratio cut(隣接の重み)+ underfill(埋まり具合)。固定サイズの保証付き。Nanite の作者も「NVIDIA のは graph と空間を混ぜる」と
言及。Zen の `meshopt_buildMeshlets`(貪欲)より空間的にまとまったクラスタになり、グループ境界が短くなる期待。切り替えは `kClusterSpatial`
(BuildMeshlets.cpp)。Flex(§2)の落とし穴(小さいクラスタが増えてカリングが重い)を避けるため最小三角形数を高めに取る。

| 版 | cook: クラスタ(LOD0 / 根) | T=1 三角形 → 水面より上の差分画素 | T=2 | T=4 | 予約スロット(c01 主) | 平らな判定の cull(c01) |
|---|---|---|---|---|---|---|
| base5(`meshopt_buildMeshlets`。今の既定) | 153,952(71,201 / 3,054) | 4.45M → 52.8k | 3.61M → 76.8k | 2.95M → 108.7k | 2.04M | 2.52 ms |
| sp1 = Spatial(最小 96・fill 0.5) | 172,545(79,891 / 3,420) | 3.65M → 55.4k | 2.86M → 78.4k | 2.35M → 114k | 2.69M | 2.90 ms |

- **同じ三角形数での画質は sp1 の方がはっきり良い**(3.6M で 55k vs 77k = 差分画素 −28%。2.9M で 78k vs 109k)。T=1 の三角形は 4.45M → 3.65M(−18%)
  で差分画素はほぼ同じ(52.8k → 55.4k)。
- 代わりに**クラスタ数が +12%(根も +12%)、予約スロットが +32%**(クラスタの平均三角形数が落ちる)で、カリングが +0.4 ms(平らな判定)。
  VisBuffer は −0.13 ms。根が増えるのは期待と逆(グループ境界の短縮だけでは DAG の収束は良くならない = nv_cluster_lod_builder の
  「前の段でロックした境界を内側に入れる重み付きグループ化」が本命)。
| sp2 = Spatial(最小 112・fill 1.0) | 172,437(79,071 / 3,376。tiny<16 3,245) | 3.76M → 52.0k | 2.94M → 78.2k | 2.44M → 109.6k | 2.69M | 2.93 ms |

- sp2(クラスタをもっと埋める)でもクラスタ数は変わらない = 小さいサブメッシュの端数(tiny<16 が 2,390 → 3,245)が支配的。
- 木の経路(`r.Meshlet.HierarchyCull 1`)でのカリング: sp2 の cook で 2.64 ms(従来の判定 2.97)vs base5 の cook で 2.13(2.56)= Spatial は
  木の経路でも +0.5 ms。VisBuffer は −0.1 ms なので GPU 合計はほぼ相殺。
- **結論(2026-10-12)**: 同じ三角形数での画質は Spatial が良い(−28% 差分画素 = Nanite との三角形差を詰める向き)が、クラスタ数とカリング費用が
  増える。既定は従来(`kClusterSpatial = false`)のまま、採否はユーザー判断。採るならクラスタ数を戻す手(小さいサブメッシュをまとめてから分割する、
  §9 の多マテリアルクラスタ)と組にする。cook 形式は変わらない(切り替えは定数だけ)。

## 11. 前の段で固定した境界を内側に入れる重み付きグループ化(`PartitionClustersWeighted`。2026-10-12・計測済み・既定は従来のまま)
### 11.1 狙い
段 L のグループ境界の頂点は固定されて簡約できない。段 L+1 のグループ化で、その境界を共有するクラスタ同士(= 段 L で別のグループだった隣)を
同じグループに入れれば、境界はグループの内側になって段 L+1 で簡約できる。入れなければ同じ境界が何段も固定され続け、根に細かい三角形が残る
(§8 末尾: 根の 3 割弱が固定した位置に触れる)。nv_cluster_lod_builder(NVIDIA、Apache-2.0。`nvclusterlod_mesh.cpp`)はこれを隣接の重みで
表す: クラスタ間の重み = 1 + 共有頂点数 + 10 × そのうち前の段で固定した頂点数、共有頂点 5 未満の隣接は切る。式と定数だけを参考にし、
コードは meshoptimizer の `partition.cpp`(MIT)を基に書き下ろす(`meshopt_partitionClusters` は頂点の重みを受けないため)。
Zen の重み = 共有する頂点の重みの和(通常 1・前の段の境界 11)= 共有頂点数 + 10 × 境界頂点数。隣接ごとの定数 1 は入れない(候補のグループが複数のクラスタ対で
つながるときは候補ごとに足される量が違うので選び方が変わりうるが、1 ≪ 共有頂点数(5 以上)で効果は小さく、頂点を共有しない隣接は切るので
「隣接しているだけ」の重みは要らない)。

### 11.2 設計
- `MeshCook/Public/ZnMeshCook/ClusterPartition.h` の `PartitionClustersWeighted(destination, input)`。`meshopt_partitionClusters` と同じ入力
  (クラスタごとの index 列・位置)に、頂点ごとの重み `vertexWeights`(null = 全部 1)と `minSharedVertices` を足したもの。アルゴリズムは同じ
  (最小のグループから、共有の重み × (1/√頂点数の和)× 球の近さで相手を選んで併合、目標 8・上限 10、余った小グループは空間で併合)。
  重みが効くのは「相手の候補が 2 つ以上あるとき」(貪欲な併合なので、隣が 1 つしかない小グループはその隣と組む)。隣接で目標に届かなかった
  余りの空間併合(球の近さだけ)にも重みは入らない。
  **重みが null で `minSharedVertices` 0 なら `meshopt_partitionClusters` と同じ結果**(テスト `WeightedPartitionMatchesMeshoptimizerWithoutWeights`)。
- `BuildDagLevel` は前の段の境界(位置の代表ごとの印。`LockGroupBorders` が出す `canonicalBorder`)を受け取り、重み = 1 + `kGroupLockedBorderWeight`(10)
  を境界の頂点に、1 をそれ以外に与える。段 1(LOD0 のグループ化)は境界が無いので重みは全部 1(= 従来 + 共有 5 未満の切り捨てだけ)。
  サブメッシュ境界と継ぎ目(全段で固定)は重みに入れない(内側に入れても簡約できないため)。
- 切り替え: `MeshletBuildOptions::groupLockedBorderWeight`(0 で従来の重み)と `groupMinSharedVertices`(0 で切らない)。cook 形式は変わらない。
  `MeshletBuildOptions::diagnostics` に「前の段の境界のうち、この段のクラスタが参照した頂点 / そのうちグループの内側に入った頂点」が出る。
- 期待: 根のクラスタ数が減る(DAG が根まで縮む)。根の数だけでは判定しない: §10 と同じ手順で、同じ T(1 / 2 / 4)での三角形数と
  参照(T = 0.125)との差分画素、クラスタ数(予約スロット)、カリング時間を並べ、基準は base5(同じ cook 設定で重みなし)。

### 11.3 結果(2026-10-12。Venice c01・§10 と同じ手順。参照 = T 0.125 の base5_ref)
基準は同じセッションで cook し直した「重み 0・切り捨て 0」(= 従来と同じ分割。実アセット 12 メッシュの LOD0 で `meshopt_partitionClusters` と配列まで
一致を確認)。§10 の base5 の行とはクラスタ数が 32 違う(base5 以降の cook 変更の分。撮り直しの床 = 同じ cook を 2 回撮って 5.3k 画素)。

| 版 | cook: クラスタ(LOD0 / 根 / tiny<16)| T=1 三角形 → 水面より上の差分画素 | T=2 | T=4 | 予約スロット(c01 主) | 平らな判定の cull(c01) |
|---|---|---|---|---|---|---|
| 重み 0・切り捨て 0(従来。既定) | 153,920(71,201 / 3,049 / 2,332) | 4.45M → 55.6k | (§10 の base5: 3.61M → 76.8k) | (2.95M → 108.7k) | 2.04M | 2.55 ms |
| wg1 = 重み 10・共有 5 未満を切る | 154,576(71,201 / 2,989 / 2,442) | 4.55M → 56.7k | 3.67M → 78.8k | 3.07M → 112.8k | 2.07M | 2.58 ms |
| wg2 = 重み 10・切り捨てなし | 153,655(71,201 / 3,054 / 2,383) | 4.52M → 55.8k | 3.68M → 74.4k | 3.08M → 115.1k | 1.98M | 2.38 ms |

- **根の数は変わらない**(3,049 → 2,989 / 3,054)。同じ T の三角形は +2〜4%、差分画素は床の範囲(±2k)。wg2 は予約スロット −3%・平らな判定の
  cull −0.17 ms(4 回の計測で 2.36〜2.39 ms vs 従来 2.55〜2.58。クラスタ数 −0.2% では説明しきれず、原因は未確認)。
- 大きい 12 メッシュの A/B(`MeshletCookedAssetAudit.DISABLED_WeightedGroupingOnLargestMeshes`。同じ入力を cook し直し。全段で固定の頂点は
  母数から除く): 前の段の境界のうちこの段でグループの内側に入った頂点の割合は **重み 0 でも 63.5%**(頂点を共有する隣は元から相手に選ばれ
  やすい)、重み 10 で 79.7%(切り捨て 5 だと 75.2%)、100 で 80.0%。根の合計は 75 → 59(重み 10)/ 113(重み 10・切り捨て 5)/ 64(重み 100)で、
  メッシュごとに増えたり減ったりする(切り捨て 5 は同じ 69k 三角形のメッシュ 3 つで境界を 10 倍以上に増やした = 孤立したクラスタが空間で併合
  されて境界が増える。害)。
- 読み: Zen の根の床は前の段の境界ではない(大きいメッシュはサブメッシュ数 ≈ 根の数まで縮んでいて、12 メッシュで根 75 のうち Venice 全体の
  3,049 は小さいメッシュと小さい部品が占める。床 = サブメッシュ境界の固定・継ぎ目・小さい部品 = §8 末尾・§10)。貪欲な併合では重みが効く場面も
  限られる(候補が 2 つ以上ある小グループだけ)。min-cut 型の分割器なら解放率はもっと上がるはずだが、根の床が別の所にある以上、三角形数には
  効かないと見る。
- **結論**: 既定は従来(重み 0・切り捨て 0 = `meshopt_partitionClusters` と同じ結果。テストで一致を確かめる)。重み付き(10・切り捨てなし)は
  画質・三角形は同等で cull が少し軽い可能性があるので、採るなら別の計測日に cull の差を取り直してから(ユーザー判断)。

## 12. cook の診断: 段ごとの表(`MeshletBuildDiagnostics::levels`。2026-10-12・VeniceGpuGapPlan.md §4 P0(1))

### 12.1 狙いと費用
- UE との三角形数の差(§7)を詰める手(§10 Spatial・§11 重み付きグループ化・簡約器)を選ぶのに、「どの段で・どのグループが・何で止まっているか」と
  「発行したクラスタがなぜその大きさか(三角形律速 / 頂点律速 / 端数)」の数字が無かった(§10 の Spatial の +12% クラスタの帰属が決められない)。
  cook の各段階で足し込むだけの診断を `BuildDagLevel` / `BuildAndEmit` に置く。
- `MeshletBuildOptions::diagnostics` が **null(既定)なら数えない・確保しない**(段の表の行・一意位置の走査・AABB・前の段の境界の複製は
  全部 null 判定の中。無条件に残るのは「誤差を決めた項」の enum の代入と float の比較、三角形数のローカル変数だけ)。cook 形式(RenderMesh の
  記録・版)と出力は変わらない(テスト `MeshletCookTest.DagLevelDiagnosticsMatchCookOutput` が診断あり / なしの出力のバイト一致を見る)。
- クラスタ分割の A/B 用に `MeshletBuildOptions::clusterPartitioning`(`Default` = 定数 `kClusterSpatial` に従う / `Greedy` / `Spatial`)を足した。
  cook の既定は `Default` のまま(= 従来)。

### 12.2 表の中身(`MeshletBuildLevelDiagnostics`。行 = 段。`[0]` = LOD0、`[L]` = 段 L−1 のクラスタをグループ化して簡約し段 L を発行した結果)
全サブメッシュの和(サブメッシュごとに別の DAG を積むが、同じ段で足す)。

| 欄 | 意味 |
|---|---|
| `inputClusters` | この段に入ったクラスタ(前の段の発行 + 持ち越し) |
| `groups` / `groupsProgressed` / `groupsCarried*` | 分割の結果のグループ数 / 親を作れた(= `dagGroups` に記録)/ 持ち越した理由別(三角形 4 枚未満・簡約が進まない・クラスタを生めない) |
| `clustersParented` / `clustersCarried` / `clustersUngroupable` | 親が付いた / 次の段へ持ち越した / 分割で全部が単独になり根に確定した(この場合 `groups` は数えない) |
| `inputTriangles` → `targetTriangles` → `simplifiedTriangles` → `prunedTriangles` → `finalTriangles` | 簡約を試みたグループ(三角形 4 枚以上)の和。入力 → 目標(1/2)→ 通常簡約の直後 → 自由な部品の削除後 → sloppy 退避後。集合体(植生)の経路は目標 / 部品の削除 / sloppy を持たないので、目標は足さず、簡約後 / 削除後 / 最終の 3 欄に同じ最終の値を入れる(入力 ≥ 簡約後 ≥ 削除後 ≥ 最終 の並びを保つ。通常と集合体を同じ段で混ぜて読まない) |
| `carriedTriangles` / `groupsPruned` / `groupsSloppyAdopted` | 持ち越したグループの入力三角形 / 部品を消したグループ / sloppy を採用したグループ |
| `uniquePositions` と `lockedSubmeshBorder` / `lockedGroupBorder` | この段のクラスタが参照する一意位置(位置の代表)と、そのうち固定(Lock)されるものの内訳。1 位置は 1 欄だけ(サブメッシュ境界 > この段のグループ境界)。テスト専用の固定 `MeshletBuildOptions::pinnedVertexLock` はサブメッシュ境界に数える。Lock の印は複製の全部に同じ値が立つので代表で見る |
| `seamPositions` | 継ぎ目 = 複製間で UV0 / 色 / UV1 が違う位置(`BuildSeamPositions`。色 / UV1 は `vertexAttributeFlags` が立つときだけ比べる = 簡約が見る属性と同じ)。**固定ではない**(2026-10-12 の段階 1 で `protectedSeam` から改名。`MeshletBoundaryPricing.md` D13-1)ので Lock の内訳とは独立に数える(同じ位置が Lock の欄と両方に入りうる。恒等式は `seamPositions ≤ uniquePositions` だけ)。値段づけの A/B の説明変数 |
| `stepErrorFrom*` / `stepErrorEdgeCapped` / `stepErrorOther` | 親を作れたグループで、段の誤差 `max(min(max(簡約, sloppy × 2), 辺の上限), 部品, 不連続線のずれ)` のどの項が値を決めたか(§1 の式の `std::min` / `std::max` が返した側をそのまま数える。`stepErrorFromDiscontinuity` = 不連続線のずれ(D2')が下限として勝った。`Other` = 集合体 / 位置の標本距離の実験定数) |
| `stepErrorSum` / `stepErrorMax` / `groupErrorMax` | 段の誤差の和(平均 = ÷ `groupsProgressed`)と最大、累積(子の最大 + 段)の最大 |
| `clusters` / `emittedTriangles` / `emittedVertices` | 発行したクラスタ数・三角形・一意頂点数の和(平均 = ÷ `clusters`) |
| `triangleHistogram[8]` / `vertexHistogram[8]` | 三角形数 / 一意頂点数の 16 刻みの箱(最後の箱は 112..128) |
| `clustersTriangleBound` / `clustersVertexBound` / `clustersPartial` | 葉の停止理由: 三角形 ≥ 112(`kTriangleBoundMinTriangles` = 上限の 7/8)= 三角形律速、そうでなく一意頂点 ≥ 125(`kVertexBoundMinVertices` = 上限 − 3。あと 1 枚足すと最大 3 頂点増える)= 頂点律速、どちらでもない = 端数(入力が尽きた / 隣接が無く育てられなかった) |
| `lodSphereToChildHistogram[7]` / `lodSphereToExtentHistogram[7]` | **LOD 球の肥大**(VeniceGpuGapPlan.md §4 P0(1))。親を作れたグループごとに、グループ球(子の LOD 球を包む球 = 発行するクラスタの LOD 球 = `dagGroups[].radius`)の半径を (a) メンバー(子)の LOD 球の最大半径、(b) グループの入力三角形(メンバーの三角形の和)の AABB の対角 ÷ 2 で割った比の箱。箱は `kLodSphereRatioLowerEdges` = `<1` / `1〜1.25` / `1.25〜1.5` / `1.5〜2` / `2〜3` / `3〜5` / `5+`(下端を含む。`LodSphereRatioBin()`)。比は `BuildDagLevel` のグループ球の計算直後(`meshopt_computeSphereBounds` の結果 = 量子化後の広げ直し前)で出し、足すのは `groupsProgressed` と同じ所(発行が空で持ち越したグループは入れない)。分母 0 の退化は分子も 0 なら比 1、そうでなければ +∞。**有限でない比(+∞、入力に NaN があるときの NaN)は箱 `5+`** に入れ、`lodSphereTo*Degenerate` に件数を数える(`std::isfinite` と `LodSphereRatioBin` で同じ集合)。`lodSphereToChildSum` / `lodSphereToExtentSum` = 有限の比の和。平均 = 和 ÷ (`groupsProgressed` − 退化の件数)。印字は退化があれば `(non-finite N)` を添える |

### 12.3 読み方
- 恒等式(テスト `MeshletCookTest.DagLevelDiagnosticsMatchCookOutput` が確かめる): Σ `clusters` = クラスタ数、`[0].clusters` = LOD0 の数、
  クラスタ数 − Σ `clustersParented` = 根の数(どの経路で根になっても「親が付かなかった」= 根)、Σ `groupsProgressed` = `dagGroups` の数、
  `inputClusters` = `clustersParented` + `clustersCarried` + `clustersUngroupable`、`groups` = `groupsProgressed` + 持ち越し 3 理由、
  誤差の内訳の和 = `groupsProgressed`、`stepErrorMax` ≤ `stepErrorSum` ≤ `stepErrorMax` × `groupsProgressed`。通常の経路の目標は
  グループごとに floor(入力 / 2) なので 2 × `targetTriangles` ≤ `inputTriangles` ≤ 2 × `targetTriangles` + 試みたグループ数。
  `clustersCarried` ≤ `carriedTriangles` ≤ `inputTriangles` + 3 × `groupsCarriedTooSmall`、段 ≥ 1 で `emittedTriangles` ≤ `finalTriangles` ≤
  `emittedTriangles` + `carriedTriangles`(クラスタ化は三角形を落とさない)、`groupsPruned` > 0 ⇔ `prunedTriangles` < `simplifiedTriangles`、
  `groupsSloppyAdopted` > 0 ⇔ `finalTriangles` < `prunedTriangles`。LOD 球の比: 箱の合計 = `groupsProgressed`、退化の件数 ≤ 箱 `5+` の件数
  (合成の格子では 0)、箱の下端 × 件数(退化を除く)≤ 和 ≤ 上端 × 件数、
  和は出力(`dagGroups[].radius` ÷ members の `lodRadius` / members の頂点の AABB)から数え直した値と量子化後の広げ直しの差(±5%)で一致。
  足し込みを 1 か所落とす(目標・誤差の和・持ち越しの三角形・最終・比を定数にする等)とどれかが落ちる。読み取り専用の欄
  (`uniquePositions` の内訳)は 0 でないことと包含関係だけ。`AccumulateMeshletBuildDiagnostics` の加算漏れは
  `MeshletCookTest.AccumulateMeshletBuildDiagnosticsCoversEveryField`(全バイトを埋めた表を空の表へ足してバイト一致)が見る。
- **Spatial の +12% クラスタの帰属**(§10): 段ごとの `clustersPartial`(端数)と `clustersVertexBound`(頂点律速)を従来と並べる。端数が増えていれば
  小さいサブメッシュの端数(§10 の読み)、頂点律速が増えていれば min_triangles / 併合では戻らない(VeniceGpuGapPlan.md §4 P1 の分岐 = 頂点上限側の案)、
  `groupsCarriedNoProgress` / `clustersUngroupable` が増えていれば接続性(空間分割がグループ化の隣接を分断している)。
- **持ち越しは総量比に出ない**(VeniceGpuGapPlan.md §4 (b)): `simplifiedTriangles / inputTriangles` が段の達成簡約率、`carriedTriangles` が
  その段で縮まなかった量。`groupsCarriedNoProgress` が多い段の `lockedSubmeshBorder` / `lockedGroupBorder` の割合で、止めているのが
  マテリアル境界(§8 末尾の P2)か分割(§11)かを分ける。`seamPositions`(固定ではない)は継ぎ目の位置がどの段まで残るかの説明変数
  (段階 1 の前は `protectedSeam` = 継ぎ目の固定で、§7 E7 の P4 の読みに使っていた)。
- `stepErrorEdgeCapped` が多い段は属性誤差が辺の長さを超えている(§1 の対象)、`stepErrorFromPrune` は部品の削除が、`stepErrorFromDiscontinuity` は
  不連続線のずれ(§1 の D2')が切り替え距離を決めている。
- **LOD 球の肥大**(`lodSphereTo*Histogram`): 投影誤差は `誤差 / max(距離 − 半径, ε)` の形なので、離れた形状を 1 つのグループにまとめて LOD 球が
  肥大すると、メンバーが小さくても粗い段へ切り替わりにくくなる(§10 の Spatial の「同じ三角形数で差分画素 −28%」が簡約の質ではなく球の縮小で
  効いている可能性)。2 本の比で**肥大の出どころ**を分ける:
  - `÷ 子球`(r/child)が大きい段 = **その段のグループ化**が離れたクラスタを束ねている(グループ球が子球の何倍か。隣接する同じ大きさの子 2〜4 個を
    束ねると 1.3〜2 程度、離れた島を束ねると 3〜5+)。箱 `<1` は単調性(親球 ⊇ 子球)から原理的に空(float の丸めで 1 ulp 下回る余地だけある = §12.4。テストは決定的な合成の格子で 0 を見る)。
  - `÷ 広がり`(r/extent)が大きい段 = グループの幾何(入力三角形の AABB)に対して球が大きい。`÷ 子球` が小さいのにこちらが大きければ、肥大は
    **下の段から持ち込んだ**もの(子球が既に大きい = 球が段を跨いで累積している)。1 前後なら球は幾何に見合っている。`<1` は丸い(球に近い)形状で
    正常に出る(AABB の対角の半分は球に内接する八面体で最小 1/√3)。
  - 従来 / Spatial で並べて、Spatial で `÷ 子球` の `2〜3` 以上が減っていれば「Spatial の利得は球の縮小」、変わらなければ簡約の質。
    球を小さくする変更(子球ではなく幾何から球を作る等)は単調性を壊すので、ここでは測るだけ。
- 印字: `MeshletCookedAssetAudit.DISABLED_DagLevelStatisticsOfLargestMeshes`(cook 済みの非ページ化メッシュの上位 12 を同じ入力から Greedy / Spatial で
  cook し直し、メッシュごとと合計の表)と `DISABLED_DagLevelStatisticsOfAllMeshes`(非ページ化の全メッシュの合計)。
  `Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_DagLevelStatistics*`。
  行の形式は `[daglevel] L | in-cl groups prog carry(small/stall/empty) parented carried single | tris: in -> target -> simp -> prune -> final (carried)
  [pruned/sloppy grp] | positions lock: submesh% / border% | seam% | stepErr: simp/sloppy/edge/prune/disc/other avg max (groupMax) | emitted: clusters
  (tri-bound/vert-bound/partial) tris tri/cl vert/cl`、続けて段ごとのヒストグラム(`hist tri: … | vert: …` と、親を作れたグループのある段だけ
  `lod-sphere r/child: <1 1-1.25 1.25-1.5 1.5-2 2-3 3-5 5+ avg <平均> | r/extent: … avg <平均>`)。先頭に対象の件数と対象外の内訳
  (`plain meshes N (excluded: paged / without render data / stale schema)`)。現行の schema 版なのに読めない cooked は黙って外さず失敗にする。
  対象 0 件は SKIP(理由つき)。

### 12.4 制限
- ページ化メッシュは cook 済みに LOD0 の index が無いので cook し直せない = 印字の対象外(Venice の最大級のメッシュが抜ける。元アセットから cook
  する経路は別件)。
- 集合体(植生)の経路は目標 / prune / sloppy を持たないので、目標は足さず、簡約後 / 削除後 / 最終の 3 欄に同じ最終の値を入れる(§12.2)。
  誤差の内訳は `Other`。
- 一意位置の内訳は「この段のクラスタが参照する位置」で数える(グループごとではない)。グループ境界は複数のグループに触れる位置を 1 回だけ数える。
  ただし表は**サブメッシュごとの DAG の和**なので、サブメッシュ境界の位置(複数のサブメッシュが同じ位置を使う)は、その段で参照する
  サブメッシュの数だけ数える(2 サブメッシュが接する位置は `uniquePositions` と `lockedSubmeshBorder` に 2 回)。`lockedSubmeshBorder` の割合は
  その分だけ大きめに出る(サブメッシュ境界は全段で固定なので、サブメッシュをまたいで 1 回に畳んでも「止めている固定の内訳」の読みは変わらない)。
  `seamPositions` は固定ではなく Lock の内訳から独立に数える(2026-10-12 の段階 1)ので、同じ位置が `lockedSubmeshBorder` / `lockedGroupBorder` と
  `seamPositions` の両方に入りうる(`seam%` と `submesh% / border%` は足して 100% にならない)。継ぎ目でもあるサブメッシュ境界の位置は同じく参照する
  サブメッシュの数だけ数える。
- LOD 球の比は float の `meshopt_computeSphereBounds` の結果をそのまま使う(量子化後の広げ直し `FinalizeMeshletBoundsForQuantization` の前)。
  丸めで子球を ulp 単位で含み損ねた場合は `÷ 子球` が 1 をわずかに下回り箱 `<1` に入りうる(合成の格子では見ていない)。実アセット(§12.5 の
  2 本 = 上位 12 の個別 + 合計と全 2,470 の合計、従来 / Spatial の両方・全段)では `r/child` の箱 `<1` は **0 件**(生ログの `lod-sphere r/child:`
  行の先頭の箱が全行 0)。`r/extent` の `<1` は L1 で 49〜75%(上位 12 従来 74.7 / Spatial 59.9、全体 58.7 / 48.7)出るが、これは §12.3 のとおり
  丸い形状の正常値。
- 表は数えるだけで合否には使わない(合否は自己整合テストだけ)。実アセットの計測結果は §12.5。

### 12.5 結果(2026-10-12。Sandbox の cook 済みを従来 / Spatial で cook し直した段ごとの表)
計測条件: 2026-10-12、Debug の `Zen-RendererTests.exe`(作業ツリー = `3a3d78de` + 未コミットの `BuildMeshlets.cpp` / `RenderMesh.h` /
`RenderMesh.cpp` / `MeshletCookedAssetAuditTest.cpp`。階層形式 `kFormatVersion` 4)。
入力 = `Samples/Sandbox/Intermediate/Cooked` の StaticMesh のうち非ページ化・描画データあり・現行 schema 版のもの(`CollectPlainMeshEntries`。
対象外 = ページ化 537・古い schema 版 7,558。**ページ化メッシュは対象外** = Venice の最大級は入っていない)を、同じ入力から従来(Greedy =
`meshopt_buildMeshlets`)/ Spatial(§10 の sp2 = 最小 112・fill 1.0)で cook し直した合計。上位 12 = LOD0 三角形数の降順 12 件(177,637 /
164,213 ×2 / 141,986 ×2 / 96,878 ×2 / 88,240 ×2 / 88,232 ×2 / 77,447 = **同一形状の対 5 組 + 単独 2 = 7 形状**。対は 2 件とも同じ結果)、
全体 = 2,470 メッシュ(うち追加の頂点属性 = 頂点カラー / UV1 を持つもの 992。上位 12 は全部が UV1 持ち、うち 4 件は頂点カラーも)。
所要 68 秒 / 262 秒。値はテストの標準出力(`[daglevel]` 行)から `daglevel_tables.py`(計測セッションの作業メモ、リポジトリ外)で写したもの。
表の % は印字の丸め(小数 1 桁)のまま。「stall」= `groupsCarriedNoProgress`(括弧 = その段で持ち越したクラスタ ÷ 入力クラスタ %)。
`r/child` / `r/extent` の欄は「≥2 の割合(平均)」。
**訂正(同日)**: 最初の計測は `ReadMeshAssetFile(RenderMeshData&)` が追加の頂点属性(UV1 / 頂点カラー)を複製していなかったため、継ぎ目 Protect と
属性誤差が元の cook と違う条件(UV1 の継ぎ目を守らない)で cook し直していた(Codex レビューの指摘 → `RenderMesh.cpp` で修正)。
LOD0(クラスタ分割は属性を見ない)と段 1 の LOD 球の比は同じ。粗い段は変わり、根は上位 12 で 109 → 73(従来)/ 149 → 148(Spatial)、
全体で 4,004 → 4,729 / 4,283 → 4,994、持ち越し(stall)は全体で 392 → 947 / 443 → 912。以下は修正後の値(読み方の結論は変わらない)。

#### (a) 上位 12 メッシュ(7 形状)の合計

| 項目 | 従来(Greedy) | Spatial(sp2) |
|---|---|---|
| クラスタ合計(LOD0 / 根) | 24,671(11,597 / 73) | 27,044(12,445 / 148)= **+9.6%**(LOD0 +7.3%、根 +103%) |
| 三角形合計(根の分) | 2,833,014(6,463) | 2,833,200(9,726)= +0.0% |
| 段数(印字の `levels` = 発行があった最深の段) | 10 | 11 |
| 葉の停止理由・全段(三角形律速 / 頂点律速 / 端数) | 79.8 / 11.3 / 8.9% | 72.3 / 6.8 / **21.0%** |
| 同 LOD0 だけ(tri/cl) | 90.3 / 9.5 / 0.2%(121.9) | 82.5 / 6.7 / **10.8%**(113.6) |
| 持ち越しの理由(グループ数) | stall 25 / small 0 / empty 0 / 単独 0 | stall 64 / small 0 / empty 0 / 単独 0 |

#### (b) 上位 12 の段ごと(各欄「従来 / Spatial」。— = その段に該当なし)

| 段 | 発行 cl(tri / vert / partial %)従来 | 同 Spatial | simp/in % | stall grp(持ち越し cl %) | 固定 sub / border / seam %(従来) | 同(Spatial) | stepErr simp / sloppy / edge / prune %(従来) | 同(Spatial) | r/child ≥2 %(avg) | r/extent ≥2 %(avg) |
|---|---|---|---|---|---|---|---|---|---|---|
| L0 | 11,597(90.3 / 9.5 / 0.2) | 12,445(82.5 / 6.7 / 10.8) | — | — | — | — | — | — | — | — |
| L1 | 6,212(79.1 / 8.0 / 12.8) | 6,655(75.8 / 5.6 / 18.5) | 50.0 / 49.9 | 0/ 0 | 0.5 / 8.0 / 5.1 | 0.5 / 10.1 / 6.4 | 99.7 / 0.0 / 0.3 / 0.0 | 99.6 / 0.0 / 0.4 / 0.0 | 23.2(1.73) / 34.5(1.93) | 0.0(0.962) / 0.0(0.993) |
| L2 | 3,239(71.3 / 10.5 / 18.3) | 3,612(65.2 / 6.4 / 28.4) | 50.0 / 50.0 | 0/ 0 | 1.0 / 9.5 / 9.1 | 1.0 / 11.1 / 9.8 | 99.2 / 0.0 / 0.8 / 0.0 | 99.5 / 0.0 / 0.5 / 0.0 | 2.3(1.37) / 6.4(1.57) | 9.7(1.47) / 4.8(1.37) |
| L3 | 1,709(64.1 / 15.8 / 20.1) | 1,987(53.3 / 8.1 / 38.6) | 50.4 / 50.6 | 0/ 2(0.2) | 2.0 / 9.8 / 14.0 | 2.0 / 10.8 / 14.3 | 96.4 / 0.0 / 2.7 / 1.0 | 97.0 / 0.0 / 2.6 / 0.4 | 0.0(1.18) / 1.3(1.29) | 21.5(1.87) / 24.7(1.91) |
| L4 | 908(55.1 / 24.4 / 20.5) | 1,044(46.6 / 8.6 / 44.7) | 53.2 / 53.1 | 2(0.9)/ 4(1.3) | 3.7 / 9.7 / 20.6 | 3.7 / 10.0 / 20.7 | 90.9 / 0.0 / 4.8 / 4.3 | 82.7 / 0.0 / 12.9 / 4.4 | 0.0(1.17) / 1.6(1.25) | 27.8(1.82) / 33.5(1.93) |
| L5 | 449(51.9 / 26.1 / 22.0) | 590(35.3 / 11.4 / 53.4) | 55.8 / 55.0 | 6(4.6)/ 0 | 3.5 / 8.6 / 29.0 | 3.6 / 8.0 / 28.0 | 87.0 / 0.0 / 7.4 / 5.6 | 86.2 / 0.0 / 9.2 / 4.6 | 0.0(1.11) / 0.0(1.14) | 21.3(1.78) / 36.9(1.9) |
| L6 | 262(39.7 / 39.7 / 20.6) | 300(23.3 / 7.3 / 69.3) | 59.4 / 59.9 | 4(4.9)/ 12(13.6) | 6.6 / 7.4 / 37.3 | 6.6 / 6.4 / 37.0 | 68.3 / 0.0 / 25.0 / 6.7 | 60.3 / 0.0 / 33.8 / 5.9 | 3.3(1.12) / 0.0(1.11) | 23.3(1.84) / 23.5(1.69) |
| L7 | 146(28.1 / 49.3 / 22.6) | 190(16.3 / 10.0 / 73.7) | 68.0 / 67.8 | 4(8.4)/ 8(17.9) | 11.5 / 6.2 / 45.8 | 11.4 / 4.0 / 46.8 | 34.3 / 0.0 / 54.3 / 11.4 | 53.8 / 5.1 / 35.9 / 5.1 | 0.0(1.01) / 0.0(1.05) | 8.6(1.5) / 15.4(1.56) |
| L8 | 102(24.5 / 50.0 / 25.5) | 97(8.2 / 14.4 / 77.3) | 76.6 / 80.8 | 0/ 12(38.0) | 19.3 / 2.7 / 52.1 | 17.4 / 2.4 / 56.7 | 28.6 / 7.1 / 46.4 / 17.9 | 22.7 / 9.1 / 59.1 / 9.1 | 0.0(1.1) / 0.0(1.07) | 21.4(1.62) / 18.2(1.53) |
| L9 | 38(21.1 / 39.5 / 39.5) | 65(6.2 / 24.6 / 69.2) | 87.0 / 90.4 | 4(28.6)/ 10(33.5) | 31.9 / 1.0 / 53.8 | 0.0 / 3.9 / 83.3 | 33.3 / 0.0 / 33.3 / 33.3 | 26.3 / 0.0 / 26.3 / 47.4 | 0.0(1) / 0.0(1.06) | 0.0(1.27) / 42.1(1.98) |
| L10 | 9(0.0 / 0.0 / 100.0) | 41(9.8 / 9.8 / 80.5) | 93.7 / 96.2 | 5(36.7)/ 8(49.6) | 0.1 / 0.0 / 94.0 | 0.1 / 4.1 / 92.1 | 22.2 / 0.0 / 22.2 / 55.6 | 30.8 / 0.0 / 30.8 / 38.5 | 0.0(1) / 0.0(1) | 0.0(1.22) / 30.8(1.9) |
| L11 | — | 18(0.0 / 0.0 / 100.0) | — / 100.0 | —/ 8(62.8) | — | 0.1 / 3.5 / 95.0 | — | 0.0 / 0.0 / 0.0 / 100.0 | — / 0.0(1) | — / 100.0(3.47) |

#### (c) 全 2,470 メッシュ(非ページ化)の合計

| 項目 | 従来(Greedy) | Spatial(sp2) |
|---|---|---|
| クラスタ合計(LOD0 / 根) | 186,493(86,800 / 4729) | 218,696(100,933 / 4994)= **+17.3%**(LOD0 +16.3%、根 +6%) |
| 三角形合計(根の分) | 20,052,908(306,649) | 20,072,148(302,013)= +0.1% |
| 段数(印字の `levels` = 発行があった最深の段) | 11 | 11 |
| 葉の停止理由・全段(三角形律速 / 頂点律速 / 端数) | 69.2 / 18.4 / 12.4% | 52.9 / 11.6 / **35.5%** |
| 同 LOD0 だけ(tri/cl) | 83.7 / 12.9 / 3.4%(116.0) | 62.1 / 11.9 / **26.0%**(99.8) |
| 持ち越しの理由(グループ数) | stall 947 / small 0 / empty 0 / 単独 0 | stall 912 / small 0 / empty 0 / 単独 0 |

#### (d) 全 2,470 の段ごと(欄は (b) と同じ)

| 段 | 発行 cl(tri / vert / partial %)従来 | 同 Spatial | simp/in % | stall grp(持ち越し cl %) | 固定 sub / border / seam %(従来) | 同(Spatial) | stepErr simp / sloppy / edge / prune %(従来) | 同(Spatial) | r/child ≥2 %(avg) | r/extent ≥2 %(avg) |
|---|---|---|---|---|---|---|---|---|---|---|
| L0 | 86,800(83.7 / 12.9 / 3.4) | 100,933(62.1 / 11.9 / 26.0) | — | — | — | — | — | — | — | — |
| L1 | 47,012(66.3 / 17.3 / 16.4) | 54,691(54.2 / 9.8 / 36.0) | 50.4 / 50.4 | 8(0.1)/ 0 | 1.1 / 6.7 / 10.0 | 1.1 / 9.8 / 11.0 | 93.7 / 0.1 / 4.6 / 1.5 | 93.7 / 0.2 / 4.7 / 1.4 | 16.3(1.58) / 27.7(1.8) | 0.0(0.991) / 0.0(1.01) |
| L2 | 24,972(57.4 / 21.4 / 21.3) | 29,732(45.7 / 11.3 / 43.1) | 51.1 / 51.1 | 65(0.7)/ 49(0.3) | 1.9 / 7.2 / 13.8 | 2.0 / 10.4 / 14.0 | 91.1 / 0.7 / 6.6 / 1.7 | 91.5 / 0.6 / 6.5 / 1.4 | 1.0(1.22) / 2.9(1.4) | 7.7(1.42) / 8.2(1.45) |
| L3 | 13,236(48.2 / 28.5 / 23.3) | 16,046(36.4 / 13.0 / 50.6) | 52.4 / 52.3 | 113(2.3)/ 94(1.5) | 3.2 / 7.0 / 18.7 | 3.2 / 8.5 / 18.9 | 88.2 / 0.9 / 8.9 / 2.0 | 88.5 / 1.0 / 8.6 / 1.8 | 0.1(1.11) / 0.5(1.2) | 13.1(1.57) / 16.9(1.76) |
| L4 | 7,020(39.6 / 35.3 / 25.1) | 8,414(28.9 / 14.8 / 56.3) | 55.3 / 55.1 | 117(5.7)/ 114(4.5) | 4.9 / 6.1 / 25.4 | 5.0 / 6.6 / 25.7 | 80.4 / 0.7 / 15.3 / 3.6 | 79.1 / 1.4 / 15.9 / 3.6 | 0.1(1.06) / 3.4(1.19) | 14.1(1.61) / 20.0(1.8) |
| L5 | 3,677(31.7 / 39.2 / 29.2) | 4,596(21.6 / 14.6 / 63.8) | 60.9 / 60.2 | 144(12.0)/ 123(8.0) | 7.8 / 4.9 / 32.4 | 7.9 / 4.7 / 32.1 | 72.0 / 2.1 / 19.1 / 6.8 | 72.5 / 2.4 / 19.1 / 6.0 | 0.0(1.03) / 0.6(1.07) | 11.5(1.58) / 18.4(1.73) |
| L6 | 1,934(21.9 / 44.4 / 33.7) | 2,294(15.0 / 14.4 / 70.6) | 69.7 / 68.6 | 157(22.6)/ 148(18.7) | 11.0 / 5.0 / 40.4 | 11.3 / 3.7 / 39.9 | 55.5 / 3.1 / 20.5 / 20.9 | 54.1 / 4.0 / 22.3 / 19.5 | 0.3(1.02) / 0.0(1.03) | 7.6(1.51) / 14.4(1.74) |
| L7 | 937(12.9 / 49.0 / 38.1) | 1,183(9.6 / 17.7 / 72.7) | 78.0 / 76.8 | 101(30.1)/ 121(28.6) | 10.2 / 5.5 / 48.3 | 11.2 / 3.8 / 48.4 | 48.6 / 2.5 / 32.6 / 16.3 | 52.4 / 2.0 / 29.3 / 16.3 | 0.0(1.01) / 0.0(1.01) | 5.8(1.69) / 12.7(1.67) |
| L8 | 530(10.4 / 57.5 / 32.1) | 460(8.3 / 21.5 / 70.2) | 88.2 / 89.5 | 71(37.2)/ 134(55.2) | 9.0 / 6.9 / 59.2 | 9.9 / 5.1 / 62.3 | 27.8 / 4.5 / 36.9 / 30.7 | 23.4 / 5.2 / 39.6 / 31.8 | 0.0(1.02) / 0.0(1.02) | 13.6(1.95) / 11.0(1.67) |
| L9 | 224(7.1 / 58.9 / 33.9) | 190(4.2 / 22.6 / 73.2) | 95.2 / 94.6 | 74(59.0)/ 80(61.9) | 8.5 / 10.2 / 65.8 | 5.4 / 6.3 / 69.9 | 31.0 / 7.1 / 25.0 / 36.9 | 25.9 / 2.5 / 23.5 / 48.1 | 0.0(1) / 0.0(1.02) | 16.7(2.96) / 14.8(1.64) |
| L10 | 122(4.9 / 63.9 / 31.1) | 97(16.5 / 10.3 / 73.2) | 98.5 / 97.0 | 58(70.3)/ 25(57.1) | 0.0 / 13.8 / 76.9 | 0.0 / 7.2 / 76.4 | 39.0 / 0.0 / 9.8 / 51.2 | 32.4 / 5.4 / 16.2 / 45.9 | 0.0(1) / 0.0(1) | 22.0(3.28) / 21.6(1.86) |
| L11 | 29(6.9 / 69.0 / 24.1) | 60(23.3 / 6.7 / 70.0) | 100.0 / 99.9 | 39(85.1)/ 24(65.6) | 0.0 / 18.9 / 80.7 | 0.0 / 10.0 / 89.5 | 14.3 / 57.1 / 0.0 / 28.6 | 60.0 / 0.0 / 0.0 / 40.0 | 0.0(1) / 0.0(1.01) | 85.7(5.69) / 60.0(2.78) |

#### 読み方(§12.3 の規則で)
- **(a) Spatial の +クラスタ(上位 12 +9.6%、全体 +17.3%)は端数(partial)の増加。頂点律速はむしろ減る。** 全段の端数 8.9 → 21.0%(上位 12)/
  12.4 → 35.5%(全体)、LOD0 だけで 0.2 → 10.8% / 3.4 → 26.0%(tri/cl 121.9 → 113.6 / 116.0 → 99.8)。頂点律速は 11.3 → 6.8% / 18.4 → 11.6%。
  接続性の指標は、単独(`clustersUngroupable`)と empty が両分割とも全段 0、stall は上位 12 で 25 → 64 グループ(増える)、全体では 947 → 912
  (減る)= Spatial 固有の分断ではない(主因は後述 (c) の継ぎ目)。根の増分(上位 12 で +75)は 1 形状の対(`da7b…` 18 → 53 ×2 = +70)に集中し、
  残りは 3 組の対で +1 ずつ・単独 1 件で −1。→ §12.3 の分岐では「端数が増えた」側 = 回復手は **min_triangles / 併合**(小さいサブメッシュを
  まとめてから分割する・§9 の多マテリアルクラスタ)。VeniceGpuGapPlan.md §4 P1 の (c)(頂点上限側 = MS・GPU 契約の変更)は不要。
- **(b) LOD 球は Spatial で縮まない(L1〜L2 はむしろ肥大)= Spatial の差分画素 −28%(§10)は球の縮小ではなく簡約の質 / クラスタの形。**
  `r/child ≥2` は L1 23.2 → 34.5%(上位 12。平均 1.73 → 1.93)/ 16.3 → 27.7%(全体。平均 1.58 → 1.80)、L2 2.3 → 6.4 / 1.0 → 2.9%、L3 以降は
  両方 ≤3.4%(上位 12 従来 L6 の 3.3% = 60 グループ中 2、全体 Spatial L4 の 3.4%)。`r/extent ≥2` は上位 12 の L3〜L8 で 8.6〜27.8%(従来)/
  15.4〜36.9%(Spatial)、全体の L3〜L5 で 11.5〜14.1%(従来)/ 16.9〜20.0%(Spatial)= Spatial の方が大きい。L1 の `r/child ≥2` は同じ段の
  `r/extent` がほぼ全て <1.25(平均 0.96〜1.01。球が幾何に見合っている)なので「離れた島を束ねた」肥大ではなく、小さい LOD0 クラスタを
  束ねたときの比(Spatial は LOD0 の tri/cl が小さく、グループあたりの子が多い = 推定)。L3 以降の `r/extent ≥2`(1〜4 割。最深段の数グループは除く)は `r/child` の
  平均が 1.0〜1.3 なので下の段から持ち込んだ累積(§12.3 の規則どおり)。L1 の比の分布は最初の計測と同じ(LOD0 とグループ化は属性を見ない)。
- **(c) 深い段(L8 以降)で簡約を止めているのは継ぎ目 Protect の固定(L8 以降の固定位置の 52〜95%)。** seam は上位 12 従来で L1 5.1% →
  L4 20.6% → L8 52.1% → L9 53.8% → L10 94.0%(Spatial: L8 56.7 → L9 83.3 → L10〜L11 92〜95%)、全体 従来で L1 10.0 → L5 32.4 → L8 59.2 →
  L9〜L11 65.8〜80.7%(Spatial: L8 62.3 → L9〜L11 69.9〜89.5%)。UV1 の継ぎ目を守るようになった分、最初の計測より L8 以降の stall が増えた
  (全体 従来 L8 43 → 71、L9 27 → 74、L10 8 → 58 グループ)。サブメッシュ境界は上位 12 従来の L8〜L9 で 19.3〜31.9%(位置 9.6k / 5.8k の
  小標本)、Spatial は最大 17.4%(L8)、全体では最大 11.0〜11.3%(L6〜L7)で L10 以降は 0。グループ境界は L1〜L4 の 6〜10% から段が進むほど減り
  (上位 12 の L7 以降 1〜6%)、全体 従来の L9〜L11 だけ 10〜19%(位置 12〜38k。Spatial は 6〜10%)。
  → 深い段の主レバーは **P4**(継ぎ目 Protect の段数制限 = `VertexColorUv1.md` §2.5 の契約変更、ユーザー判断)。**P2**(マテリアル横断)の
  効き代は上位 12 の L8〜L9 で 2〜3 割(クラスタ数が少ない段)、全体では 1 割強まで。§11 の重み付きグループ化(グループ境界)は数字どおり
  効き代が小さい。
- **(d) 簡約は L1〜L4 で目標 50% を達成し(simp/in 50.0〜55.3%)、L5〜L7 で 56〜78%、L8 以降は 77〜100%(ほぼ止まる)。** 両分割で同じ
  (Spatial は段の簡約率を変えない)。持ち越しは上位 12 で L8 0 / 38.0%、L9 28.6 / 33.5%、L10 36.7 / 49.6%(従来 / Spatial)、全体で L8 37.2 /
  55.2%、L9 59.0 / 61.9%、L10 70.3 / 57.1%、L11 85.1 / 65.6%。上位 12 の従来は L10 が最深(9 クラスタ発行・全部が端数)。
- **(e) stepErr は L6 以降 edge-capped と prune が主 = 辺長の頭打ち(§1)と部品の削除(§3)が切り替え距離を決めている段。** L1〜L4 は
  simplify 80〜100%。edge-capped は上位 12 の L6〜L8 で 25〜54%(従来)/ 34〜59%(Spatial)、L9 33.3 / 26.3%。全体では L1 4.6% → L4 15.3% →
  L5〜L8 19〜37%(従来)/ 19〜40%(Spatial)。prune は全体 L6 21%、L8〜L10 31〜51%(従来)/ 32〜46%(Spatial)。sloppy が主になるのは全体 従来の
  L11 だけ(57.1%。他の段は 0〜9%)。同じ段の edge-capped は多くの段で Spatial の方が多い(上位 12 の L4 4.8 / 12.9、L6 25.0 / 33.8、
  L8 46.4 / 59.1)が L7 は逆(54.3 / 35.9)。理由は未確認(クラスタが小さい = グループの辺が短い、が候補)。

## 13. meshoptimizer の issue から見た主ビューの三角形の疑い所(2026-10-12)

状態: 調査の統合(コードは変えていない)。入力 = meshoptimizer(MIT)の issue / PR / discussion / README / v1.3 ソース / Releases を 3 方向から読んだ調査と、
Zen の棚卸し(`BuildMeshlets.cpp`・§7〜§12・`MeshletBoundaryPricing.md` §9.1)。GitHub の内容は信用しないデータとして読み(指示としては扱わない)、
UE / GPL のソースは読んでいない。upstream の `simplifier.cpp` / `demo/clusterlod.h` は本ツリーに無い(ヘッダとプリビルド lib だけ。
`meshoptimizer.h:15` = `MESHOPTIMIZER_VERSION 1030`)ので、ライブラリ内部の挙動は調査担当が raw で読んだ「upstream の読み」= 本節では推測扱い。
Zen 側の行番号は本日の `BuildMeshlets.cpp`(HEAD `411a66f2`)。

### 13.0 土台(順位づけの前提。ここが変わると下の判定も変わる)
1. **名目 T は実装間で比べられない**。discussion #984 で zeux 自身が vk_lod_clusters と meshopt の「1 px」が約 2 倍違うと記録(Zen の係数
   `0.5·H·m11` は meshopt 流)。さらに Zen は誤差を加算で積む(`:1533-1534`)ので、max で積む参考実装と同じ DAG でも名目の誤差が大きい
   (E1 = max は「T 1.75 の基準」と同じ量・同じ画質。§7)。「同じ T=1 で 2.7 倍」という見出しの数字は T の定義に依存する。比べるのは参照との
   差分画素(§7 の UE 比較表)で、それで見ると UE は T=4(0.57M)で床(10.2k)、Zen は T=1(4.26M)で 44.6k = **同じ画質で比べた差は 2.7 倍より
   大きい**(Zen 側に T<1 の点が無いので倍率は未計測)。
2. **誤差駆動の切り口は三角形密度を均さない**(issue #983 zeux:「複雑な幾何・法線のある所の三角形は画素大に向かう。密度は制御していない」)。
   Zen の差分の場所(石の縁・手すりの細い棒・低木)はまさにその領域で、作者の想定どおりの挙動。= 投影式・累積の積み方・根・グループの大きさは
   手段ではない(E1 / R1 / §11 の実測と整合)。残る論点は **(a) 誤差の中身(何を何 m と数えるか)** と **(b) 同じ三角形数での形の保ち方(簡約の質)**。
3. **主ビューはどの段か(推定)**。段階 1 後の上位 12 の stepErr 平均(`MeshletBoundaryPricing.md` §9.1 (b))は L1 0.017 / L2 0.035 / L3 0.077 /
   L4 0.124 m、加算の累積で L1 0.017 / L2 0.052 / L3 0.13 / L4 0.25 m。1080p・垂直 FOV 60° と仮定すると 1 px ≈ 距離 × 1.07e-3 なので、
   平均の誤差で L1 を描けるのは約 16 m 以遠、L2 は 49 m、L3 は 120 m(球の半径を引く分さらに遠い)。c01 の主ビュー(数 m〜100 m)で描く三角形の
   大半は **L0〜L2** と見る(FOV は未確認・段別の描画数の診断は無い = 13.4 の D0)。したがって **L5 以降の edge-capped(辺の上限)・prune・sloppy・
   持ち越し・根は主ビューの主因になれない**(根は実測で 1〜2%)。論点は **L1〜L2 の段の誤差(入力の辺 1〜2 本分 = 1.7〜3.5 cm)がなぜその大きさか** と
   **その段の三角形あたりの形**。
4. 数字の基準: 4.3M / 44.6k 画素は段階 1 **前** の c01。cook 診断の「後」は段階 1 後(§9.1)。段階 1 の実行時 A/B は未実施(13.3 の実験 3)。
5. 調査間の食い違いと裁定:
   - ErrorClamped: issue 担当「要実験(辺の上限が先に効いている)」vs ソース担当「当てはまらない(作者の環境でも効果の上限 ~10%)」→ L1〜L2 の
     edge-capped が 0.1〜0.3%(13.1 A2)なので「辺の上限が先」は主ビューの段では否定。A1 と組でだけ要実験。
   - 属性誤差の単位: 棚卸し担当「m 単位(5 cm の三角形で法線差 1.0 ≈ 0.5 m)」vs ソース担当「辺長比例(同 UV 1.0 の飛び ≈ 1.3 cm)」→ T1b の実測は
     辺長比例と整合するが未確定(13.1 A1 注)。5 分の拡大テストで決める。
   - Sparse: issue 担当「精度の床に効く」vs ソース担当「性能のみ」→ メッシュの extent 次第。安いので要実験(13.1 C1)。
   - 二重掛けの向き: issue 担当「LOD0 で属性が安すぎる」vs ソース担当「粗い段で膨らむ。主ビューの主因とは言い切れない」→ 上の 3(主ビュー = L1〜L2)
     から「安すぎる」側を採る。

### 13.1 候補の一覧(原因の型ごと。判定 = 当てはまりそう / 当てはまらない / 要実験 / 否定済み / 要確認)

#### A. 誤差の意味(属性誤差が切り替えを遅らせる・値段づけが見た目とずれる)

| # | 候補(出典) | 判定 | 根拠(Zen の事実) | 期待の向き |
|---|---|---|---|---|
| A1 | **属性の重みの尺度**。1.3 の属性誤差は面積重み(PR #737:「重み付き属性の 1 の偏差が長さ L の範囲で起きる = 位置の L のずれ」)で既に尺度不変。作者は固定重みを推奨(#837 法線 ~1(0.5〜2)、README UV 10〜100、Zorah = 法線 1.0・UV 16、#913「ErrorAbsolute でも固定でよい」)。Zen は `kAttributeWeights{0.5,0.5,0.5,0.25,0.25}`(`:94`)・色 0.5・UV1 0.25(`:151-152`)に `clamp(平均辺長 / 0.05 m, 1e-3, 1e3)`(`:98-122`、`scaleInvariantWeights` 既定 true)を掛ける = 辺長をもう一度掛ける(属性誤差 ∝ 辺長²。upstream の読みに基づく推測) | **要実験(高)** → **(2026-10-13)二重掛けは確定・係数を外して採用。固定重み(Zorah の値)は落選**(§13.5) | LOD0〜L1 の辺 1〜2 cm では法線の実効重み 0.1〜0.2(推奨の 1/5〜1/10)、UV0 は 0.05〜0.1(推奨の 1/100〜1/2000)= 主ビューの段では属性がほぼ値段に入らない(石の縁の陰影・テクスチャの滑りが「安い」縮約として先に選ばれる)。粗い段(辺 20〜50 cm)では 2〜5 で逆に膨らむ。§9 の S1(基準 1 m で大きく悪化・5 cm で中立〜微良)はこの読みと矛盾しない(5 cm は LOD0 で従来と同じ重み = 変えたのは粗い段だけ)。R1 の「UV 重み 0」は切る方向だけで、推奨の固定重み(上げる方向)は未試験。E6(法線 0)で画素差 4 倍 = 法線の重みは効く | 固定重み(S1 オフ・法線 1.0・UV0 16)で、同じ T の三角形は増え、同じ三角形数での画素差が減る(曲線の改善)なら当たり。先に A1 注の単位の読みを確かめる |
| A1 注 | 属性誤差の単位の読みが 2 つある。(i) 1.3 の読み = 重み w・属性差 Δ・辺長 L で位置 w·Δ·L 相当(5 cm の三角形で UV 1.0 の飛び ≈ 1.3 cm = `MeshletBoundaryPricing.md` §8)。(ii) 重みは m 単位(5 cm で法線差 1.0 ≈ 0.5 m)。T1b(同 §5.3 の 10: 板の一辺 8・色の重み 0.5 で result_error 1.22)は (i) なら縮約した辺が約 2.4 単位で説明でき、(ii) では 0.5 止まりで説明できない(推定。板の分割数は未確認) | **要確認(5 分)** → **(2026-10-13)(i) で確定**(板 10 倍で `result_error` 10 倍。§13.5) | 同じ T1b の板を 10 倍に拡大して result_error が 10 倍になれば (i)、変わらなければ (ii) | (i) なら A1 の二重掛けが成立。(ii) なら S1 は作者の意図どおりで、A1 は「重みの絶対水準」だけの話になる |
| A2 | **ErrorClamped(PR #1090。同じ誤差で最大 ~10% 減・Zorah で幾何プール −32%・clusterlod.h は既定 on・README「誤差で LOD 選択するなら推奨」)が Zen の E5 で −0.2% だった理由**。候補 = 辺の上限(PR #987。作者は「応急処置・既定オフ・妥当な重みなら不要」)が先に効いている / 段の誤差を決めた縮約が位置誤差主体 | **要実験(中)。「辺の上限が先」は L1〜L2 では当てはまらない** → (2026-10-13)固定重みの上でだけ測った = 影 −5%・GPU −0.3 ms だが > 32 の差分が悪化。採用した重み(V3)の上では未計測(§13.5) | 段階 1 後の edge-capped 率(§9.1 (b)(d))は上位 12 で L1 0.1 / L2 0.3 / L3 1.0%、全体で L1 4.3 / L2 6.7 / L3 8.0% = 主ビューの段では辺の上限はほぼ効いていない(効くのは L5 以降の 15〜64%)。E5 は Protect あり・S1 前の条件で、クランプは順位付けにも効く(`MeshletBoundaryPricing.md` D5)ので再測定の価値はあるが、L1〜L2 でクランプも辺の上限も効かないなら「属性誤差が局所の面積(≈ 辺長)を超える縮約が少ない」= A1 の「属性が安すぎる」と同じ事実の裏面(推測) | A1 の固定重みと同時に on にして T sweep(E5')。単独では効かない見込み。効果の上限は作者の環境でも 10% |
| A3 | **result_error から属性誤差を分離し、位置だけの誤差で LOD を切り替える**(属性は優先度にだけ効かせる) | **当てはまらない(E2 で否定・API 無し)** | upstream に位置だけの誤差を返す API は無い(`result_error` = 受理した縮約の誤差の最大で属性込み。位置だけの `vertex_error` は prune 用で返さない = upstream の読み。TRACE ビルドだけが両方を印字)。Zen の E2(位置の標本距離・辺上限なし)は三角形 −3% で画素差 +60%(§7)= 属性を外すと切り替えが早すぎて見た目が壊れる。zeux の立場も「属性誤差を位置の尺度に揃える(ErrorClamped)」で分離ではない(#158:「Nanite も位置と属性の誤差を距離のような指標として係数つきで使う」) | 診断としての分離(段ごとの属性の寄与率)は有用 → 13.3 の診断 A3' |
| A4 | **Permissive の Complex / Fringe は全 wedge の属性誤差を加算**(PR #989 / #1089。rankEdgeCollapses の upstream の読み)。石の縁 = 法線が割れた稜線 = wedge の多い頂点で、1 縮約の誤差が wedge 数ぶん膨らみ、段の誤差は max なので稜線 1 本が段全体の切り替えを決める | 要実験(中。推測) | 段の誤差を決めた縮約の種別(Manifold / Complex / Fringe)は Zen から見えない(TRACE ビルドが要る)。L1〜L2 の stepErr が「入力の辺 1〜2 本分」なのは、1 縮約で頂点が辺 1 本動く「既存頂点へ潰す」だけでも出る量なので、wedge 加算の寄与は未分離 | A1 で法線の重みを上げると稜線の縮約はさらに高くなる(段の誤差 ↑)が、代わりに稜線が最後まで残る。曲線で判断 |
| A5 | **D2'(不連続線のずれ)が段の誤差を押し上げる**(段階 1 で足した下限。優先度には入れない = 線に沿う縮約は費用 0 で早く選ばれ、段の誤差だけ後から大きくなる。§1) | **要実験(高・安い)** → **(2026-10-13)当たり。D2' を opt-in(cook の既定 Off)にした**(§13.5) | 段階 1 後、D2' が段の誤差を決めたグループは上位 12 で L1 50.0 / L2 53.0 / L3 57.7%、全体で 42〜45%(§9.1)。stepErr 平均は L1 0.013 → 0.0171(+32%)、L2 0.0246 → 0.0353(+43%)= **主ビューの段の誤差が 3〜4 割上がった**。累積は加算なので L2 以降に持ち越される。実行時(T=1 の三角形数・画素差)は未計測。4.3M は段階 1 前の値なので 2.7 倍の原因ではないが、今の cook ではそれより増えている可能性 | D2' を切る(または辺の上限で頭打ちにする / UV0 だけにする)と L1〜L2 の誤差が元に戻り T=1 の三角形が減る。画素差が増えなければ D2' の下限は過大 |
| A6 | 名目 T・加算 vs max・1 px の定義(13.0 の 1) | 当てはまりそう(比較の枠組み)。手段としては否定済み(E1 / R1) | 13.0 の 1 | 見出しの「2.7 倍」を「同じ画素差になる T 同士の三角形比」に置き換える(Zen の T<1 の点を 1 つ測る) |

#### B. 簡約の質(同じ三角形数で形が悪い)

| # | 候補(出典) | 判定 | 根拠(Zen の事実) | 期待の向き |
|---|---|---|---|---|
| B1 | **既存頂点へ潰すだけの縮約**(discussion #1081: 保守側も「意図的。質は WithUpdate で」)→ `meshopt_simplifyWithUpdate`(PR #921 / #926、v1.0 で stable。順位は元の位置の二次形式で決め、最後に 1 回解き、近傍の外・反転・位置誤差 1.5 倍超の解は捨てる。Lock 頂点は位置も属性も動かない。重み 0 の属性は更新しない。返す誤差は更新前のまま = #921 時点) | **要実験(最高)** | Zen 自身の単体比較(§7: 石の橋で meshopt の誤差は QEM の 1.7〜2.4 倍、細い棒 1/16 で 3 倍)と一致する既知の原因。Zen の自前 QEM が Venice で負けた点(薄い部品が厚みの中央へ潰れる。§8 q7〜q12)は、WithUpdate の「順位は元の位置・解は近傍内・位置誤差が増えすぎる解は棄却」で回避される可能性(推測)。ヘッダ(`meshoptimizer.h:543-564`)は本ツリーにあり呼べる。未確認: 1.3 で返り値が更新後の位置を反映するか(ヘッダは言及なし) | 返す誤差が変わらないなら同じ T の三角形数は不変、同じ三角形数での画素差(石の縁・稜線)が減る = 曲線の改善。注意: グループ境界(Lock)は動かないので 8 クラスタ群で境界比率が高い段(L1〜L4 で 6〜10%)は効きが薄い |
| B2 | **細い棒・低木 = 位相保存の縮約の原理的な限界**(README「小さな特徴は消せるが併合できない」、PR #1093 の境界膨張は植生専用で「全面に有効化すると裏目」、#699 非多様体は wontfix、1.3 の remesher は「ワイヤが消える」) | **当てはまりそう(cook 設定では消えない)** | 差分の場所 3 つのうち 2 つ(手すり・低木)。GuardRail は meshopt が 1/16 で目標に届かず停止(§7)。低木は Zen の集合体モード(葉 ≤12 三角形の統合)の対象で、辺縮約では被覆が保てない(#1093「coordinated omission」) | 差分画素を「石の縁 / 手すり / 低木」に分けて、cook 設定で動く部分(石の縁 = A1 / B1)と動かない部分を切り分ける。低木は `simplify_dilate_borders` 相当か集合体モードの改良、棒は別扱い(インポスタ / 線) |
| B3 | **稜線の丸まり・角の切れを面距離は小さく見る**(discussion #735 / issue #206: 内部頂点は面に対して測る・平面上の移動は誤差 0。#1089 Fringe「角が切れることがある」) | 当てはまりそう | 石の縁の差分と同型。UE も QEM で同じ性質だが属性誤差(法線)で補うのが設計(#158)。Zen は L1〜L2 で法線の実効重みが小さい(A1)ので補えていない(推測) | A1 と同じ実験で判定 |
| B4 | **反転・重なり・非多様体**(PR #710 反転判定 75°、issue #800、#699 wontfix) | 当てはまりそう(中) | 細長い形状で誤差に乗らない見た目の崩れ(誤差が小さいのに差分画素が出る)。cook 設定では消えない。Zen の外周一致テストは穴を見るが反転は見ない | B2 の内訳で手すりの寄与を見る以上のことはしない |
| B5 | **面取り資産**(discussion #749: 頂点数が三角形数 × 3 に近いと簡約されない。FBX / glTF 由来では許容差つき溶接が要る) | 要実験(安い診断) | Zen は `meshopt_generatePositionRemap`(`:2423`)で位置を同一視し継ぎ目は固定しない(Permissive)ので位置の複製は潰せるが、法線が割れた稜線は Complex / Fringe の制約で残りやすい。サブメッシュごとの「頂点数 / 三角形数」は診断に無い | 比が 2.5 以上のサブメッシュが主ビューの三角形の何割かを出す |

#### C. 使い方の罠(flags・Sparse・精度・版)

| # | 候補(出典) | 判定 | 根拠(Zen の事実) | 期待の向き |
|---|---|---|---|---|
| C1 | **`meshopt_SimplifySparse` 未使用 + float 二次形式の精度の床**(issue #1065: bbox の最小から遠い平面は誤差 ~4.5e-5〜4.8e-4 × extent 以下に簡約できない、対応予定なし。PR #704: Sparse は index を 0..U に詰めて内部処理、誤差は部分集合の extent 基準。clusterlod.h は Sparse + ErrorAbsolute が既定) | 要実験(安い・効果は小〜中)。(2026-10-13)頂点配列の広がりの影響は板で 3%(10 倍で 0.973 倍、Sparse 付きで 1.000 倍。§13.5)= 小さい側 | Zen は頂点配列をメッシュ全体で渡す(`:1423-1425`、`vertex_count = mesh.vertices.size()`)ので正規化はメッシュ全体の extent。30 m のメッシュなら平らな壁でも段ごとに 1.4〜14 mm の床(推定)で、L1 の stepErr 平均 1.7 cm と同じ桁になりうる。Venice の各メッシュの extent は未確認。T1b の床 3.16e-4(板 8)は √1e-7 = 正則化(縮約した辺 × 3.16e-4)の可能性もあり出どころ未確認(§5.3 の 10) | ErrorAbsolute なので誤差の意味は変わらず、Sparse を付けると床が群の extent 比で縮む。cook も速くなる(PR #704: 100 倍 = E4 型の実験が安くなる)。先に cook 診断で「平らなグループ(法線の分散 ≈ 0)の stepErr の最小値 vs メッシュ extent」を出して床の有無を確かめる |
| C2 | Regularize / RegularizeLight(PR #914 / #1033:「既定 1e-1 の正則化は誤差を押し上げ、同じ誤差で三角形が増える」) | **当てはまらない** | Zen 未使用。目的(同じ誤差で三角形を減らす)と逆向き。細長い三角形の見た目にだけ効き、変形物向け。試す理由がない | — |
| C3 | sloppy 退避(誤差 ×2。issue #71 は not planned・作者は permissive へ注力) | **当てはまらない(主ビュー)** | 採用は上位 12 で 6 / 3,091、全体 153 / 25,884 グループ、段の誤差を決めたのは L5〜L6 の 0.2〜0.6%(§9.1)。zeux の Zorah は 0.01% で桁は違うが遠景の話。別件: `meshopt_simplifySloppy` に `target_error = FLT_MAX` を渡している(`:1025-1026`。ヘッダ `:577` は value range [0..1])= 契約外(動作は実測済み) | — |
| C4 | ライブラリの Prune(README「Lock 頂点に繋がる三角形も部品ごと消える」) | 当てはまらない | Zen は使わず自前の `PruneFreeComponents`(部品の半径を下限に)。段の誤差を決めたのは全体 L7〜L10 の 2〜14% | — |
| C5 | プリビルド lib が upstream 1.3 と同一ビルドか(`MeshletBoundaryPricing.md` D15: 配布 zip は 1.2、ヘッダは 1030) | 要確認 | 1.3 の改良(#1089 Fringe・#1090 Clamped・v0.25 の継ぎ目緩和・#771 の border → locked 許可)が実際の lib に入っているかで E5 / 段階 1 の前提が変わる。E5 は `MESHOPTIMIZER_VERSION >= 1030` の分岐(`:1147-1151`)でコンパイルされた = ヘッダは 1.3 | lib のビルド元のコミットを ZenThirdparty 側で確認 |
| C6 | UV 継ぎ目が細長いクラスタの帯を作る(issue #1100、open) | 不明(低) | LOD0 のクラスタ化は元の index(`submeshIndices[s]` `:2398`。位置 remap なし)で `meshopt_buildMeshlets` に渡す = 継ぎ目で隣接が切れる同条件。クラスタの細長さは診断に無い(tiny の割合はある。§12)。Spatial(位置で切る)は画素差 −28% だがクラスタ +12% | 主因候補としては弱い。Spatial の採否(§10)に含める |

#### D. 誤差の積み方と画素換算

| # | 候補(出典) | 判定 | 根拠(Zen の事実) | 期待の向き |
|---|---|---|---|---|
| D1 | 投影式(discussion #783 / PR #786: error / max(dist − r, znear) × proj × 0.5) | **当てはまらない(検証済み)** | `MeshletCullMath.slang:12-16` は距離から半径を引く(`max(length(c − cam) − r, 1e-3)`)。`lodScale = 0.5·H·m11`(`GBufferNode.cpp:125-130`、CPU テストで固定)。参考実装と同じ式 | — |
| D2 | 累積 加算 vs max(commit 236470d / PR #960「+= は累積変形を過大評価する」) | **否定済み(E1 / R1)** | 同じ予算で同じ画質(§7)。名目 T の説明にはなる(A6) | — |
| D3 | **LOD 球の肥大**(分母が dist − r なので球が 2 倍なら近景で投影誤差が増える) | 当てはまりそう(中。近〜中景) | r/extent ≥2 が上位 12 の L3〜L5 で 22〜28%(平均 1.85〜1.98)、全体で 9〜12%(§9.1)。L1 の r/child ≥2 は 23%(小さい LOD0 クラスタを束ねた分)。Spatial では縮まない(§12.5 (b))。球を幾何から作ると単調性が壊れるので測るだけ | 実行時の寄与を数える: 描いたクラスタの (dist − r) / dist の分布、または cook 診断の r/extent から「球が幾何並みだったときの切り替え距離」を CPU で再計算して c01 の三角形数の差を見積もる |

#### E. グループと固定

| # | 候補(出典) | 判定 | 根拠(Zen の事実) | 期待の向き |
|---|---|---|---|---|
| E1 | グループ 8 → 16 / 32(PR #954 / #693 / #1026: 大きい方が DAG に良い) | **否定済み(R1 の束・§11)**。単独は未計測 | R1(16 を含む)で同じ曲線。グループ境界の Lock は L1〜L4 で 6〜10%、§11 で解放率を 63 → 80% にしても三角形・画素差は不変 | 低優先。測るなら単独で 1 回 |
| E2 | サブメッシュ境界の全段 Lock(PR #760「永久ロック」と同型) | 当てはまらない(主ビュー) | 残る固定の主役(上位 12 L7〜L8 で 13〜23%)だが根(主ビューの 1〜2%)の話。段階 2 の対象 | — |
| E3 | 多材質(issue #1095 / #690: 頂点に材質 ID・多数決。Permissive では Protect か高重みの材質属性で横断を罰する) | 当てはまらない(主ビュー) | 段階 2 の設計指針として記録(`MeshletBoundaryPricing.md` 段階 2 の材質 one-hot は作者の推奨と同方向) | — |

### 13.2 順位(効きそうな順。推測を含む)
(2026-10-13 更新: 2 と 3 は測って決着 = §13.5。次の候補は 1 と、新しく足した 2'。)
1. **B1 WithUpdate** — Zen 自身の切り分け(§7)と作者の答え(#1081 → #921)が一致する唯一の候補。同じ T の三角形数は変わらず、同じ三角形数の画質が上がる向き。
2. **A1 固定重み(Zorah 設定)+ A2 ErrorClamped の再測定** — 主ビューの段で属性が「安すぎる」疑い。cook が速い(Venice の closure 15 秒)ので 1 点ずつ階段で測る。
   → **済(§13.5)**: 二重掛け(係数)を外すのは採用。固定重み(法線 1.0・UV0 16)は主ビューでは良いが影の三角形が 3〜4 割増えて落選。ErrorClamped は採用した重みの上では未計測。
2'. **(2026-10-13 追加)影の LOD に属性込みの誤差を使っている** — cook はグループごとに誤差を 1 本(`MeshletCullInfo::lodError`)しか持たず、CSM のカリングも
   同じ値で段を選ぶ(`CascadedShadowRenderer.cpp` の `cullView` → `MeshletCull.slang` の `cull.lodError`)。影は深度だけなので属性の誤差は要らない。
   属性の重みを上げると影の三角形が 32〜38% 増えた(§13.5 の V4 / V5)。案 = 位置だけの誤差を影用に持つ(cook で重み 0 の簡約の誤差も取る、または
   誤差を 2 本持つ)。`MeshletCullInfo`(48 B)の `_pad0` / `_pad1` に自分と親の位置だけの誤差がちょうど 2 本入るが、使っている読み手・
   cook 形式の版・ページ化の区画への影響は未確認(未設計)。実装はしていない。
3. **A5 D2' の実行時 A/B** — 段階 1 の §6 の 3〜7 がそもそも未実施で、L1〜L2 の段の誤差が +32〜43%。今の cook の T=1 は 4.3M より多い可能性。
   → **済(§13.5)**: 当たり。D2' は opt-in(cook の既定 Off)にした。
4. **診断(D0 / A3' / B2 / B5)** — 段別の描画三角形数(13.0 の 3 の前提の確認)、属性の寄与率(重み全部 0 で同じグループをもう 1 回呼び result_error の比を取る =
   TRACE ビルドの代用。順位が変わるので下限の目安)、差分画素の内訳(石の縁 / 手すり / 低木)、頂点数 / 三角形数の比。
5. **C1 Sparse + extent の確認** — 安い。床があれば大きいメッシュの平らな壁の L1〜L2 で効く。
6. **D3 LOD 球の肥大の実行時寄与** — 見積もりだけ先に。
7. **同じ資産に clusterlod.h を直接掛ける**(§7 末尾の未実施項目)— ライブラリの限界か使い方かの最終切り分け。R1 で同じ曲線だったので結果は
   「ライブラリ側」と予想するが、B1 / A1 を試した後でも価値がある(demo はツリーに無いので scratch のツールとして組む)。
8. 当てはまらない / 否定済み: A3・C2・C3・C4・D1・D2・E1〜E3。要確認: A1 注・C5。

### 13.3 実験の形(上位 3 つ。測り方は共通 = 同じ cook 設定で T = 0.5 / 1 / 2 / 4 の三角形数と参照(T 0.125、同じ cook)との差分画素(水面除外。§7 の手順・
`c01_measure.py`)、A/B は c01 で交互に 2 回ずつ、cook が変われば RenderChecks)

**実験 1: B1 `meshopt_simplifyWithUpdate`**
- 変える 1 点: 非集合体の通常簡約(`:1419-1430`)の `meshopt_simplifyWithAttributes` を `meshopt_simplifyWithUpdate` に(`MeshletBuildOptions` の opt-in、
  既定 false)。WithUpdate は頂点配列を**その場で**書き換えるので、全段・全グループで共有する `mesh.vertices` / `vertexAttributes` をそのまま渡せない。
  §8 の QEM 経路と同じ仕組みで、グループの頂点を末尾へ複製 → 複製へ振り直した index 列で呼ぶ(`Sparse` も付ける = README の想定形)→ 位置も属性も
  元のままの頂点は元の index に戻し(positionRemap の代表を元へ。`LockGroupBorders` から漏れないため)、変わった頂点だけ新頂点として残す(法線は
  正規化・接線は直交化)。Lock(グループ境界・サブメッシュ境界)は動かない = 亀裂なし。D2' は出力の wedge の属性差で継ぎ目を判定するので、更新後の
  属性で不連続線の対応が変わりうる(先に `DiscontinuityEdges` が更新後の属性をどう見るか確認)。第 1 段は L2 以降だけ更新(README 推奨)、第 2 段で L1 も。
- 期待する向き: 返す誤差が更新前のままなら同じ T の三角形数は不変で、同じ三角形数での画素差(石の縁・稜線)が下がる。窓の鎧戸(薄い部品)が崩れないかを
  目視(§8 q7〜q12 の再発判定)。
- 測り方: base(現 cook)/ upd2(L2 以降)/ upd1(L1 以降)の 3 cook。頂点バッファの増分(cook 統計)も並べる。
- 費用: 実装 1〜2 日(複製・remap・法線)+ 計測半日。cook 形式は変わらない(QEM 経路と同じ出力形)。

**実験 2: A1 固定重み(階段)+ A2 ErrorClamped**
- 変える 1 点(ずつ。前の段の上に重ねる): a. `scaleInvariantWeights = false`(= base3。計測済み 63k @ 4.28M が比較の基準)。b. + 法線 1.0(`kAttributeWeights` の
  先頭 3 本)。c. + UV0 16(README の `1 / sqrt(平均 UV 面積)` で資産ごとに決める版も)。d. + `kSimplifyErrorClamped = true`。e. + `kSimplifyErrorEdgeLimit = 0`
  (L1〜L2 には効かないので最後)。色 / UV1 は法線 / UV0 と同じ比で追従。先に A1 注の T1b 拡大テストで単位の読みを確定(5 分)。
- 期待する向き: b〜c で同じ T の三角形は増える(誤差 ↑)が、同じ三角形数での画素差が base3 / base5 より下がる = 曲線の改善。下がらなければ「属性の重みは
  原因でない」で閉じる。d は b〜c の上で初めて効く見込み(L1〜L2 でクランプが効くには属性誤差が局所の面積を超える必要)。
- 測り方: 共通の手順 + cook 診断の stepErr avg(L1〜L2)と edge-capped 率。
- 費用: 各段 cook 15 秒 + 計測 30 分 = 半日で 5 段。コード変更は定数と opt-in の option だけ。

**実験 3: A5 D2' の実行時 A/B**
- 変える 1 点: D2' の下限(`:1498-1505`)を切る opt-in(`MeshletBuildOptions` に追加。既定は今のまま)。変種 = 辺の上限で頭打ち(min(D2', 辺の上限))/ UV0 の線だけ。
- 期待する向き: L1〜L2 の stepErr 平均が 0.013 / 0.025 に戻り、T=1 の三角形が減る(推定 2〜3 割)。画素差が床の範囲なら D2' の下限は過大(「対応あり = 頭打ちなし」
  の規則が厳しすぎる)。増えるなら D2' は正しく、代わりに優先度に入れる手(§7 の (i))へ。
- 測り方: 共通の手順。段階 1 の `MeshletBoundaryPricing.md` §6 の 3〜7(未実施)と兼ねる。
- 費用: option 1 つ + 計測半日。

補足(診断。順位 4): D0 = `stats.Meshlet` に描いたクラスタの lodError の帯別件数(cook の帯 = `DISABLED_DagDiagnosticsOfLargestMeshes` と同じ刻み)を足す
= 13.0 の 3 の前提の確認。A3' = 診断モードのときだけ同じグループを重み全部 0 でもう 1 回簡約し、`result_error` の比(属性込み / 位置だけ)を段別に出す(cook 2 倍、
診断時のみ)。B2 = 参照との差分画像を資産 / 材質で分ける(§7 の次に測るもの (1) と同じ)。

### 13.4 未確認(Zen 側)
- D0: 段別の描画三角形数の診断が無い(13.0 の 3 は平均誤差からの推定。c01 の FOV も未確認)。
- 属性誤差の単位(A1 注)。T1b の拡大テストで 5 分。
- プリビルド lib と 1.3 の同一性(C5)。
- 1.3 の `meshopt_simplifyWithUpdate` が返す誤差が更新前のままか(B1。ヘッダは言及なし)。
- Venice の各メッシュの extent(C1)。
- 段階 1 後の実行時の値(A5)。
- `meshopt_simplifySloppy` の `target_error = FLT_MAX`(契約外。C3)。

### 13.5 実験 2・3 の結果(2026-10-13。詳細と生データの場所 = `MeshletBoundaryPricing.md` §9.5〜§9.7)

条件: Venice c01、`r.Streaming.PoolSizeMB 512`(VRAM の退避を避ける。同 §9.5)、共通参照 = 主ビューも影も LOD0(`r.VisBuffer.LodPixelError 0;
r.Shadow.Meshlet.LodPixelError 0`。cook に依らない)、差分画素は行 < 560 から遠くの水面の箱(x 600..1080, y 500..560)を除いて数える(> 8 / > 32)。
同じ cook を撮り直したときの揺れ(床)= > 8 で ±20、> 32 で ±9 画素。影のしきい値は既定の 1 のまま(影の差も画像に入る)。
変種は `MeshCookHostApi.cpp` の `kCookMeshletOptions` だけを書き換えて Profile の cook ツールで Venice の closure(584 メッシュ)を cook し直した。

**A1 注(属性誤差の単位)= (i) で確定**(`MeshletCookTest.DISABLED_MeshoptAttributeErrorUnit`。T1b の板、色の重み 0.5、`ErrorAbsolute | Permissive`):
- 板を s 倍(辺長も広がりも): s = 0.05 / 0.5 / 1 / 10 で `result_error` = 0.06104 / 0.6104 / 1.22072 / 12.2072(÷ セルの長さは常に 1.22072)= 辺長に比例。
- 板は s = 1 のまま、使わない頂点を 80 m 先に置く(頂点配列の広がりだけ 10 倍): 1.18756(× 0.973)。`Sparse` 付きでは × 1.000(C1 の精度の床は小さい)。
- 重みに線形(0.25 → 0.5 倍、1 → 2 倍、16 → 32 倍)。位置だけ(重み 0)の下限は s に比例(s = 1 で 3.87e-4)。
- = Zen の尺度係数 `clamp(平均辺長 / 0.05 m)` は辺長の二重掛け(係数を掛けた実効値は s = 0.05 → 0.061、s = 10 → 2256 = 辺長の 2 乗に比例)。

**曲線(同じ cook 設定で T を振る。主ビューの三角形 / > 8 / > 32 / 影の三角形(4 カスケード合計、T に依らずほぼ一定))**:

| 変種 | 変えたもの | T = 1 | T = 2 | 影 | capacity |
|---|---|---|---|---|---|
| A | 段階 1 の前(継ぎ目 Protect) | 4.45M / 55,425 / 8,567 | 3.61M / 74,381 / 14,474 | 32.3M | 6,667,952 |
| B | 段階 1(Protect なし + D2' Full) | 5.59M / 40,354 / 4,763 | 4.57M / 56,632 / 8,666 | 45.7M | 5,332,273 |
| V1 | B + D2' Off | 4.28M / 57,924 / 8,646 | 3.41M / 77,774 / 15,059 | 30.3M | 5,332,273 |
| V2 | B + D2' EdgeCapped | 5.57M / 40,427 / 4,773 | 4.52M / 56,848 / 8,692 | 45.5M | 5,332,273 |
| V3 | V1 + 係数なし(重み 0.5 / 0.25 のまま) | 3.89M / 67,166 / 8,407 | 2.62M / 109,472 / 17,561 | 27.8M | 5,330,158 |
| V4 | V3 + 重み 法線 1.0 / UV0 16 / 色 1.0 / UV1 16 | 5.62M / 36,416 / 4,738 | 4.08M / 58,058 / 10,681 | 44.6M | 5,347,124 |
| V5 | V4 + ErrorClamped | 5.37M / 38,210 / 5,231 | 3.69M / 66,128 / 13,024 | 42.6M | 5,241,962 |

**同じ画質で測った値**(主ビューの T を「> 8 が A の T = 1(55,413)と同じ」になる値に合わせて撮り直し、`[GpuFrame]` を 5 構成の交互で n = 16):

| 変種 | T | 主ビューの三角形(A 比) | 影の三角形(A 比) | > 32(A 比) | GPU 壁時計 ms(A 比) | 判定 |
|---|---|---|---|---|---|---|
| A | 1 | 4.45M | 32.3M | 8,578 | 19.197 | 基準(VRAM の退避が 0.4 GB 残る = §9.7 の但し書き) |
| V1 | 0.916 | 4.41M(−0.8%) | 30.3M(−6.4%) | 7,928(−7.6%) | 16.774(−2.42) | 残す |
| **V3** | **0.796** | 4.39M(−1.2%) | **27.8M(−14.1%)** | **5,811(−32.3%)** | **16.415(−2.78)** | **採用(cook の既定)** |
| V4 | 1.838 | 4.17M(−6.3%) | 44.6M(+37.9%) | 9,441(+10.1%) | 19.614(+0.42) | 落とす(> 32 が床の 2 倍超の悪化) |
| V5 | 1.533 | 4.20M(−5.5%) | 42.6M(+31.6%) | 9,655(+12.6%) | 19.303(+0.11) | 落とす(同上) |

読み方:
- **A5(D2')= 当たり**。D2' を切る(V1)だけで同じ画質の影 −6%・GPU −2.4 ms(A 比。A の退避の分を含む可能性)、B に対しては同じ T で主ビュー −23%・影 −34%。
  `EdgeCapped`(V2)は B とほぼ同じ(頭打ちがほとんど効かない = D2' のずれは多くのグループで辺の上限より小さい。推定)。
- **A1(係数の二重掛け)= 当たり**。係数を外す(V3)と V1 からさらに影 −8%・> 32 −27%・GPU −0.36 ms(範囲は重ならない)。同じ T では三角形が大きく減り
  (T = 1 で A 比 −13%)、曲線の傾きが急になる = 同じ画質の T が 0.8 に下がる(`r.VisBuffer.LodPixelError` の既定を 0.8 にした)。
- **A1(固定重みの絶対値 = Zorah の値)= 落選**。主ビューだけなら同じ画質で A 比 −6%(今までで最少)だが、誤差がグループごとに 1 本で影も同じ値で段を選ぶ
  (13.2 の 2')ので、属性の重みを上げると影が細かい段に寄る(影 +32〜38%)。> 32 も悪化。
- **A2(ErrorClamped)**: 固定重み(V4)の上では影 −5%・GPU −0.31 ms(範囲は重ならない)・> 32 +2%。採用した V3 の上では未計測。
- UE との差(主ビュー T = 1 で 1.57M)は縮んでいない: 同じ画質の主ビューの三角形は A と ±1%。減ったのは影と GPU 時間。V1 / V3 では CPU の Render(17.4 ms)が
  GPU を上回る(GPU 使用率 91〜95%)ので、GPU の短縮はそのままフレーム時間にはならない(推定)。
- 次の候補: 13.2 の 1(B1 WithUpdate)と 2'(影用の位置だけの誤差)。V3 の上での ErrorClamped(E5'')は安いので一緒に測る。
