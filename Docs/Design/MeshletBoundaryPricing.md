# メッシュレット cook: 継ぎ目とサブメッシュ境界を「固定」から「値段づけ」へ(段階 1・2)

状態: 段階 1 実装済(2026-10-12。Codex 実装レビュー済 = 2 巡で収束、§5.3。最終検証 2026-10-12 21:42 = Debug ビルド OK・Zen-RendererTests 653 件(652 PASS / 1 SKIP = 既存)・
Zen-EngineTests 355 PASS・Zen-RenderIntegrationTests 29 PASS・presubmit は本件外の既知 4 件のみ。§5.3 に実装記録 = 手順 0 の結果・設計からのずれ・わざと壊した結果。
§3 の契約変更は段階 1 分を 3 文書へ反映済。計測 = §6 の 1〜2(再 cook・cook 診断)済 → §9.1。3〜7(t_sweep・差分画素・c01 の A/B・RenderChecks・全テスト)は未)。段階 2 は設計のみ(未実装・未計測)。
**2026-10-13**: VRAM の退避を避ける条件で A/B を取り直すと段階 1(B)は段階 1 の前(A)より +0.53 ms 遅い(§9.5)。cook の変種の曲線(§9.6)と同じ画質での
GPU 比較(§9.7)で、cook の既定を **V3 = D2' Off(opt-in の実験経路に)+ 属性の重みに辺長の係数を掛けない** に決め、主ビューの既定 T を 0.8 にした
(2026-10-14 に主ビューの既定 T をいったん 1.0 にしたが、**同日に 0.8 へ戻した**。ユーザー決定。AA 無しの比較で diff8 と diff32 の両方が UE の既定以下になる最も粗い点 = `MeshletCookQuality.md` §27・§28.8)
(同じ画質で A 比 GPU −2.8 ms・影の三角形 −14%)。D2' の契約文(`VertexColorUv1.md` §2.5・`MeshletCookQuality.md` §1・`MeshletRevision.md` A4)は opt-in に直した。
RenderChecks は §9.8。
Codex 設計レビュー 1〜3 巡目の指摘を反映 = D2' の追加(連結成分ごと・端点の共有で対応を取り、動いた線は頭打ちなし・消えた線は
半径・非多様体も集合で判定)・one-hot は許可された縮約で材質の違う wedge へ落ちる横断だけを値段づける(線に沿う縮約と領域の消失は優先度では費用 0)・D8'' の項を
D2' に統合・QEM の除外・テストの独立な期待値・参照の同等性・ページ常駐の条件。3 巡目の指摘は反映したが Codex の再判定は受けていない = 最大 3 巡)。
ユーザー決定 = 「最小変更にせず、属性誤差も含める。サブメッシュも境界にしない」。
段階 1(継ぎ目の値段づけ)と段階 2(DAG をメッシュ全体に張り、サブメッシュ境界を動かす)を本書で設計する。段階 3(多マテリアルクラスタ)は
段階 2 の数字を見てから(§付録 A に変更箇所だけ)。関連: `MeshletRevision.md` A4(今の固定の設計)、`MeshletCookQuality.md` §1 / §3 / §7 E7 / §12
(誤差の式・sloppy・実測・診断)、`VeniceGpuGapPlan.md` §4 / §8.6 / §8.8(課題 D の現在地)、`VertexColorUv1.md` §2.5(変える契約)、
`MeshStreaming.md` §4.4 / §8(代用形状)。本書は他の設計書を書き換えない(実装時に書き換える文を §3 に示す)。

## 0. 目的・採否の条件・引用

- 目的: 粗い段(L5 以降)で簡約を止めている「全段固定」を無くし、DAG が根まで縮む(持ち越し・根・遠景の三角形とクラスタが減る)ようにする。
  固定を**禁止**から**値段**に変える = 境界をまたぐ縮約を許し、またいだ分の属性の飛び(UV・色・UV1・材質)を段の誤差に乗せる。
- 採否の条件(段階 1・2 共通。`VeniceGpuGapPlan.md` §4 P1 の条件と同じ): **同等画質(参照 T = 0.125 との差分画素が床の範囲)で、交互 A/B の GPU 壁時計の
  中央値が悪化しない** + cook 診断の持ち越し(stall)と固定率が下がる。三角形数は目安であって条件ではない。RenderCheck の Golden が変わるなら
  差分画像を添えてユーザー承認。しきい値や許可した警告を緩めて通すのは禁止。
- cook 形式は不変(版上げなし。結果は変わるので全再 cook)。ランタイムのシェーダ・MeshletScene・ページ化・RT・TextureStreamer は触らない(§2 D12 の読み手の検査と
  §8 の RT の空範囲だけ条件付き)。
- 引用(論文・公開講演。製品のソースは読まない・引用しない):
  - [GH98] M. Garland, P. Heckbert, "Simplifying Surfaces with Color and Texture using Quadric Error Metrics", IEEE Visualization 1998。
    属性付き拡張二次形式。複製で生じた縁は 1997 の縁の拘束平面を**重み付きで足して守る**(固定ではない)。
  - [H96] H. Hoppe, "Progressive Meshes", SIGGRAPH 1996。不連続線のずれを E_disc で費用に。硬い規則は線の位相だけ。
  - [H99] H. Hoppe, "New Quadric Metric for Simplifying Meshes with Appearance Attributes", IEEE Visualization 1999。wedge ごとの二次形式。
    継ぎ目をまたぐ縮約は属性差の分だけ高い。
  - [K21] B. Karis, "A Deep Dive into Nanite Virtualized Geometry", SIGGRAPH 2021 Advances in Real-Time Rendering。固定するのはグループ境界の辺だけ・
    属性は二次形式に入れる・クラスタは複数マテリアルを持ち三角形をマテリアル順に並べた範囲表を持つ(記憶ベースの要約)。
  - meshoptimizer 1.3(MIT。`Engine/Thirdparty/meshoptimizer`、`MESHOPTIMIZER_VERSION 1030`)。簡約の意味論は上流 v1.3 の `src/simplifier.cpp`
    (ローカル `D:\Projects\ForkDefault\ZenThirdparty\Packages\meshoptimizer\src`。GitHub v1.3 と逐語一致を確認)を読んだ。**Zen の lib と同一ビルドかは未確認**
    (§8)。以下「upstream」と書いた行番号はこのファイル。

## 1. 現状と原因

### 1.1 診断の数字(`MeshletCookQuality.md` §12.5、`VeniceGpuGapPlan.md` §8.6。Sandbox の非ページ化メッシュ、2026-10-12)
| 項目 | 上位 12(7 形状) | 全 2,470 |
|---|---|---|
| 段の簡約率 simp/in | L1〜L4 50.0〜53.2%、L5〜L7 55.8〜68.0%、L8〜L10 76.6〜93.7% | L1〜L4 50.4〜55.3%、L5〜L7 60.9〜78.0%、L8〜L11 88.2〜100% |
| 持ち越し(stall グループ数 / 持ち越したクラスタ %) | L9 4(28.6%)、L10 5(36.7%) | L8 71(37.2%)、L9 74(59.0%)、L10 58(70.3%)、L11 39(85.1%) |
| 固定位置の内訳: 継ぎ目 Protect | L4 20.6% → L8 52.1% → L9 53.8% → L10 94.0% | L5 32.4% → L8 59.2% → L9〜L11 65.8〜80.7% |
| 同: サブメッシュ境界 Lock | L8〜L9 19.3〜31.9%(位置 9.6k / 5.8k の小標本) | 最大 11.0〜11.3%(L6〜L7)、L10 以降 0 |
| 同: グループ境界 Lock | L1〜L4 8.0〜9.8% → L7 以降 0〜6% | L1〜L8 5〜7% → L9〜L11 10〜19% |
| stepError の出どころ | L6〜L8 edge-capped 25〜54%、L4〜L10 prune 4〜56% | L5〜L8 edge-capped 19〜37%、L8〜L10 prune 31〜51% |

- 深い段で簡約を止めているのは**継ぎ目の Protect**(L8 以降の固定位置の 5〜9 割)、次が**サブメッシュ境界の Lock**(上位 12 の L8〜L9 で 2〜3 割、全体では 1 割強)。
  グループ境界(段ごとに変わる固定)は深い段では小さい = §11 の重み付きグループ化が効かなかった理由。
- 根に残る三角形の 29%(plain 986 メッシュ、139.5k 中 40.3k)がサブメッシュ境界の固定位置に触れている(`MeshletCookQuality.md` §8 末尾、
  `MeshletCookedAssetAudit.DISABLED_SubmeshBoundaryShareOfRoots`)。
- 実測の先行例 E7(`MeshletCookQuality.md` §7、2026-10-11): 継ぎ目の Protect を全段で外すと、c01 T=1 で三角形 −9%(4.277M → 3.887M)・根 −40%(3,006 → 1,805)・
  カリング −0.24 ms・参照との差 +5.6k 画素(床 3.2k)、拡大でテクスチャのずれは見えない。外し方の実装は残っていない(§8)。

### 1.2 今の固定の仕組み(`BuildMeshlets.cpp`)
| 印 | 作る所 | 掛かる所 | 意味 |
|---|---|---|---|
| 継ぎ目 Protect | `BuildSeamProtect` :435-471(同じ位置の複製のうち UV0 / 色 / UV1 が代表と違えば、その位置の**全複製**に `meshopt_SimplifyVertex_Protect`。法線だけの違いは守らない :432-434) | `crossSubmeshLock` に OR :2086-2091 → 全段の `lock` の初期値 :1189 → `meshopt_simplifyWithAttributes` :1394-1399 と集合体の幹 :1337-1342、QEM(opt-in)`QuadricSimplify.cpp` :415-416 / :1214-1217 | `meshopt_SimplifyPermissive`(:1125)と対。Permissive は属性の継ぎ目をまたいで潰すが、Protect の付いた位置は分類(Seam / Locked)を据え置く(upstream `classifyVertices` 472-508) |
| サブメッシュ境界 Lock | `BuildCrossSubmeshLock` :400-430(複数サブメッシュが**同じ位置**を使う頂点の全複製に Lock) | 同上(全段) | サブメッシュごとに別の DAG を積むので、固定しないと両側で別々に動いてひび割れる(:395-399) |
| グループ境界 Lock | `LockGroupBorders` :604-636(位置の代表が 2 つ以上のグループに触れたら全複製に Lock) | その段だけ | 変えない(§2 D6) |
| 開いた縁 | `BuildOpenBorderFlags` :946-958 | sloppy の固定だけ :1000-1001 | 変えない |

- Protect は「継ぎ目の線に沿ってだけ潰す」ではない。upstream の分類では 2 wedge で開いた半辺が対になる位置だけが Seam(線に沿って隣の Seam へ)で、
  継ぎ目の端・T 字・3 複製以上・継ぎ目が縁に当たる位置は Locked = **完全固定**(`classifyVertices` 440-461、`kCanCollapse` 314-321)。診断の `protectedSeam` は両方を
  区別せず数える(:1234-1236)。
- Protect / Lock は**固定(禁止)**であって、[GH98] / [H96] / [H99] の**値段**ではない。論文はどれも継ぎ目を固定せず、またいだ分の属性差を費用に入れる。
  [K21] も固定するのはグループ境界の辺だけ。Zen は値段づけの道具(`meshopt_simplifyWithAttributes` の属性二次形式。§2 D2)を既に使っていて、Protect がそれを
  継ぎ目で無効にしている。ただし meshoptimizer の属性二次形式が値段づけるのは「wedge が別の値の wedge へ移る」費用だけで、**不連続線の形のずれ**([H96] の E_disc)
  は値段づけない(§2 D2 で upstream の行を示す)。Zen 側で段の誤差に足す(D2')。
- サブメッシュ境界の固定は「DAG がサブメッシュごと」の帰結(:2097-2122 のループ、`BuildDagLevel` の引数 `materialSlot` :1100 → `BuildAndEmit` :1513 →
  `EmitMeshlet` の `counts` :236-237)。クラスタ 1 マテリアル(`RenderMesh.h` :111 の `counts`、ランタイムは `MeshletGpuScene.slang` :221 / :247-251 で
  クラスタ単位に slot を引く)は段階 3 まで変えない。

## 2. 決定

### 段階 1: 継ぎ目を全段で値段づけに(cook のみ・形式不変)

- **D1 Protect を全段で外す。** `BuildSeamProtect` と :2086-2091 の OR を削除する。`simplifyFlags` は `ErrorAbsolute | Permissive` のまま(:1125)。
  Lock(サブメッシュ境界 = 段階 1 では残す・グループ境界)はそのまま。段数制限や UV の飛びの大きさによる条件付き Protect(§7 E7 の中間案)は採らない
  (ユーザー決定 = 最小変更にしない。値段づけが正しく効けば、飛びの大きい継ぎ目は費用が高く後回しになる = 条件は不要)。
  根拠: §1.1 の固定率、E7 の実測、[H99]。
- **D2 属性の飛び(またいで潰した分)は meshoptimizer の返り値に既に入っている。Zen 側で同じものを二重に足さない。** upstream v1.3 では 1 縮約の値段 = 位置の
  二次誤差 + 属性の二次誤差(`rankEdgeCollapses` 1417-1479)、Permissive で Complex / Fringe になった継ぎ目は**全 wedge の属性誤差を目標 wedge の属性で評価して足す**
  (1454-1468)、`result_error` = 実行した縮約の値段の最大(`performEdgeCollapses` 1643)、返り値 = `sqrt × error_scale`(2621-2622。`ErrorAbsolute` なので長さの単位)。
  = wedge が別の値の wedge へ移る費用 Σ面積 × (Δ属性 × 重み)² は `absoluteError`(:1399)に乗る。段の誤差の式 `max(min(max(簡約, sloppy × 2), 辺の上限), 部品)`
  (:1402-1466)と累積 `子の最大 + stepError`(:1494-1495)は変えない = 親 ≥ 子 の単調性は加算で保たれる。
  **返り値に入らないもの(upstream で確認。Codex レビュー 1 巡目の指摘)**: 属性が三角形の中で一定(色の塗り分け・UV1 の塗り分け・材質の one-hot)のとき、
  属性二次形式の勾配は 0(`quadricFromAttributes` 847-905: gx = gy = gz = 0、gw = a0)で、同じ値の wedge へ動かす費用は w × (a − a0)² = 0(`quadricError` 759-778)。
  Complex / Fringe の縮約は wedge ごとに loop / loopback で**同じ側の wedge**を目標に選ぶ(`getComplexTarget` 1321-1333)ので、不連続線の上の頂点を線上の隣の頂点へ
  潰すと、線の形(角・折れ)が変わっても属性の費用は 0。さらに Permissive で Complex になった継ぎ目の辺には縁の拘束二次形式が付かない(`fillEdgeQuadrics`
  1085-1104: 端点に Border / Seam / Fringe が無い辺は飛ばす。Complex–Complex は対象外)。位置の二次形式も平面上では 0。= **不連続線の形のずれは値段づけされない**
  ([H96] の E_disc・[GH98] の縁の拘束平面に相当する項が無い)。D2' で Zen 側に足す。
  **Zen の lib が upstream と同一ビルドでなければ D2 の前提は外れる**(§8)。実装時に T1b(§5.2: 色の段差を持つ小さな板を `meshopt_simplifyWithAttributes` に直接掛け、
  重み > 0 で `result_error` > 0・重み 0 で 0)で「属性の飛びが返り値に入る」ことを lib で確かめてから進む。入っていなければ、消えた継ぎ目ごとの
  「属性の飛び × 重み × 局所辺長」を max で足す(加算なので単調性は保たれる)。
- **D2' 不連続線のずれを段の誤差の下限に入れる(Zen 側。[H96] E_disc の「段の誤差」版。優先度には入れない)。**
  - **不連続の辺**(グループの入力と出力のそれぞれで): 位置で同一視した辺のうち、それを共有する三角形(3 枚以上 = 表裏を重ねた面・T 字も含む。
    `SloppyFallbackSkipsDoubleSidedMesh` の入力は通常経路を通る)の**どれか 2 枚**が、端点で参照する wedge の UV0 / 色 / UV1 のどれかで違う辺(段階 2 では三角形の
    材質が違う辺も)。種類はビット(uv0 / color / uv1 / material)。集合として決めるので走査順に依らない(決定的)。
  - **成分**: 種類ごとに、端点(位置の代表)を共有する辺をつないだ連結成分。成分の半径 = 端点の重心からの最大距離(`PruneFreeComponents` :536-551 と同じ式で、
    同じく**成分ごと**)。
  - **対応**: 入力の成分 C と出力の同種の成分 C' は、端点の位置(位置の代表 index)を 1 つでも共有すれば**対応する**(縮約は既存の頂点へ潰すので、動いた線は
    元の端点の一部を必ず残す。QEM opt-in は頂点を動かして末尾に足すので対応が取れにくい = 過大側に外れる。D4 d)。
  - **ずれ**: 種類ごとに二方向。(1) 入力の成分 C に対応する出力の成分があれば d(C) = C の標本(端点と中点)から対応する出力の成分の辺(線分)までの距離の最大
    (**頭打ちなし** = 動いた線のずれそのもの。Codex 3 巡目の指摘: 半径で頭打ちにすると長い線の大きな平行移動を隠す)。対応が無ければ C は消えた = C の半径
    (消えた領域の大きさの代用。離れた別の成分までの距離を誤差に混ぜない = 連結成分ごとに半径を取る prune と同じ単位。Codex 2 巡目の指摘)。
    (2) 出力の成分 C' に対応する入力の成分があれば同じ式。対応が無ければ(新しい線 = 横断で wedge が遠くへ移った「跳び」)C' の標本から入力の**同種の全ての辺**までの
    距離の最大(跳びの距離を受ける)、入力に同種の辺が無ければ C' の半径。`discontinuityDeviation` = 全種類・全成分・両方向の最大。`MaxSampleDistance` と同じ
    「標本上の最大」で上界ではない。既知の近似: 長い線の遠い端だけが消えた場合は(対応あり = 頭打ちなし)消えた長さぶん過大に出る(保守的)。位置で同一視した辺の
    T 字(長辺の途中に別の頂点が接する)は辺を分割せず別の辺として扱う(標本距離なので近似。§8)。
  - `stepError = max(min(max(簡約, sloppy × 2), 辺の上限), pruneError, discontinuityDeviation)`。辺の上限は掛けない(実際に測った距離で過大評価ではない = prune と
    同じ理由)。加算の累積はそのまま = 単調。段階 2 の「材質が消えた」もこの項(material の種類の成分が消える = 成分の半径)で受ける(D8''。別の項は持たない)。
  - 優先度(どの縮約を先に行うか)は meshoptimizer のまま = 平面上の不連続線の角を切る縮約も、線に沿って潰して領域を縮める縮約も費用 0 で早く選ばれうる(D7)。
    その段の stepError は D2' で大きくなる(= その段への切り替えが遠くなる = 保守的)。これが粗い段の三角形を増やすかは §6 の診断 `stepErrorFromDiscontinuity`
    (段の誤差を決めた項の内訳)と差分画素で見る。優先度にも入れる手(境界へ向かって勾配を持つ補助属性、QEM の縁の拘束)は、D2' の計測で不連続の項が段の誤差を
    支配すると分かってから(§7)。
  - 費用: グループ(8〜10 クラスタ ≈ 1,000 三角形)ごとに辺集合の O(E_in × E_out)。sloppy の出力(D4 c)と QEM の出力(D4 d)にも同じ式で掛かる(出力の三角形と
    頂点から測るので経路に依らない)。種類は別々に測るので、UV の継ぎ目が材質境界の位置へ移っても uv0 の種類の距離はその移動量になる(重なりで 0 にはならない)。
- **D3 硬いエッジ(法線だけの複製)は今と同じ。** Protect を立てていない(:432-434)ので変わらない。法線の重み 0.5 は据え置き(E6 = 重み 0 は陰影が全面で変わる)。
- **D4 辺の上限・prune・sloppy・displacement との関係。** 式は不変。(a) 辺の上限(`kSimplifyErrorEdgeLimit` :63)は属性誤差を「三角形 ≈ 1 px」で頭打ちにする = 継ぎ目の
  飛びも頭打ち(§3 の契約文はこれを明記する)。(b) `PruneFreeComponents`(:477-599)は Lock だけ見る(:524)= 不変。(c) sloppy は Lock だけ写し(:997-1002)
  **位置だけ**を `meshopt_simplifySloppy` に渡す(:1006-1007)ので、sloppy の結果の属性の飛び(UV・色・UV1)は**測られない**(誤差は `max(通常簡約の返り値, sloppy × 2)`
  :1426 で、通常簡約の返り値は通常簡約の結果に対する値 = sloppy が別に消した継ぎ目の費用は入らない)。段階 1 で「継ぎ目を守る / 守らない」の差は消えるが、
  「sloppy は属性誤差を持たない(×2 で代用)」は例外として**残る**(`MeshletCookQuality.md` §3 の文を直す。§3)。D2' の不連続線のずれは sloppy の出力からも測るので、
  線の移動と消失は段の誤差に入る(属性の補間のずれは入らない)。
  (d) QEM(opt-in、`quadricSimplify`)の displacement は不変。QEM の段の誤差は位置の二次形式だけ(`kGeometricStepError = true` `QuadricSimplify.cpp` :58 / :1364)なので、
  段階 1 の属性の飛びは QEM の段の誤差には入らない(opt-in の実験経路で既定ではない。D2' のずれは出力から測るので入る)。QEM の `wedge.protect` / `kProtectAsLock`
  (`QuadricSimplify.cpp` :59-60 / :415-419 / :1195-1217 / :1477)は Protect が来なくなるので死にコードになる = 同じ変更で削る(残すと「継ぎ目は守られる」と誤読される)。
- **D5 `meshopt_SimplifyErrorClamped` は段階 1 では付けない(`kSimplifyErrorClamped = false` のまま)。** Clamped は返り値だけでなく**順位付け**にも効く(upstream 2508)ので、
  継ぎ目を消す費用が面積で頭打ちになり、継ぎ目の縮約が他の縮約と同じ値段に下がる = 継ぎ目が早く消える方向。E5(効果なし)は Protect ありの条件での結果なので、
  段階 1 の計測の後に E5' として単独で測り直す(§6)。
- **D13-1 診断の欄: `protectedSeam` → `seamPositions`。** 意味 = この段のクラスタが参照する一意位置のうち、複製間で UV0 / 色 / UV1 が違う位置(固定ではない。
  色 / UV1 は `vertexAttributeFlags` が立っているときだけ比べる = 簡約が見る属性と同じ。実装 `BuildSeamPositions`)。
  Lock の内訳(サブメッシュ > グループ境界)とは**独立に**数える(1 位置 1 欄の規則から外す)。値段づけの A/B の説明変数にする。印字(`MeshletCookedAssetAuditTest.cpp`
  :1079-1104)は `positions lock: submesh% / border% | seam%` の形に変える。`AccumulateMeshletBuildDiagnostics` と全バイトのテストは欄名の変更に追従。
  `permanentCanonical`(:1141-1148)は Lock ビットだけで作る(継ぎ目は §11 の重みと解放率の母数に入る = 過去の wg1 / wg2 と直接比較できなくなる。§7)。
  段階 1 で足す欄: `stepErrorFromDiscontinuity`(D2' が段の誤差を決めたグループ数。`TallyStepError` の分岐に `StepErrorSource::Discontinuity` を足す)。
  印字 `stepErr: simp/sloppy/edge/prune/disc/other`。

### 段階 2: DAG をメッシュ全体に張り、サブメッシュ境界を動かす(cook のみ・形式不変)

- **D6 DAG は 1 本。** Phase 2 のサブメッシュごとのループ(:2097-2122)をやめ、`currentLevel` = 全サブメッシュの LOD0 クラスタ(Phase 1 :2053-2066 は**サブメッシュごとのまま** =
  LOD0 クラスタは 1 マテリアル・LOD0 の index と `subMeshUvDensity` は不変)。`BuildDagLevel` から `materialSlot` と `crossSubmeshLock` の引数を外し、`BuildCrossSubmeshLock`
  は従来経路 = 集合体(D9)と QEM opt-in(D7)だけに残す(この 2 つはサブメッシュごとのループのまま)。グループ化(`PartitionClustersWeighted` :1163-1174)は位置の共有だけを見るので、混ぜればサブメッシュをまたいで隣接になる(positionRemap は
  メッシュ全体で 1 回 :2080-2082)。`LockGroupBorders`(段ごと)と `openBorder`(sloppy の固定)はそのまま。
- **D7 材質の違いは不連続として罰金に乗せる: 一時的な one-hot の属性チャネル(meshoptimizer の経路)。** 実装はグループ局所配列(§4.2):
  - グループの三角形ごとの材質(= その三角形を持つ子クラスタの slot。`WorkCluster` に `materialSlot` を足す)から、局所頂点 = (元の頂点 index, slot) の組。
    材質境界で溶接されている頂点(`RenderMesh.cpp` :308-371 はメッシュ全体で全属性一致なら溶接する = 境界の共有頂点は 1 index を両サブメッシュが使う)は
    局所では材質ごとに分かれる(位置が同じ = meshopt の wedge = Permissive で Complex / Fringe = またいで潰せて費用が乗る)。**元の頂点配列には足さない**
    (SkinnedMesh のウェイトは vertices 並列 `MeshCookHostApi.cpp` :186-187、追加属性も並列 = 頂点を足す設計はどちらも壊す)。出力の局所 index → 元の頂点 index へ戻す。
  - 属性 = [法線 3, UV0 2, (色 4), (UV1 2), 材質 one-hot k](k = グループに現れる slot の数)。one-hot は三角形内で一定(勾配 0)なので外挿の副作用が無い。
    **費用になるのは、許可された縮約で実際に選ばれた目標 wedge の材質が違うときだけ**。材質境界の頂点は Permissive で Complex(開いた縁に当たれば Fringe)で、
    upstream `kCanCollapse` 314-321 の Complex 行は Complex → Complex / Fringe / Locked だけを許す(**Complex → Manifold = 相手の素の内側の頂点へは潰せない**)。
    目標 wedge は `getComplexTarget` 1321-1333 が loop / loopback で「目標の位置を指す半辺」を探して選び、無ければ `target`(縮約の辺が使った wedge)へ落ちる =
    材質が違う wedge へ落ちるのは、相手が**別の不連続の頂点**(UV の継ぎ目など = Complex)か**固定された頂点**(グループ境界の Locked。複製を全部固定するので
    材質 A の wedge しか無い位置もある)のとき。費用 = Σ面積 × 2 w²(材質の組に依らず一様。スカラーの番号は番号の距離に依存するので不可)。
    **境界に沿って潰す(相手も同じ材質境界の頂点 = loop が同じ側の wedge を指す)のは費用 0** = 領域は優先度では止まらずに縮み、最後は消える(Codex 2〜3 巡目で確認。
    塗り分けの色の島も同じ)。one-hot の役割 = (1) 材質を頂点で運んで多数決の入力にする(D8)、(2) 材質が違う wedge へ落ちる横断の罰金。段の誤差は D2'
    (線のずれ・消失)が受ける。
    重みは `MeshletBuildOptions::materialAttributeWeight`(既定 0.5 = 色と同じ。§6 で 0.25 / 0.5 / 1.0 を振る。効くのは横断だけなので差は小さい見込み)。
    1e6 は「横断を禁じる規則」ではなく、テストの fixture で横断が起きないことを**確かめるための条件**(起きれば前提エラー。§5)。尺度不変の係数(:1373-1381)は
    他の属性と同じく掛ける。
  - `attribute_count ≤ 32`(`meshoptimizer.h` :535。Release では未検査)。k = グループに現れる材質の数 ≤ グループのクラスタ数の上限 = `targetPartitionSize +
    targetPartitionSize / 3` = 8 + 2 = **10**(`ClusterPartition.cpp` :431、`kGroupTargetClusters` :57。併合は上限を超えない :305 / :343。持ち越したクラスタも
    members として同じ上限の中)で、クラスタは 1 材質(D8)なので **k ≤ 10 → 基本 11 + 10 = 21 ≤ 32**。上限はコードの定数で決まるので `static_assert(11 +
    kGroupMaxClusters ≤ 32)`(`kGroupMaxClusters` = `ClusterPartition` の上限を公開した定数)と、局所配列を作る所の `ZEN_ASSERT(k ≤ kGroupMaxClusters)` で守る。
    フォールバック経路(材質境界を Lock に戻す)は**作らない**(到達不能な経路を持たない。Codex 1 巡目の指摘)。
  - 同じ `materialSlot` を持つ複数サブメッシュは**同じ材質**(罰金なし・併合可)。描画は slot で決まる(`MeshletGpuScene.slang` :247-251)。
  - **QEM(opt-in)は段階 2 の対象外。** 属性の次元が 11 固定(`QuadricSimplify.cpp` :26 `kMaxAttributeDims`、:303 で重み配列を 11 に切り詰め)で材質チャネルを
    受け取れず、属性は `StaticMeshVertex` から直接読む(:458-470 `LoadAttributes`)ので局所配列も渡せず、動かした頂点を `mesh.vertices` の末尾へ足す(:368 / :1527)
    ので「局所 index → 元の頂点」の対応も成り立たない。`quadricSimplify = true` のときは従来のサブメッシュごとの DAG + `BuildCrossSubmeshLock` の経路(集合体 D9 と
    同じ分岐)を使う。段階 2 の既定経路(meshoptimizer)だけが全体 DAG。
- **D8 親クラスタは簡約後の三角形を材質で分けてから分割。** 出力三角形の材質 = 3 頂点の局所材質の多数決(2 対 1 は多数側。3 つとも違う = 3 材質が 1 点で会う稀な場合は
  slot の最小。決定的)。材質ごとの index 列を `BuildAndEmit` に渡す(Greedy / Spatial とも index 列を受けるだけ :322-324 = 両対応)。同じグループから出た全クラスタは
  同じグループ球・誤差(:364-372、:1513-1514)= 切り口の一意性は材質に依らず保たれる。`meshletSubMesh[m]` は**発行時に 1 クラスタずつ**付ける(`EmitMeshlet` の引数に
  サブメッシュ番号を足す。`resize(…, s)` :2058 / :2112 は廃止)。slot → サブメッシュ番号の逆引きは「その slot を持つ最小番号のサブメッシュ」(決定的。同じ slot の
  サブメッシュが複数あるときは代用形状の `uvDensity` だけが番号で違う = 描画は同じ。軽微)。
  meshopt は出力三角形 → 入力三角形の対応を返さない(`meshoptimizer.h` :541)ので、材質は頂点側(局所 index)で運ぶ。これが段階 2 の核心。
- **D8' prune と sloppy。** `PruneFreeComponents` は位置の連結成分単位で材質を見ない = 不変(消えた部品に複数材質が混じっていても、部品ごと消えるだけ)。
  **sloppy の退避は材質が 2 つ以上のグループでは使わない**(持ち越し。診断 `groupsSloppySkippedMultiMaterial`)。sloppy は格子併合で三角形を作り直し
  (:1006-1012)出力三角形の材質を局所 index から復元できないため。sloppy が段の誤差を決めるのは全体の L11 だけ(§1.1)なので損は小さい。材質ごとに掛ける案は
  外周の一致判定(`CandidateKeepsBoundary` :961-966)が和集合で成り立たなくなるので採らない。
- **D8'' 小さな材質領域が消える挙動を受け入れる。消えた領域の誤差は D2'(material の種類の成分が消える = 成分の半径)が受ける。** 別の項
  (`vanishedMaterialRadius`)は持たない(同じ量を 2 つの項で測ると、片方を外しても `max` が変わらず壊しても検出できない = Codex 2 巡目の指摘。領域の境界の成分の
  半径 ≈ 領域の半径。境界を持たない独立部品の材質は `PruneFreeComponents` の部品の半径が受ける)。診断 `groupsMaterialVanished` = 入力に有って出力に無い slot を
  持つグループ数(**発生件数**。どの項が段の誤差を決めたかとは独立に数える)。領域の境界が**動くだけ**(両材質が残る)の費用: 線のずれは D2'(material)、内側へ潰した
  横断は D7 の one-hot(辺の上限あり)。境界線の形のずれが one-hot に乗らない理由は D2(一定の属性は勾配 0・同じ側の wedge が目標・Complex–Complex の辺に縁の拘束なし)。
  副作用 = 粗い段の小領域が小さなクラスタになる断片化は診断の `clustersPartial` で見る(§6)。
- **D9 集合体(植生)は段階 2 の対象外。** `aggregateGeometry` はサブメッシュごとの DAG + `BuildCrossSubmeshLock` の経路を残す(`MergeLeafElements` は材質を見ずに近接要素を
  統合するので、幹 slot と葉 slot が同じグループに入ると統合四角形の材質が決まらない。`FoliageMeshletTest` :170-195 は slot で葉面積を数える)。段階 1(Protect 外し)は
  集合体の幹の簡約(:1337-1342)にも掛かる(E7 と同じ範囲)。集合体の幹は尺度係数を掛けていない(:1336-1342)= 今回は触らない(別件)。
- **D10 SkinnedMesh。** 同じ `BuildMeshlets`(`MeshCookHostApi.cpp` :231 / :250)を通るので段階 1・2 とも掛かる。頂点を足さない(D7)のでウェイト並列の契約は保たれる。
  `SkinnedMeshCookTest` は簡約の中身を見ていない = 新テストは静的メッシュ側で持つ。
- **D11 cook 形式は不変・全再 cook。** `StaticMeshMeshlet` / `MeshletCullInfo` / `MeshletHierarchyNode` / ページ / 代用形状の形は変わらない(サブメッシュの欄を持つ記録は
  代用形状の範囲だけ)。cook ツールのソースが変わるので CacheStamp で Sandbox / Venice の全メッシュが再 cook される。
- **D12 読み手の検査(MeshCook の `ReadMeshAsset*`、ランタイムの描画は触らない)。** 今は cook の構造(サブメッシュごとのループ)が `slot ≤ max(subMesh.materialSlot)` を
  保証していて、読み込み時の検査は無い(`RenderMesh.cpp` :1420-1481 は頂点数 / 三角形数 / offset だけ)。段階 2 でその構造的保証が消えるので、読み込み時に
  `counts` の slot がスロット表の大きさ(`max(subMesh.materialSlot) + 1`)に収まることを検査し、外れたら失敗にする(スロット表の範囲外読みを黙って通さない)。
  cooked 監査(`MeshletCookedAssetAuditTest.cpp` :188-203)の同じ検査は残す。
- **D13-2 診断の欄。** `lockedSubmeshBorder` は**残す**(従来経路 = 集合体・QEM opt-in では `BuildCrossSubmeshLock` の Lock が今までどおり立つ。全体 DAG の経路では 0)。
  足す欄 = `materialBorderPositions`(複数の slot が使う一意位置。固定ではない。D13-1 と同じく Lock の内訳から独立)、`groupsMultiMaterial`(2 材質以上のグループ)、
  `groupsMaterialVanished`(発生件数。D8'')、`groupsSloppySkippedMultiMaterial`。全体 DAG の経路では表がメッシュ全体になるので `uniquePositions` の重複
  (`MeshletCookQuality.md` §12.4)は消える(従来経路では残る)。印字は `positions lock: submesh% / border% | seam% / material%`、
  `stepErr: simp/sloppy/edge/prune/disc/other`。`MeshletDagMetrics.rootClusterCount` の理想は 1(`RenderMesh.h` :140 / :150 のコメント。従来経路ではサブメッシュ数)。
- **D14 ヘッダ・設計書の記述を実装と合わせる(完了条件)。** `RenderMesh.h` :140 / :150 / :369-370 / :709-711 / :726-736、`BuildMeshlets.cpp` のコメント
  :130-134(Protect の意図)/ :395-399 / :432-434 / :1117 / :1140 / :2077 / :2083 / :2108、§3 の 3 書、`MeshletCookQuality.md` §0 / §1 / §3 / §11.2 / §12.2 / §12.4(並行編集中 = 文だけ §3 に示す)。
- **D15 meshoptimizer 1.3 を配布に固定してから A/B を始める。** Zen のツリーの 1.3(ヘッダ・lib)は gitignore 下のローカル成果物で、ZenThirdparty のコミット(80b4fbb)と
  ローカルの zip は 1.2(`MESHOPTIMIZER_VERSION 1020`)。1.2 には `Kind_Fringe` が無く Permissive の結果(開いた縁の多いメッシュ)が変わる = 同じソースでも環境で cook 結果が
  変わる。`ZenDeps.json` :95-104 が指すリモート zip の版は未確認(§8)。

## 3. 契約変更(実装時に書き換える文)

2026-10-12: 段階 1 に関わる行は実装に合わせて 3 文書へ反映済(各行の「文書・場所」欄に反映先と反映後の行番号を記す)。段階 2 の行と、
段階 1・2 が混ざる行の段階 2 分は未反映(段階 2 の実装時に書き換える)。

| 文書・場所 | 今の文(要旨) | 新しい文 |
|---|---|---|
| `VertexColorUv1.md` §2.5 :97-100 — **反映済**(段階 1。`VertexColorUv1.md` §2.5 :101-115) | 「色の境界・UV1 のシームが粗い LOD でも残る」「テストは粗い LOD でも色の境界が残ること」 | 「色の境界・UV1 の継ぎ目は固定しない。境界をまたいで潰すときは、またいだ分の色 / UV1 の飛び(重み付き)が縮約の費用と段の誤差に入り(辺の長さで頭打ち)、境界線のずれ(入力と出力の不連続線の二方向の標本距離)が段の誤差の**下限**に入る(`MeshletBoundaryPricing.md` D2')。保証の形は幾何と同じ: 動いた境界線(入力と出力で端点を共有する成分)のずれの投影がしきい値(既定 1 px)を超える距離ではその段を選ばない。消えた境界線はその成分の半径(消えた領域の大きさの代用)、端点を共有しない『跳び』は新しい線から元の線までの距離で受ける(いずれも標本上の最大距離で上界ではない。ページ化メッシュでは必要なページが常駐しているとき = 非常駐なら常駐している粗いクラスタで代用する `MeshletCullMath.slang` の `selfOk \|\| !childResident`、`MeshStreaming.md` §5.4)。『境界が残る』保証ではなく『ずれが見えない距離まで粗い段を選ばない』保証(`MeshletCookQuality.md` §1 の辺の上限は上限であって下限ではないので、『三角形が 1 画素未満になるまで残る』とは書かない)。テストは (a) 色を見る簡約が粗い段でも縞を 2 倍超残す(`SimplificationKeepsColorFeatures`、相対比較)、(b) 境界線が動いた / 消えた段の誤差 ≥ テストが独立に測った境界線のずれ(`MeshletCookTest` §5 T1)、(c) 属性の飛びが meshoptimizer の返り値に入る(T1b)」 |
| 同 §7 :190-192 — **反映済**(段階 1。`VertexColorUv1.md` §7 :207-214) | テストの説明(色を見ないと 382 → 70) | (a) はそのまま。(b)(c) を足す |
| `MeshletRevision.md` A4 :226-227 「継ぎ目をまたぐ簡約」 — **反映済**(段階 1。`MeshletRevision.md` A4 :226-230) | Permissive。テクスチャの継ぎ目は Protect で守る。法線だけの継ぎ目は守らない | 「Permissive。継ぎ目(UV・頂点カラー・UV1・材質)は守らず、またいだ分の属性差が縮約の費用と段の誤差に、不連続線のずれが段の誤差の下限に入る(`MeshletBoundaryPricing.md` D2 / D2')。法線だけの継ぎ目も同じ」 |
| 同 :228 「サブメッシュ境界は位置で固定する」 — 段階 2・未反映(:231 は無変更) | index の共有ではなく位置で固定 | 「サブメッシュ境界は固定しない。DAG はメッシュ全体に 1 本で、境界の位置はグループの内側では材質の罰金付きで動く。グループ境界の固定は位置で(複製も全部)。集合体(植生)と QEM opt-in だけサブメッシュごとの DAG と位置の固定を残す」 |
| 同 :237-238 わざと壊す一覧 — 段階 1 分(「Protect を外す」の削除・段階 1 の壊し方と実測)は**反映済**(`MeshletRevision.md` :241-248)。段階 2 分(材質の多数決・`meshletSubMesh` の一括付与)は未反映 | 「Permissive を外す・Protect を外す」で落ちる | 「Permissive を外す」は残す。「Protect を外す」は削る(Protect は無い)。代わりに「材質の多数決を固定値にする・`meshletSubMesh` を一括付与に戻す・持ち越しを外す」で落ちる(§5) |
| `MeshletCookQuality.md` §0 :7-9 — 段階 1 分(継ぎ目は固定せず値段づけ。DAG はサブメッシュごと・サブメッシュ境界は全段 Lock のまま)は**反映済**(`MeshletCookQuality.md` §0 :10-12)。全体 DAG(段階 2)は未反映 | サブメッシュごとに LOD0 をクラスタ化し…段ごとに繰り返す | 「LOD0 はサブメッシュごとにクラスタ化し、DAG はメッシュ全体に 1 本(集合体と QEM opt-in を除く)。継ぎ目と材質境界は固定せず値段づけ」 |
| 同 §1 :18-24 段の誤差の式 — **反映済**(段階 1。`MeshletCookQuality.md` §1 :20-30) | `max(min(max(簡約, sloppy × 2), 辺の上限), 部品)` | 「`max(min(max(簡約, sloppy × 2), 辺の上限), 部品, 不連続線のずれ)`。不連続線のずれ(D2'。種類ごと・連結成分ごとの二方向の標本距離。動いた線は頭打ちなし、消えた線は成分の半径。消えた材質の領域もこの項)は実際に測った距離なので辺の上限を掛けない」 |
| 同 §3 :46-49 — 段階 1 分は**反映済**(`MeshletCookQuality.md` §3 :56-61 / :73-79)。「材質が 2 つ以上のグループでは退避しない」(段階 2)は未反映 | Protect は sloppy では守れない(例外として受け入れる) | 「Lock だけを写す(継ぎ目は通常簡約でも守らないので『守る / 守らない』の差は無い)。ただし sloppy は位置だけで併合するので**属性の飛びは測られない**(×2 で代用。例外として残る)。不連続線のずれ(D2')は sloppy の出力からも測る。材質が 2 つ以上のグループでは退避しない(材質を復元できない)」 |
| 同 §10 :360-362 — 段階 2・未反映 | 採るならクラスタ数を戻す手(小さいサブメッシュをまとめてから分割する)と組にする | 「段階 2 で粗い段の小さいサブメッシュは隣の材質に吸収されて消える(小さいサブメッシュの端数は減る見込み。実測は本書 §6)。Spatial の採否はその後に測り直す」 |
| 同 §11.2 :384 — 段階 2・未反映 | サブメッシュ境界と継ぎ目は重みに入れない | 「全体 DAG の経路では全段で固定される位置は無い(テストの固定を除く)ので、前の段のグループ境界は全部が重みの対象。従来経路(集合体・QEM opt-in)ではサブメッシュ境界の Lock が残り、今までどおり重みに入れない」 |
| 同 §12.2 :436 / §12.4 :490-493 — 段階 1 分(`seamPositions` は固定ではなく Lock の内訳から独立に数える・`stepErrorFromDiscontinuity`)は**反映済**(`MeshletCookQuality.md` §12.2 :452-454 / §12.3 :479-483 / §12.4 :513-515)。全体 DAG の表と `materialBorderPositions`(段階 2)は未反映 | 1 位置 1 欄(サブメッシュ > グループ境界 > 継ぎ目)。表はサブメッシュごとの和で境界が重複 | 「Lock の内訳はサブメッシュ境界(従来経路だけ) > グループ境界。`seamPositions` / `materialBorderPositions` は固定ではなく独立に数える。全体 DAG の経路では表はメッシュ全体で重複なし(従来経路ではサブメッシュごとの和のまま重複する)」 |
| `RenderMesh.h` :709-711(今は :753 付近) — 段階 2・未反映 | サブメッシュ単位で meshlet 化(meshlet はマテリアルスロットを跨がない)。LOD は各段でサブメッシュ index を簡約 | 「クラスタは 1 マテリアル(`counts` の slot)。LOD の DAG はメッシュ全体で、簡約後の三角形を材質で分けてからクラスタ化する」 |

## 4. アルゴリズム

### 4.1 段階 1(`BuildMeshlets.cpp`)
1. `BuildSeamProtect`(:435-471)と :2086-2091 を削除。`crossSubmeshLock` は `BuildCrossSubmeshLock` だけ(段階 1 の間は残る)。
2. `BuildDagLevel` の `permanentCanonical`(:1141-1148)は Lock ビットだけで作る(今も `!= 0` 判定なので、Protect が来なくなれば自動的にそうなる。コメントを直す)。
3. 診断 :1211-1239: `protectedSeam` の分岐を外し、`seamPositions` を別ループで数える(位置の代表ごとに、複製の UV0 / 色 / UV1 が代表と違うものがあれば 1。
   `BuildSeamProtect` の `sameSeamAttributes` :439-455 を `IsSeamPosition` として残して使う)。
4. `QuadricSimplify.cpp`: `kProtectAsLock` / `wedge.protect` / `_positions[].protect` / `allPaired` の規則を削る(:59-60 / :160 / :173 / :415-419 / :807 / :1195-1217 / :1477)。
5. テスト専用の固定: `MeshletBuildOptions::pinnedVertexLock`(`std::span<const unsigned char>`、頂点ごとの Lock ビット、全段の `lock` の初期値に OR)。
   `DagKeepsBorderWithStalledRootsWatertight` が「止まる領域」を作るためだけに使う(§5)。cook ホストは渡さない。
6. 不連続線のずれ(D2'): `DiscontinuityEdges(mesh, indices, positionRemap)` = 位置の辺 → 種類ビット(辺を共有する三角形の**どれか 2 枚**の端点の
   wedge の UV0 / 色 / UV1 の不一致。段階 2 では三角形の材質の不一致を足す(ビットは `MeshDiscontinuityKind` に足す形。段階 1 では引数を持たない)。
   3 枚以上の共有も集合で判定 = 決定的。色 / UV1 は `vertexAttributeFlags` が立っているときだけ比べる = 簡約が見る属性と同じ)。
   `DiscontinuityDeviation(mesh, 入力の辺, 出力の辺)` =
   種類ごと・連結成分ごと(端点の位置の共有で入力と出力の成分を対応させる)の二方向の標本距離。対応があれば頭打ちなし、対応の無い入力の成分(消えた)= 半径、
   対応の無い出力の成分(跳び)= 入力の同種の全辺までの距離(無ければ半径)。簡約(通常 / sloppy の採用後 / QEM)と部品の削除の**後**に `simplified` から
   測り、`stepError = max(…, pruneError, discontinuityDeviation)`。集合体(`aggregateGeometry`)の経路には掛けない(葉の統合は頂点と四角形を作り直すので
   入力と出力の不連続線が対応しない。誤差も max 合成で加算ではない = 段階 1 の対象外)。
   `StepErrorSource::Discontinuity` を足し、`TallyStepError` / 印字 / `AccumulateMeshletBuildDiagnostics` / 全バイトのテストに追従。
   RenderMesh.h に公開する(テストが独立に同じ量を測るための入口ではなく、テストは自前の実装で測る = 検査の独立性)。

### 4.2 段階 2(`BuildMeshlets.cpp`、`BuildDagLevel` の簡約前後)
```
BuildMeshlets:
  Phase 1: サブメッシュごとに LOD0 を BuildAndEmit(slot, subMeshIndex)   // 不変。WorkCluster に materialSlot / subMesh を持たせる
  currentLevel = 全サブメッシュの LOD0 クラスタの連結
  for level in 1..kMaxDagLevels: BuildDagLevel(mesh, currentLevel, ..., pinnedLock, ...)   // サブメッシュのループなし(集合体と quadricSimplify は従来のループ + Lock)

BuildDagLevel(グループ g):
  tris = members の三角形(global index 3 つ + slot)
  slots = tris に現れる slot の集合(k 個。ZEN_ASSERT(k ≤ kGroupMaxClusters) = 10。static_assert(11 + kGroupMaxClusters ≤ 32))
  局所頂点: key (globalIndex, slot) → local。positions / 属性(法線・UV0・色・UV1)を元からコピー、one-hot[k] を slot から、lock[local] = lock[globalIndex]
  simplified_local = meshopt_simplifyWithAttributes(局所配列, 重み = [kAttributeWeights, 色, UV1, 材質 w] × 尺度係数, lock, target, FLT_MAX,
                                                   ErrorAbsolute | Permissive, &absoluteError)
  出力三角形 t: material(t) = 多数決(local の slot × 3。3 つとも違えば最小 slot)、global index = key から
  simplified(global) で PruneFreeComponents(不変)。k ≥ 2 なら sloppy は使わない(groupsSloppySkippedMultiMaterial++)
  discDeviation = DiscontinuityDeviation(入力の不連続の辺(uv0/color/uv1/material), 出力の不連続の辺)   // D2'。材質は material(t) で判定。消えた材質 = material の成分が消える
  stepError = max(min(max(簡約, sloppy × 2), 辺の上限), pruneError, discDeviation)
  groupsMaterialVanished += (入力に有って出力に無い slot がある) ? 1 : 0   // 発生件数(D8''。段の誤差を決めた項とは独立)
  for slot in 出力に現れる slot: BuildAndEmit(simplified[slot], slot, subMeshOf(slot), groupCenter, groupRadius, groupError)  // 同じ球・誤差
  record.members / generated / error / 球 は従来どおり(generated は全材質のクラスタ)
```
- 局所配列の費用: 今は呼び出しごとに**メッシュ全頂点**の二次形式を確保・memset している(upstream 2419-2432。Zen は `mesh.vertices.size()` を渡す :1395-1396)。局所配列なら
  グループの頂点数で済む = cook 時間はむしろ下がる見込み(未計測)。
- 局所配列にすると「グループが使わない複製」が入力から消え、upstream の分類がわずかに変わりうる(入力外の複製は Permissive では辺を持たないので Complex / Fringe
  扱い。局所では存在しない)。単一材質のメッシュでも結果のバイト列が変わりうるので、段階 2 は **2a(局所配列だけ。材質チャネルなし。期待 = 中立)→ 2b(全体 DAG +
  one-hot)**の順に入れて別々に測る(§6)。
- `WorkCluster` に `materialSlot` と `subMesh` を足す(発行時に `meshletSubMesh` へ書く値と同じ)。`EmitMeshlet` にサブメッシュ番号を渡し `mesh.meshletSubMesh.push_back`。
- `BuildMeshStreamingLayout` は不変(構造の検査 :141-146 と代用形状 :420-456 は `meshletSubMesh` をクラスタごとに読むだけ。グループの members が同じサブメッシュで
  あることは前提にしていない)。階層の木は dagGroups の段と members だけ(`MeshletHierarchyCull.md` §2.1)。
- 段数の上限 `kMaxDagLevels = 12`(:56)と木の深さ 14 / 子 8(`RenderMesh.h` :271-275)は変えない。メッシュ全体の DAG でも段数は「サブメッシュ間の最大」だったので
  増える向きではない。断片化で 1 段のグループ数が増えると木の深さが 1 増えうる(超えると cook / ロードが明示的に失敗する = 黙って通らない。Venice の余裕は未計測)。

## 5. テスト

### 5.1 変える既存テスト(`RendererTests/Private/MeshletCookTest.cpp` ほか)
| テスト | 今の固定内容 | 段階 | 新しい検査 | わざと壊すと落ちる確かめ方 |
|---|---|---|---|---|
| `KeepsMaterialSlotPartition` :267-296 | 各クラスタの元頂点が自 slot の LOD0 頂点集合の内側(= 横断なし) | 2 | fixture は `MakeGridMesh(32, 32)`(分割は `cellsZ / 2` = z 16。期待値は fixture から導き、座標を直書きしない)。(1) 全クラスタの slot ∈ {subMeshes の slot}、(2) LOD0 クラスタは従来どおり自 slot の集合の内側、(3) `subMeshes[meshletSubMesh[m]].materialSlot == SlotOf(m)` を全 m で、(4) **`materialAttributeWeight = 1e6` の cook**(横断の罰金が巨大。この fixture の段 1 では自由な縮約が十分にあるので横断は起きない見込み = 起きたら前提エラーで知る。1e6 は規則ではなく fixture の条件。D7)で、**段 1** の全クラスタの元頂点が自 slot の LOD0 頂点集合の内側(従来の検査そのまま)、かつ段 1 に slot 0 と slot 3 のクラスタが**両方**ある(深い段は、自由な縮約が尽きると横断が残るので見ない)、(5) 既定の重みの cook で、粗い段に「slot 0 のクラスタが LOD0 で slot 3 だけが使った頂点を参照する」クラスタが**ある**(横断の正例)。多数決そのものは単体テスト T2'(§5.2)で独立に見る | 多数決を固定値 0 → (4)(段 1 に slot 3 が無い)。固定値 3 → (4)(slot 0 が無い)。反転 → (4)(slot 3 の形を slot 0 と呼ぶ = 自 slot の集合の外)。`meshletSubMesh` を一括付与に戻す → (3)。(1)(3) は値域と内部整合の検査なので「固定値 0 + 逆引き 0」を拾えない(Codex 1 巡目)= (4) が本体。位置の帯(重心 ± 1 辺)は使わない: 1 回の簡約呼び出しの中で縮約は連鎖するので「段 1 = 1 辺の移動」ではない(Codex 2 巡目) |
| `DagKeepsSplitMaterialBorderWatertight` :690-731 | UV / 法線で分かれた 2 サブメッシュ境界で外周一致 | 1・2 | 検査は不変(グループ外周の位置一致 `CountDagGroupsWithBoundaryMismatch` :164-198 は材質境界がグループの内側で動いても成り立つ)。説明文(:687-689「境界が固定されず」)を「境界は動くが位置の外周は水密」に変える | (設計時の想定)持ち越し(:1276-1304)を外す・`LockGroupBorders` の複製ロック(:626-635)を外す。**実測ではどちらも落ちない**(§5.3 の 13。段階 1 ではサブメッシュ境界が `permanentLock` で全段固定される) |
| `DagKeepsBorderWithStalledRootsWatertight` :780-790 | 面ごと UV の領域(Protect で止まる)の隣で外周一致。`ASSERT_GT(roots, 4)` | 1 | 止まる領域を `pinnedVertexLock` で作る: 分かれた領域の位置のうち**滑らかな領域と共有する境界線を除く内側**だけを Lock(境界線を含めると、持ち越しが壊れても注入の Lock が縁を守ってしまい検出できない)。実装では境界線 = x == 23、固定 = x < 23(§5.3 の 7)。根 > 4 の前提と外周一致は不変 | 持ち越しを外す(縁が注入の Lock に守られないので割れる)= 実測 5 グループで外周不一致(§5.3 M3) |
| `DagPrunesSmallDetachedPartsWithoutHoles` :794-842 | 面ごと UV の箱 64 個が部品削除で消え、根の三角形 < 5%、外周一致 | 1 | 箱は Permissive で縮約されうる。**閉じた部品も縮約だけで消える**(実測 = 設計時の「裏返りで拒まれる」推定は外れ。§5.3 の 12)。検査は不変。説明文を直す | (設計時の想定)部品削除(:1411)を外す → **実測では落ちない**(§5.3 M2b)。この検査を壊すのは持ち越し・固定の方 |
| `PrunedComponentErrorIsNotCappedByEdgeLength` :940-1020 | 棒(面ごと UV・80 三角形)が丸ごと消えたグループの段の誤差 ≥ 0.45。`before − after ≥ 80` で検出 | 1 | 棒は段階 1 で縮約されるので「80 の倍数で減る」は成り立たない。部品ごとに位置で三角形を追跡し、members に有って generated に無い部品を検出。期待値 = その部品の members 時点の半径(`PruneFreeComponents` と同じ式で測る)× 0.9、かつ前提 = 半径 > 辺の上限。部品は細長い四面体ではなく**低い四角い帯**(辺縮約で縮まない = Border + 裏返り)にし、面の頂点は `pinnedVertexLock` で固定する(§5.3 の 8 に理由と実測) | `max(…, pruneError)` を外す(§5.3 M2a)。部品の削除を外す(M2b) |
| `SloppyFallbackReducesRootsOnSeamHeavyMeshWatertight` :848-859 | 継ぎ目だらけで止まる領域が sloppy で根が減る | 1 | 継ぎ目は止まらなくなる。止まる領域の候補 = (a) 折り返しの多い高周波の起伏(辺縮約が裏返りで拒まれ、格子併合は通る)、(b) それで決定的に作れなければ `SimplifySloppyFallback` を `SloppyCandidateKeepsBoundary` と同じく公開関数にし、グループの index 列と Lock を直接渡して「結果が短く、外周が一致」を単体で見る(DAG の止まりに依存しない)。(b) のときは根の比較は落とす。**実装は (b)**(`SimplifySloppyIndices` + `SloppyFallbackShortensGroupAndRejectsChangedBoundary`。(a) が駄目だった理由は §5.3 の 9) | 採用判定を外す → 外周(M8a)。退避を外す → 短くならない(M8b) |
| `SloppyFallbackSkipsDoubleSidedMesh` / `SloppyCandidateBoundaryCheckRejectsHolesAndNonManifold` :864-934 | 退避の採用判定 | — | 不変 | — |
| `DagConvergesOnHardEdgedMesh` :1024-1041 | 法線だけの複製が根 ≤ 8・根の三角形 < 5%・外周一致 | — | 不変(両段階で残す) | Permissive を外す |
| `SimplifyErrorIsCappedByEdgeLength` :1046-1095 | 段の誤差 ≤ 辺の上限 | — | 不変 | — |
| `DagMetricsShowHealthyConvergenceOnDenseGrid` :662-685 | 根 ≤ 8 ほか | 2 | 根の理想 = 1 に合わせて `rootClusterCount ≤ 8` は残し、2 サブメッシュの格子で根が 1〜2 になることを別に見る(§5.2 T3) | — |
| `DagLevelDiagnosticsMatchCookOutput` :1617-1848 | 診断あり / なしのバイト一致 + 恒等式 + `lockedSubmeshBorder > 0`(grid)/ `protectedSeam > 0` と `sloppyAdoptedTotal > 0`(faceted) | 1・2 | バイト一致・恒等式は不変。欄の期待: 段階 1 で faceted は `seamPositions > 0`(継ぎ目の存在は数える)、`sloppyAdoptedTotal > 0` は落とす(止まる前提が無い。採用の計数は `groupsSloppyAdopted > 0 ⇔ finalTriangles < prunedTriangles` の恒等式で守る)。段階 2 で grid は `materialBorderPositions > 0` かつ `lockedSubmeshBorder == 0`(全体 DAG の経路)。新しい欄の恒等式: `groupsMultiMaterial ≤ groups`、`groupsMaterialVanished ≤ groups`(発生件数。段の誤差を決めた項とは独立 = 含意は置かない)、`stepErrorFromDiscontinuity` は段の誤差の内訳の 1 項(Σ 内訳 = `groupsProgressed` の既存の等式に入る) | 足し込みを 1 か所落とす |
| `AccumulateMeshletBuildDiagnosticsCoversEveryField` :1874- | 全バイト | 1・2 | 欄の増減に追従(全バイト比較のまま) | — |
| `MeshVertexAttributes.SimplificationKeepsColorFeatures` :260-273 | 色を見る簡約が縞の頂点を 2 倍超残す(相対比較) | — | 不変(Protect ではなく属性重みの契約 = 段階 1 と整合) | 色の重みを 0 にする |
| `FoliageMeshletTest` :254-410 | 葉面積を slot で集計 | — | 不変(集合体は段階 2 の対象外 D9)。段階 1 で幹の簡約が変わる(葉面積 ±25% の判定が通ることを確かめる) | — |
| `MeshletCookedAssetAudit.AllCookedMeshesSatisfyInvariants` :75-252 | cooked 全件の slot ≤ maxSlot ほか | 2 | 不変(再 cook 後に通す)。`DISABLED_SubmeshBoundaryShareOfRoots` :483 は段階 2 でも 0 にはならない(Lock を見ずに LOD0 の共有位置を根が参照するかを数えるだけ。§6 の 2 = 参考値) | — |
| `MeshStreamingLayoutTest.FallbackIsAValidCutOfTheDag` :251-299 | 代用形状 = 切り口 | 2 | 不変。fixture `MakePaged` は 2 サブメッシュ(slot 0 / 3 :55-57)なので、段階 2 では自動的に材質をまたぐグループを通る。空の代用範囲(小さい材質が根の前に消えた)を許す期待を明記(`MeshStreaming.md` :360 が既に許す) | — |

### 5.2 新しいテスト
| 名前(案) | 内容 | わざと壊す |
|---|---|---|
| T1 `MeshletCookTest.DiscontinuityDeviationEntersStepError`(段階 1、D2') | 平らな格子の中央に**閉じた島**(開いた縁に触れない 6×6 セル)を置き、島の内側だけ頂点カラーを**小さく**(色差 0.1 = 属性の費用 ≪ 1 セルのずれ)変えた複製で境界を作る(位置は共有・属性だけ違う = 継ぎ目。島にするのは、板を 2 分する直線だと両端が開いた縁に当たって upstream の Fringe = Fringe へしか潰せない頂点になり、継ぎ目の辺が最後まで残りうるため)。`sloppyFallback = false`(通常経路の出力を見る)。全段で外周一致。各グループで、テストが**自前の実装で**不連続線(members / generated の三角形のうち、辺を共有する三角形のどれか 2 枚の端点の色が違う位置の辺)の連結成分ごとの二方向の標本距離 d(端点を共有する成分どうしを対応させ、対応があれば頭打ちなし、generated に対応が無ければ members の成分の半径 = D2' と同じ規則)を測り、d > 0 のグループは `group.error − 子の最大 ≥ d × 0.9`。前提: d > 0 のグループが 1 つ以上ある(無ければ前提エラー = 島が全段で動かない) | `discontinuityDeviation` を外す → 落ちる(色差 0.1 の属性の費用は 1 セルのずれより小さい)。Protect を戻しても境界は Seam に沿う縮約で動きうる(upstream `kCanCollapse` Seam → Seam)ので、Protect は壊し方に使わない(Codex 2 巡目) |
| T1b `MeshletCookTest.MeshoptAttributeErrorEntersResultError`(段階 1、D2 = lib の確認) | 8×8 セルの平らな板の**外周の頂点を `Lock`**(縁の拘束二次形式の角切りで位置の誤差が出ないように)し、内側の頂点に決定的な疑似乱数の頂点カラー(勾配 ≠ 0 = どの縮約も補間を変える。`SimplifyErrorIsCappedByEdgeLength` :1046-1065 の法線と同じ作り)を与え、`meshopt_simplifyWithAttributes`(`ErrorAbsolute \| Permissive`、目標 = 半分、DAG を通さない)に直接掛ける。同じ入力・同じ目標で色の重みだけ変える。設計時の期待「重み 0 で `result_error ≤ 1e-6`」は実機で成り立たない(lib は属性なしでも 3.16e-4 を返す = §5.3 の 10)ので、検査は「重み 0 ≤ 属性なし × 2」「重み 0.5 ≥ 属性なし × 100」 | lib が属性誤差を返さない(upstream と別ビルド)→ 落ちる = §8 の前提の実機確認(**確認済み: 入る**)。塗り分け(三角形内で一定の色)では線に沿う縮約が費用 0 で半減できるので、この検査の入力には使えない(D2 / D7。Codex 2 巡目) |
| T1c `MeshletCookTest.DiscontinuityEdgesClassifyKinds`(段階 1、D2'。Codex 実装レビュー 1 巡目の指摘 = T1 だけでは種類の分離・対応の規則を検証できない) | 四角形を対角で 2 三角形に分け、片方が端点(辺の小さい側 / 大きい側)の複製を使う小さな入力で `DiscontinuityEdges` を直接: 種類ビット(uv0 / 色 / UV1。法線だけの違いは不連続でない)、色 / UV1 は `vertexAttributeFlags` が立つときだけ、3 枚が共有する辺で 1 枚だけ wedge が違えば不連続(2 枚とも同じ wedge なら不連続でない)、三角形の順と頂点の回転で結果(昇順の辺の列)が変わらない | 種類の判定・flags の参照・大きい側の wedge の比較・3 枚目以降の比較を落とす → 落ちる |
| T1d `MeshletCookTest.DiscontinuityDeviationFollowsCorrespondenceRules`(段階 1、D2') | 位置だけの頂点と手で与えた辺の列で `DiscontinuityDeviation` を直接(期待値は手計算。別の規則では別の値になる入力): 対応のある線は頭打ちなし(1.0 > 半径 0.5 / 0.71)、消えた線 = 成分の半径(1.0。出力の線までの距離なら 10)、跳び = 入力の同種の全辺までの距離(10。半径なら 1.0)、種類は別々(10。混ぜると 1.0)、対応のある線は対応する成分だけを相手に測る(4.0。出力の全辺を相手にすると 1.5)、片側だけ = 半径(2.0)、辺の列を逆順にしても同じ値 | 括弧内の別の規則にする → 落ちる |
| T2 `MeshletCookTest.MaterialBorderMovesAndSmallRegionVanishes`(段階 2) | 64×64 の格子で slot 1 を 6×6 セルの小領域(残りは slot 0)。(a) 全段で外周一致、(b) 全クラスタ 1 材質・slot ∈ {0, 1}・`meshletSubMesh` 整合、(c) ある段から slot 1 のクラスタが 0 になり(前提: そういう段がある)、その段のグループの `stepError`(= `group.error − 子の最大`)≥ **そのグループの members の時点**の材質境界の成分の半径 × 0.9(テストが members の三角形から自前で測る。LOD0 の島の半径ではない: 島は段ごとに縮むので、消えた段の増分は消える直前の大きさ。Codex 3 巡目の指摘)、(d) 根は 1〜2(サブメッシュ数ではなく)、(e) 前提: 段 1 に slot 1 のクラスタがある(無ければ前提エラー = 全親を slot 0 にする壊し方も拾う)。`materialAttributeWeight = 1e6` の cook では段 1 の slot 1 のクラスタの元頂点が LOD0 の slot 1 の頂点集合の内側、(f) 両材質が残っていて材質境界が動いた段(テストが自前で測った材質境界の辺の成分ごとの二方向の標本距離 d > 0。前提: そういうグループがある)で `stepError ≥ d × 0.9` | 多数決を固定 0 → (e) の前提。`discontinuityDeviation` を外す → (c)(消えた成分の半径が無い)と (f)。material の種類を D2' から外す → (c)(f)(uv0 / 色の種類はこの fixture に無い)。全体 DAG をサブメッシュごとに戻す → (c)(消えない)と (d) |
| T2' `MeshletCookTest.MajorityMaterialSlotRules`(段階 2) | `MajorityMaterialSlot(a, b, c)`(`RenderMesh.h` に公開する純関数。D8 の規則)を直接: (0,0,0)→0、(0,0,3)→0、(3,0,3)→3、(0,3,3)→3、(1,2,3)→1(3 つとも違えば最小)、(2,1,3)→1、(5,5,2)→5 | 固定値・反転・最大を返す → 落ちる。統合テスト(上の (4)(e))とは独立 |
| T3 `MeshletCookTest.WholeMeshDagRootsBelowSubmeshCount`(段階 2) | 2 サブメッシュの起伏格子(`MakeGridMesh(64, 64, 1.5f)`)で根 ≤ 2、DAG が 1 本(dagGroups の最深段のメンバーが両 slot を含む) | 境界を Lock に戻す → 根 ≥ 2 かつ最深段が単一 slot |
| T4 `MeshletCookTest.QuadricSimplifyKeepsLegacySubmeshDag`(段階 2、D7) | `quadricSimplify = true` で 2 サブメッシュの格子を cook し、従来の `KeepsMaterialSlotPartition` の検査(全クラスタが自 slot の LOD0 頂点集合の内側)+ 外周一致が通る = QEM は従来のサブメッシュごとの DAG | QEM を全体 DAG に通す → 横断が出て落ちる(QEM は材質チャネルを持たないので多数決が成り立たない) |
| T5(削除) | 17 材質のフォールバックは到達不能(k ≤ グループのクラスタ数の上限 10。Codex 1 巡目の指摘)。代わりに D7 の `static_assert(11 + kGroupMaxClusters ≤ 32)` と `ZEN_ASSERT(k ≤ kGroupMaxClusters)` | — |
| T6 GPU `MeshletVisBufferTest`(段階 2) | 2 サブメッシュ(不透明 + `TestHalfMaskMaterial` の Masked)の cook 資産を VisBuffer で描く。LOD0 のしきい値ではバケット別の画素数が段階 2 前の cook(または LOD0 のレガシー経路)と一致。粗いしきい値(両材質が残る段 = 小領域が消える前)では**両側で両方向**: A 側にバケット B の画素が出ず A の画素が残り、B 側にバケット A の画素が出ず B の画素が残る(帯 = 分割面から、その段の cook 資産の三角形の最長辺の 2 倍。縮約の連鎖で 1 辺より動きうるので、帯は fixture の実測で決めて記録する) | 多数決を固定 → B の画素が消える。反転 → 両側で入れ替わる |
| T7 GPU 影ビン(段階 2) | `ShadowOpaqueBinsMatchWholeListDispatch` :6491 / `MeshletShadowMaskedDrawsByBucketOnly` :6279 を「片面 + 両面 + Masked が 1 メッシュのサブメッシュ」の cook 資産で。深度のバイト一致 | — |
| T8 GPU 階層カリング(段階 2) | `HierarchyCullMatchesFlatCull` :7194 / `HierarchyTwoPhaseMatchesFlatCull` :7661 / `PagedHierarchyCullMatchesFlatCullAndRequests` :7824 を材質をまたぐグループを持つ cook で(`MakePaged` が既に 2 サブメッシュ) | — |
| T9 RT(段階 2) | 代用形状に空の範囲(indexCount 0)を持つページ化メッシュで BLAS ビルドが失敗せず DebugLayer / GBV が黙っている(D3D12 の挙動を確定。§8) | — |
| T10 読み手(段階 2、D12) | slot をスロット表の外に書き換えた cooked を `ReadMeshAsset*` が拒む | 検査を外す |

- 今の RendererTests の GPU テストは全部 1 サブメッシュ(slot 0)の合成メッシュ(`MeshletVisBufferTest.cpp` :81 / :114-115)。T6〜T8 の 2 サブメッシュ fixture を 1 つ作って共有する。
- 「わざと壊すと落ちる」は実装時に全部実行して記録する(`MeshletRevision.md` A4 :237-238 と同じ形で本書 §5 に追記)。段階 1 の記録 = §5.3。

### 5.3 段階 1 の実装記録(2026-10-12)

**手順 0: 現状のまま Protect だけ外す(`BuildSeamProtect` の OR を止める)と落ちるもの**(Debug、`MeshletCookTest.* : FoliageMeshletTest.* : MeshVertexAttributes.* :
MeshStreamingLayoutTest.* : MeshletCookedAssetAudit.*` = 55 件中 51 PASS / 4 FAIL。外周一致 `CountDagGroupsWithBoundaryMismatch` はどれも落ちていない = §8 の推測どおり前提アサート群):

| テスト | 落ちた assert(ファイル:行) | 期待 / 実際 |
|---|---|---|
| `DagKeepsBorderWithStalledRootsWatertight` | `MeshletCookTest.cpp:787` `ASSERT_GT(metrics.rootClusterCount, 4u)` | > 4 / 1(前提: 止まる領域が無くなった) |
| `SloppyFallbackReducesRootsOnSeamHeavyMeshWatertight` | `:857` `EXPECT_LT(rootsWith, rootsWithout)` | < / 1 vs 1(止まらないので退避も採用されない) |
| `PrunedComponentErrorIsNotCappedByEdgeLength` | `:1017` `EXPECT_GE(group.error - maxChildError, 0.45f)` ×5 | ≥ 0.45 / 0.100000024 ×3・0.350000024 ×2(棒が縮約で短くなってから消える) |
| `DagLevelDiagnosticsMatchCookOutput`(faceted) | `:1842` `protectedSeam > 0 == expectSeamProtect` / `:1845` `EXPECT_GT(sloppyAdoptedTotal, 0u)` | true / false、> 0 / 0 |

**実装(§4.1 の 1〜6 を全部)と、設計からのずれ**(設計書側は本節と該当箇所を直した):

1. `BuildSeamProtect` と OR を削除。`crossSubmeshLock` は `permanentLock`(サブメッシュ境界の Lock + `pinnedVertexLock`)に改名。`permanentCanonical` は Lock ビットだけ。
2. 診断: `protectedSeam` → `seamPositions`(`BuildSeamPositions` = 位置の代表ごと。色 / UV1 は `vertexAttributeFlags` が立っているときだけ比べる。旧 `BuildSeamProtect` は
   flags を見ずに比べていた = 簡約が見ない属性で継ぎ目と数えない方へ揃えた)。`stepErrorFromDiscontinuity` / `StepErrorSource::Discontinuity`。印字は
   `positions lock: submesh% / border% | seam%`、`stepErr: simp/sloppy/edge/prune/disc/other`。
3. `QuadricSimplify.cpp`: `kProtectAsLock` / `Wedge::protect` / `Position::protect` / `allPaired` を削除(`QuadricSimplify.h` の lock の説明も)。
4. `MeshletBuildOptions::pinnedVertexLock`(`std::span<const unsigned char>`。Lock ビットを `permanentLock` に OR。診断では `lockedSubmeshBorder` に入る)。
5. D2': `DiscontinuityEdges` / `DiscontinuityDeviation` を `RenderMesh.h` に公開(`MeshDiscontinuityKind` = uv0 / color / uv1 のビット。material は段階 2 で足す)。
   通常 / QEM の簡約 → 部品の削除 → sloppy の採用の**後**に `simplified` から測る。集合体の経路には掛けない(§4.1 の 6 に明記)。
6. 公開関数 `SimplifySloppyIndices`(`SimplifySloppyFallback` をそのまま呼ぶ。テスト用。下の (f))。
7. **ずれ (d)** `DagKeepsBorderWithStalledRootsWatertight`: 固定する内側は **x < 23**(設計の「x < 24 の内側 = 境界線 x == 24 を除く」は読み違い。`MakeFacetedGrid(…, 24, …)` は
   3 頂点とも x < 24 の三角形 = セル x ≤ 22 を面ごとに分けるので、分かれた領域と滑らかな領域が共有する位置 = 境界線は x == 23)。
8. **ずれ (e)** `PrunedComponentErrorIsNotCappedByEdgeLength`: 細長い四面体は採らない(四面体は全部の二面角が 75.5° 以上にはならない = 正四面体で 70.5°。meshoptimizer の
   裏返り判定(法線の回転 ≈ 75° 超で拒否)をどこかの辺縮約が通る = 縮約で消える)。代わりに**低い四角い帯**(一辺 0.3・高さ 0.03・側面 8 三角形・継ぎ目なし):
   全頂点が開いた縁の上(Border)で、縁に沿う縮約は隣の側面が約 90° 回って拒まれ、縁でない辺は Border どうしで潰せない = 辺縮約で一切縮まない = 消す経路は
   部品の削除だけ。さらに**面(格子)の全頂点を `pinnedVertexLock` で固定**する: 固定しないと面が段ごとに縮み、帯が消える段 L5 で面 6 枚 → 0 の縮約の誤差
   (縁の拘束 ≈ 1.056)が帯の半径(0.2127)を超えて段の誤差を決め、`max(…, pruneError)` を外しても落ちなかった(実測)。固定すると段 1 で簡約が進まないまま
   (誤差 0)帯だけが削除され、段の誤差 = 0.2127 = 半径。前提として診断 `stepErrorFromPrune > 0` も見る。sloppy は切る。
9. **ずれ (f)** `SloppyFallbackReducesRootsOnSeamHeavyMeshWatertight` → §5.1 の (b) = 公開関数の単体テスト `SloppyFallbackShortensGroupAndRejectsChangedBoundary`
   (起伏の格子 32×32 を 1 グループとして渡す。(1) 開いた縁を渡す: 6144 → 2838 index(目標 3072)・外周一致・誤差 0.4436、(2) 開いた縁を渡さない: 外周が
   変わるので採用しない = 空)。(a) の案は 2 つとも駄目だった(実測): 市松 ±2.0 の卵パック状は根 1(尖塔 → 谷は 80° 回って拒まれるが、対角の尖塔 → 尖塔は
   壁が壁のまま(cos ≈ (8A²−1)/(8A²+1))で通る)。固定した平面の上の自由な尖塔(高さ 4)は止まる(根 13)が、退避の結果が辺多様体でなくなり 1 つも採用されない(根 13 のまま)。
10. **ずれ (g)** T1b `MeshoptAttributeErrorEntersResultError`: Zen の lib では平らな板の内側の縮約でも `result_error` が 0 にならない(属性なしの `meshopt_simplify`
    でも 3.16e-4 = √1e-7(板の一辺 8)、重み 0 の属性つきで 3.87e-4。Permissive / Lock の有無で変わらない = 切り分けの印字)。検査を「重み 0 ≤ 属性なし × 2」
    「重み 0.5 ≥ 属性なし × 100」に変えた(実測: 重み 0.5 → 1.22072)。**属性の飛びが返り値に入ることは確認できた**(D2 の前提 OK。代替の実装は不要)。
    下限の出どころ(lib の実装)は未確認。
11. T1 `DiscontinuityDeviationEntersStepError`: 64×64・セル 0.05・島 6×6・色差 26/255。色の境界が動いた / 消えたグループ 4、ずれの最大 0.1069 m。全グループで
    `stepError ≥ d × 0.9`・外周一致。Permissive を外すと島が全段で動かず前提が落ちる(= Permissive ありで境界が動く確認にもなる)。
12. `DagPrunesSmallDetachedPartsWithoutHoles`: 「部品削除を外す」では**落ちない**(箱は Permissive の縮約で潰れて消える = 実測)。検査(根の三角形 < 5%・外周一致)は不変。
13. `DagKeepsSplitMaterialBorderWatertight`: 「持ち越しを外す」「`LockGroupBorders` の複製ロックを外す(代表だけ固定)」のどちらでも**落ちない**(実測。サブメッシュ境界は
    `permanentLock` で全段固定される / meshoptimizer は `vertex_lock` を同じ位置の複製へ伝播する = 推定)。説明文だけ直した。

**わざと壊す → 落ちる(実行した結果。全部戻して 57 件 PASS を確認)**:

| 壊し方 | 落ちたテスト(assert) | 結果 |
|---|---|---|
| M1 `max(…, discontinuityDeviation)` を外す | T1 `:1501` `stepError ≥ d × 0.9` ×4(2.9e-5 … 5.7e-4 vs 0.043 … 0.096) | 落ちる |
| M2a `max(…, pruneError)` を外す | `PrunedComponentError…` `:1143` ×16(0 vs 0.1914) | 落ちる(面を固定する前の fixture では落ちなかった = 上の 8) |
| M2b 部品の削除の呼び出しを外す | `PrunedComponentError…` `:1054` `ASSERT_FALSE(dagGroups.empty())` | 落ちる。`DagPrunesSmallDetachedParts…` は落ちない(12) |
| M3 持ち越しを外す(その段で根に確定) | `DagKeepsBorderWithStalledRootsWatertight` `:805` 外周不一致 5 グループ | 落ちる。`DagKeepsSplitMaterialBorder…` / `DagPrunes…` は落ちない(13) |
| M4 Permissive を外す | `DagConvergesOnHardEdgedMesh` `:1166` 根 49 > 8・`:1167` 根の三角形 3,080 ≥ 8,192/20。T1 の前提(動いたグループ 0) | 落ちる |
| M5 色の重み `kColorAttributeWeight` = 0 | `MeshVertexAttributes.SimplificationKeepsColorFeatures` `:272`(79 vs 158)。T1 は通る(D2' は重みに依らない) | 落ちる |
| M6 `AccumulateMeshletBuildDiagnostics` の 1 行(`stepErrorFromDiscontinuity`)を落とす | `AccumulateMeshletBuildDiagnosticsCoversEveryField` `:2388` 段 0〜2 | 落ちる |
| M7 T1b の色の重みを 0 | `MeshoptAttributeErrorEntersResultError` `:1589`(3.87e-4 vs 3.16e-2) | 落ちる |
| M8a sloppy の採用判定(`CandidateKeepsBoundary`)を外す | `SloppyFallbackShortensGroupAndRejectsChangedBoundary` `:914` 空でない・`:915` 誤差 0.474 | 落ちる |
| M8b sloppy の目標 = 入力(退避を外す) | 同 `:906` 6144 ≥ 6144・`:907`・`:914`・`:915` | 落ちる |
| M9 `TallyStepError` の `Discontinuity` の足し込みを落とす | `DagLevelDiagnosticsMatchCookOutput` `:2242` level 1(faceted)14 vs 7 | 落ちる(faceted の段 1 は 14 グループ中 7 が D2' で決まる) |
| M10 `LockGroupBorders` の複製ロックを外す(代表だけ) | — | **落ちない**(13。QEM opt-in と部品の削除だけが複製ごとの Lock を見る = 既存テストに無い) |
| M11 `OneWayDeviation` の消えた線を半径ではなく出力の全辺までの距離で測る(Codex 実装レビュー後に追加) | T1d `DiscontinuityDeviationFollowsCorrespondenceRules`(2)(10 vs 1.0) | 落ちる |
| M12 `DiscontinuityEdges` で辺の大きい側の wedge を比べない | T1c `DiscontinuityEdgesClassifyKinds` `:1715`「uv0 / high」(辺 0 vs 1) | 落ちる |

**cook 診断の段ごとの表(`MeshletCookedAssetAudit.DISABLED_DagLevelStatisticsOfLargestMeshes`、Sandbox の非ページ化メッシュ上位 12・greedy、2026-10-12。
テスト exe が cook し直すので再 cook 前の cooked には依らない)**: 12 メッシュ、クラスタ 24,291(LOD0 11,597・根 62)、三角形 2.82M(根 5,808)、段 11。

| 段 | groups | stall(持ち越しクラスタ) | simp/in | positions lock: submesh% / border% \| seam% | stepErr: simp/sloppy/edge/prune/disc/other |
|---|---|---|---|---|---|
| L1 | 1,462 | 0 | 50.0% | 0.5 / 8.0 \| 7.6 | 729 / 0 / 2 / 0 / **731** / 0 |
| L2 | 773 | 0 | 50.0% | 1.0 / 9.4 \| 11.5 | 361 / 0 / 2 / 0 / **410** / 0 |
| L3 | 411 | 0 | 50.1% | 2.0 / 9.5 \| 16.0 | 170 / 0 / 4 / 0 / **237** / 0 |
| L4 | 208 | 2(16) | 50.4% | 3.7 / 9.1 \| 21.8 | 86 / 0 / 1 / 0 / **119** / 0 |
| L5 | 104 | 0 | 49.8% | 3.7 / 7.3 \| 26.5 | 47 / 0 / 3 / 0 / **54** / 0 |
| L6 | 55 | 0 | 49.7% | 7.1 / 6.5 \| 33.1 | 26 / 0 / 6 / 0 / 23 / 0 |
| L7 | 33 | 0 | 53.1% | 13.2 / 3.3 \| 42.9 | 20 / 0 / 2 / 0 / 11 / 0 |
| L8 | 22 | 2(18) | 57.7% | 22.8 / 0.3 \| 52.3 | 11 / 0 / 2 / 0 / 7 / 0 |
| L9 | 15 | 0 | 49.6% | 0.1 / 0.0 \| 45.9 | 5 / 0 / 3 / 0 / 7 / 0 |
| L10 | 11 | 0 | 49.6% | 0.2 / 0.0 \| 55.2 | 2 / 0 / 7 / 0 / 2 / 0 |

- §1.1(Protect あり)と比べて: 持ち越し(stall)は上位 12 で L9 4 / L10 5 → **L4 2 / L8 2 だけ**。段の簡約率は L8〜L10 の 76.6〜93.7% → **全段 50〜58%**(目標どおり半減)。
  固定率は `border%` が L1〜L5 で 8〜9.5%(§1.1 と同じ水準)、L8 以降ほぼ 0。`seam%`(固定ではない)は深い段ほど高い(L8 52%)= 継ぎ目の位置が根まで残る方向。
- **D2'(disc)が段の誤差を決めたグループは L1〜L5 で約半分(731/1462 … 54/104)**。§8 の「不連続の項が段の誤差を支配するか」= 支配する(半分)。
  `edge`(辺の上限)はごく少数、`prune` は上位 12 で **0**(Permissive で継ぎ目を固定しないと自由な部品は縮約で消える = §5.3 の 8 と同じ理由)、`sloppy` の採用は
  L2 4 / L3 2 グループだけで段の誤差は決めていない。stepErr の avg は L1 0.017 → L5 0.30 → L8 1.05(メッシュの単位 = m)。
  見た目(差分画素)への影響と、優先度に不連続の費用を入れる手(§7)の要否は §6 の計測で見る。

**未実施**: §6 の 3〜7(t_sweep・差分画素・c01 の A/B・RenderChecks・全テスト)。1〜2(再 cook・cook 診断)は §9.1。

**Codex 実装レビュー(トピック `meshlet-boundary-pricing-stage1-impl`、2026-10-12)の結果**:

| 巡 | 指摘 | 判定 | 対応 |
|---|---|---|---|
| 1 | [中] D2' の種類の分離・成分の対応・消失・跳び・3 枚以上の共有・走査順は、色の島 1 つの T1 では検証できない | 採用 | §5.2 に T1c / T1d(公開関数の単体テスト。期待値は手計算)を追加 |
| 1 | [中] sloppy の DAG 内の採用経路(`BuildMeshlets.cpp` :1446-1459 = 呼ぶ・採用する・採用結果から D2' を測る)が、単体テストへの置換で検証されなくなった | 保留(ユーザー判断) | 決定的に採用が起きる fixture は 2 案とも作れていない(§5.3 の 9)。今の守りは恒等式(`groupsSloppyAdopted > 0 ⇔ finalTriangles < prunedTriangles`)と実アセットの診断(上位 12 で L2 4 / L3 2 グループが採用)だけ。§8 に記録 |
| 1 | [軽微] 契約文書(`MeshletRevision.md` / `VertexColorUv1.md` / `MeshletCookQuality.md`)が旧仕様のまま | 不採用(対象外) | §3 の文は別担当が並行で書き換え中(本レビューでは触らない) |
| 1 | (自分で発見)`DagKeepsSplitMaterialBorderWatertight` の説明文「持ち越しと複製ロックを外すと落ちる」が §5.3 の 13(どちらも落ちない)と矛盾 | 採用 | 説明文を実測に合わせた(検出は `DagKeepsBorderWithStalledRootsWatertight` が持つ) |
| 2 | 再判定: 指摘 1 = 解決(T1c / T1d の期待値を入力から独立に検算し一致)。指摘 2 = 未解決だが保留の記録は妥当(候補 = 実グループの抽出 fixture。§8)。指摘 3 = 反論に同意。新しい指摘なし = 収束(2 巡で終了) | — | — |

## 6. 計測の手順

前提: 他の GPU アプリを閉じる(`meshlet-revision-traps`)。cook 先のドライブの空きを先に見る(満杯だと cook が code 4・テストが無言で落ちる)。
meshoptimizer の版を 1.3 に固定(D15)。cook は Profile の cook ツール(`MeshCookHost_Win64.vcxproj /p:Configuration=Profile`)で、窓なしの
`dotnet zen.dll cook <レベル> --runtime --closure`(`zen.exe` は起動で固まる。`cli-cook-closure-freshness`)。
計測スクリプト(`t_sweep.py` / `img_diff_align.py` / `c01_ab.py` / `ab_summary.py` / `zen_perf.py` / `hier_measure.py` / `daglevel_tables.py`)は今はリポジトリ外の
作業フォルダ(未管理。所在はメモリ `meshlet-hierarchy-cull-result`)にある。段階 1 の A/B の前に `Engine/Tools/MeshletBench/`(案)へ取り込み、リポジトリ相対で
動かす(`AGENTS.md` §7 = 環境由来の固定パスを手順に書かない。取り込み先はユーザー判断 = §8)。

1. **cook 出力を 2 組持つ**: 再 cook の前に `Samples/<Project>/Intermediate/Cooked` を退避(A = 旧)、再 cook(B = 新)。A/B はフォルダの差し替えで切り替え、実行時ログの
   `予約 capacity=` で**どの cook が使われたか**を毎回確かめる(`meshlet-dag-floor` の罠)。
2. **cook 診断**(Debug の `Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_DagLevelStatistics*`。上位 12 は約 60 秒、
   全体は約 4 分): 段ごとの stall(`groupsCarriedNoProgress` / 持ち越しクラスタ %)、固定率(`border%`)、`seam% / material%`、`stepErr` の内訳(段階 2 では
   `disc`。`groupsMaterialVanished` は発生件数)、`clustersPartial`(断片化)、根の数。表は `daglevel_tables.py` で写す。`DISABLED_CookedMeshStatistics`(根・tiny・根プール)と
   `DISABLED_SubmeshBoundaryShareOfRoots` も。後者は段階 2 でも **0 にはならない**(根が LOD0 のサブメッシュ共有位置を参照するかを数えるだけで Lock は見ない
   `MeshletCookedAssetAuditTest.cpp` :520-561。グループ境界の Lock・属性の費用・開いた縁で同じ位置が根に残るのは正しい)= 下がる方向の参考値。固定の除去は
   `positions lock` の内訳(`border%` だけになる)で直接見る。
3. **t_sweep 交互**(`t_sweep.py`、CVar `r.VisBuffer.LodPixelError` 0.5 / 1 / 2 / 4、A と B を交互): 主ビューのクラスタ / 三角形、`stats.Meshlet` の根の内訳、GPU 時間。
4. **参照との差分画素**: 参照 = 同じ cook の T = 0.125(`r.VisBuffer.ClusterLod` は 1 のまま。LOD0 固定ではない)。`img_diff_align.py`(整数ピクセルの位置合わせ、
   水面 y ≥ 560 を除く、>8 / >32 の画素数)。床 = 同じ cook を 2 回撮った差(3〜5k)。TAA の決定性のため地形レベルは `r.AA 0`。
   **参照の同等性を先に確かめる**: A(T = 0.125)と B(T = 0.125)の差が床の範囲であること。cook ごとに参照が変わるので、B の T = 0.125 でも境界が動いていれば
   B(T = 1)と B(T = 0.125)が同じように劣化して差分が床に収まりうる(Codex 1 巡目の指摘)。床を超えるなら**共通参照 = A(T = 0.125)** に対する B(T = 1)の差を
   採否の画質条件にする(A(T = 1)の同じ差と比べる)。性能比較に使う T は、画質条件を満たした組として記録する。
5. **c01 の交互 A/B(採否の本体)**: `c01_ab.py` + `ab_summary.py`(ABBA 4 往復、`[GpuFrame]` の区間中央値。`AsyncComputeBenchmark` の 96 サンプル中央値は使わない)。
   旧 cook(A)と新 cook(B)で GPU 壁時計の中央値と範囲。`zen_perf.py` でパスごとの内訳(cull / VisBuffer / 影)。階層カリングは既定(`r.Meshlet.HierarchyCull`)のままと
   0 の両方(`hier_measure.py`)。
6. **RenderChecks**: `.\Verify.ps1 -SkipTests -RenderChecks`(`gpu-validation` を含む)。`mesh-streaming`(レガシー = 代用形状 vs メッシュレット)は段階 2 で小さい材質の消失が
   差として出うる(D8''・§8)。Golden が変わるなら差分画像を添えてユーザー承認。しきい値は緩めない。
7. 全テスト: `.\Verify.ps1`(`MeshletCookTest` / `FoliageMeshletTest` / `MeshVertexAttributes` / `MeshStreamingLayoutTest` / `MeshletCookedAssetAudit` / GPU テスト)。

順序: 段階 1 → 1〜7 → E5'(`kSimplifyErrorClamped` だけ true、D5)→ 段階 2a(局所配列、材質チャネルなし。期待 = 中立)→ 2〜5 → 段階 2b(全体 DAG + one-hot、
`materialAttributeWeight` 0.25 / 0.5 / 1.0。効くのは内側へ潰す横断だけ = D7)→ 1〜7。各段で効かない・悪化するものは戻して理由を書く。

## 7. 見込み(推定)とやらないこと

- 段階 1: E7 の実測(c01 T=1: 三角形 −9%・根 −40%・カリング −0.24 ms・差分 +5.6k 画素 = 床 3.2k)がそのまま出る見込み。ただし E7 の条件(Protect だけを外したのか、
  `permanentCanonical` / 診断も変えたのか)は未確認(§8)で、E7 後に入った尺度不変の重み・階層カリング v4・TAA の変更で数字は動く。深い段の固定の 5〜9 割が消えるので
  stall(L8 以降 37〜85%)は大きく下がるはず。GPU 壁時計は根(c01 主ビューの 1〜2%)とカリングの分だけ下がる方向(大きくはない)。
- 段階 2: 上限 = plain の根の 29%(境界に触れる根)と、深い段の固定の 1〜3 割。根 −10〜30%(推定)。主ビューの三角形は中立〜数 %。小さいサブメッシュの端数(§10 の
  Spatial で +12% の出どころ)が粗い段で隣に吸収されて減る = Spatial の採否を測り直す価値が出る。副作用 = 断片化(`clustersPartial` の増)と cook 時間(局所配列で
  下がる側と、one-hot のチャネル増で上がる側。未計測)。
- やらないこと: 段階 3(多マテリアルクラスタ。付録 A)、UE の LOD0 強制撮影、Golden の自動更新、Protect の段数制限や飛びの大きさによる条件付き保護(D1)、
  集合体と QEM opt-in の段階 2 適用(D9 / D7)、頂点を足す設計(D7)、不連続線のずれを**優先度**に入れる手(境界へ向かって勾配を持つ補助属性・QEM の縁の拘束。
  D2' の計測で不連続の項が段の誤差を支配すると分かってから)、`meshopt_simplifyWithUpdate`(P6)との同時実施(Protect なしで別チャートの wedge を吸収した頂点は
  属性二次形式に 2 チャートの場が混ざり、WithUpdate の最終解がその平均になる = UV が流れる。P6 は段階 1 の後に「横断した wedge の属性は再解しない」対策込みで別設計)。

## 8. 未確認(設計で決められなかったもの)

- Zen の `meshoptimizer.lib`(ZenThirdparty v0.3.0 のプリビルド)が upstream v1.3 の `simplifier.cpp` と同一ビルドか。D2(属性誤差が返り値に入る・Complex は全 wedge が同じ目標へ
  動く = 位置は割れない)の前提。T1 と外周一致テストで実機確認する。→ **2026-10-12 実機確認**: 属性の飛びは返り値に入る(T1b: 重み 0.5 で 1.22 vs 属性なし 3.16e-4)、外周一致は
  全テストで通る。ただし平らな板でも `result_error` が 3.16e-4(= √1e-7)を下回らない下限がある(出どころは未確認 = 同一ビルドかの判定材料にはならない)。
- (2026-10-12 追加)D2' が段の誤差を決める割合 = 上位 12 の L1〜L5 で約半分(§5.3 の表)。優先度に不連続の費用を入れる手(§7)の要否は §6 の差分画素で決める。
- (2026-10-12 追加)`PruneFreeComponents` は Permissive で継ぎ目を固定しないと自由な部品が縮約で消えるため、上位 12 の全段で段の誤差を決めていない(prune 0)。
  部品の削除が効くのは「縁に沿う縮約が裏返りで拒まれる開いた部品」(§5.3 の 8 の帯)のような形だけ。実アセットでの出番は §6 で見る。
- `ZenDeps.json` が指すリモートの zip の meshoptimizer の版(ローカルの同名 zip は 1.2)。1.3 を配布に乗せる手順(ZenThirdparty のコミットと zip の更新)は本作業の前提として
  別に決める。cook のスタンプ(`.cookmanifest` の `-stamp` / `-opt`)に meshoptimizer の版が入っているかも未確認。
- A4 の「Protect を外すと落ちる」(`MeshletRevision.md` :237)がどのテストのどのアサートだったか。コミット 10053e98 にも記録が無い。コードからは外周一致ではなく
  前提アサート群(根 > 4・prunedGroups > 0・rootsWith < rootsWithout・protectedSeam > 0)と推測。段階 1 の最初に、現状のまま Protect だけ外して RendererTests を回し、
  落ちるものを確定させる。
- E7(`kProtectUvSeams`)の実装と計測条件(どこまで変えたか)。
- 段階 1 の「止まる領域」の作り方(§5.1 の `DagKeepsBorderWithStalledRootsWatertight` = Lock 注入、`PrunedComponentError…` = 細長い四面体、`SloppyFallbackReduces…` = 高周波の起伏)。
  四面体が辺縮約で拒まれるか(裏返り判定)・高周波の起伏で辺縮約が止まり格子併合が通るかは推定。決定的に作れなければ §5.1 の代案(公開関数の単体テスト)。
  → 2026-10-12 実装: 四面体は駄目(帯 + 面の固定に変更)、高周波の起伏は 2 案とも駄目(単体テストに置換)。§5.3 の 8 / 9。
- (2026-10-12 追加。Codex 実装レビュー 1 巡目)sloppy の **DAG 内の採用経路**(`BuildDagLevel` で呼ぶ → `sloppy.size() < simplified.size()` で採用 → 採用結果から
  D2' を測る)を決定的に通す合成 fixture が無い(通常の簡約が裏返りで止まり、かつ格子併合の結果が外周一致・辺多様体になる形が見つかっていない)。
  今の守り = 恒等式(`DagLevelDiagnosticsMatchCookOutput` の `groupsSloppyAdopted > 0 ⇔ finalTriangles < prunedTriangles`)と実アセットの診断
  (§5.3 の表: 上位 12 で L2 4 / L3 2 グループが採用。段の誤差は決めていない)。**ユーザー判断**: fixture を探し続けるか、診断での確認で足りるとするか。
  Codex 2 巡目の候補 = 実アセットで採用された実グループ(members の三角形)を抽出・縮小して固定 fixture にする(合成形状の具体案は無し)。
- D3D12 で有効な index バッファ + IndexCount 0 の BLAS ジオメトリ(`DeviceD3D12.cpp` :3216、`RayTracingScene.cpp` :242-262 は 0 件でも push)が許されるか。
  今の cooked で空の代用範囲が出た例も未確認。T9 で確定させ、拒まれるなら `RayTracingScene` が空のジオメトリを省く(描画契約は変わらない。段階 2 の実装に含める)か、
  cook 側で「三角形を持つサブメッシュは代用形状に最低 1 クラスタ残す」保証を足すか(後者は消失の設計 D8'' と衝突するので前者を優先)。
- ページ化メッシュの代用形状から小さい材質が消えると、RT の反射 / GI・レガシー描画(半透明・WPO・選択マスク・ワイヤフレーム)・Masked で影 PSO の無いスロットの
  CPU 影 packet からその材質が消える(`MeshStreaming.md` §8)。RenderCheck `mesh-streaming` で差として出るか・許容できるかはユーザー判断。
- グループに現れる材質数 k の分布(上限 10 に対する余裕。D7)と、同一 `materialSlot` の別サブメッシュが Venice に何個あるか。
- 局所配列(段階 2a)で単一材質のメッシュの結果がどれだけ変わるか(upstream の分類の差)。中立でなければ原因を見る。
- 木の深さ上限 14 に対する Venice の最深段の余裕(断片化で 1 増えうる)。
- 継ぎ目の値段の絶対水準: 5 cm の三角形で UV 1.0 の飛び ≈ 1.3 cm のずれ相当(重み 0.25 × 尺度係数)。アトラスの端のような大きな飛びで十分かは E7 の 1 点の実測だけ。
  §6 の差分画素で見る。
- D2' の不連続線のずれが段の誤差をどれだけ支配するか(`stepErrorFromDiscontinuity` の割合)と、その cook 時間(グループごとの辺集合の二方向距離)。支配するなら
  優先度に入れる手(§7)を設計する。
- D2' の近似の実アセットでの影響(Codex 3 巡目まで): (a) 長い線の遠い端だけが消えた場合の過大(保守的)、(b) T 字(長辺の途中に別の頂点が接する)を辺を分割せずに
  扱う近似、(c) QEM opt-in で対応が取れず過大側に外れること、(d) 大きな平行移動(対応あり = 頭打ちなし)が実際に起きる頻度。§6 の差分画素と診断で見る。
  **ユーザー判断**: 優先度に不連続線の費用を入れないまま(D2' で段の誤差だけ守る)段階 1・2 を進めてよいか。
- A(T = 0.125)と B(T = 0.125)の参照の同等性(§6 の 4)。満たさなければ共通参照で判定する。
- 計測スクリプトの取り込み先(`Engine/Tools/MeshletBench/` 案。§6 前提)。ユーザー判断。

## 9. 段階 1 の結果(2026-10-12)

### 9.1 cook 診断(§6 の 1〜2。再 cook と段ごとの表)

条件: 2026-10-12 21:48〜22:10、作業ツリー = `3a3d78de` + 未コミットの段階 1 実装(§5.3)。cook は Profile の cook ツール(`Engine/binaries/tools/profile/Zen-MeshCookHost.dll`、21:48 ビルド)で `dotnet zen.dll --project Samples/Sandbox/Sandbox.znproj --cook-tools-config profile cook <レベル> --runtime --closure`(cook 中のプロセスがロードした DLL のパスが `tools/profile/` であることを `Process.Modules` で確認)。再 cook = Venice の closure(**584 cooked / 751 up to date、15 秒**)と、RenderCheck が使う 26 レベル(`PL_Sponza` 377 cooked、`PL_DistantShadows` 0、`GltfFeatureTests` の 24 レベル 計 238。合計 44 秒。RenderCheck 自体は cook しない = `Invoke-RenderCheck.ps1` は Zen-Entry を直接起動するだけなので、先に cook しないと旧 cook で撮る)。
A(旧)= `Samples/Sandbox/Intermediate/Cooked_A_stage1`(再 cook 前の `Cooked` の丸ごとコピー。113,246 ファイル / 32,315,341,945 B。robocopy で件数・バイト一致を確認)、B(新)= `Cooked`(114,219 ファイル。**Venice + RenderCheck の closure の 1,227 件だけが B で、他のレベルのメッシュは A のまま**)。どの cook が使われたかの印 = 実行時ログの `[MeshletCull] 予約 capacity=`(c01、Profile の Zen-Entry を `zen_perf.py --direct --no-cook` で起動): **A 6,667,952 / B 5,332,273**(−20%)。
段ごとの表 = Debug の `Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletCookedAssetAudit.DISABLED_DagLevelStatistics*`(cooked の LOD0 を同じ入力としてテスト exe が cook し直す = cooked の A/B に依らない)。「前」= `MeshletCookQuality.md` §12.5 と同じログ(2026-10-12 18:40 / 18:45、段階 1 前のコード)、「後」= 本計測(21:58 / 22:06)。cook の既定 = Greedy の分割だけを写す(Spatial は生ログにある)。前の `seam%` は `protectedSeam`(固定)、後の `seam%` は `seamPositions`(固定ではない)で同じ定義ではない(D13-1)。全体の母集団は前 2,470 / 後 2,471(B の cooked で 1 件がページ化 → 非ページ化へ移った = LOD0 +19 クラスタ。推定: クラスタ数がページ化のしきい値を下回った。どのメッシュかは未特定)。
生ログ = 計測セッションのスクラッチ(リポジトリ外)`stage1_daglevel_largest.txt` / `stage1_daglevel_all.txt` / `stage1_CookedMeshStatistics_{A,B}.txt` / `stage1_SubmeshBoundaryShareOfRoots_{A,B}.txt`、表は同所の `stage1_tables.py` で写した(% は印字の丸めのまま)。「stall」= `groupsCarriedNoProgress`(括弧 = その段で持ち越したクラスタ ÷ 入力クラスタ %)、`r/child` / `r/extent` = 「≥2 の割合(平均)」、stepErr avg の単位は m((d) では単位の大きいメッシュが支配するので前後でしか比べない)。

#### (a) 上位 12 メッシュ(7 形状)の合計(従来 = Greedy の分割。cook の既定)

| 項目 | 段階 1 の前(継ぎ目 Protect = 固定) | 段階 1 の後(継ぎ目 = 値段づけ + D2') |
|---|---|---|
| クラスタ合計(LOD0 / 根) | 24,671(11,597 / 73) | 24,291(11,597 / 62)= **-1.5%**(根 **-15%**) |
| 三角形合計(根の分) | 2,833,014(6,463) | 2,821,981(5,808)= -0.4%(根 **-10%**) |
| 段数(発行があった最深の段) | 10 | 11 |
| 葉の停止理由・全段(三角形律速 / 頂点律速 / 端数) | 79.8 / 11.3 / 8.9% | 82.3 / 8.7 / 8.9% |
| 同 LOD0 だけ(tri/cl) | 90.3 / 9.5 / 0.2%(121.9) | 90.3 / 9.5 / 0.2%(121.9) |
| 持ち越し(stall グループ / small / empty / 単独。持ち越したクラスタの延べ数) | stall 25 / 0 / 0 / 0(cl 152) | stall 4 / 0 / 0 / 0(cl 34) |
| D2'(disc)が段の誤差を決めたグループ / 親を作れたグループ | —(項が無い)/ 3,111 | 1,601 / 3,091 = 51.8% |
| sloppy 採用 / 部品削除のグループ | 14 / 72 | 6 / 0 |
| テストの所要(gtest 合計) | 68 秒 | 78 秒 |

#### (b) 上位 12 の段ごと(各欄「前 / 後」)

| 段 | groups 前 / 後 | stall grp(持ち越し cl %)前 / 後 | simp/in % 前 / 後 | lock submesh / border % 前 → 後 | seam % 前(固定)/ 後(固定ではない) | stepErr 前 simp / sloppy / edge / prune / other % | stepErr 後 simp / sloppy / edge / prune / **disc** / other % | stepErr avg(m)前 / 後 | 発行 cl(partial %)前 / 後 | r/child ≥2 %(avg)前 / 後 | r/extent ≥2 %(avg)前 / 後 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| L0 | — | — | — | — | — | — | — | — | 11,597(0.2) / 11,597(0.2) | — | — |
| L1 | 1,462 / 1,462 | 0 / 0 | 50.0 / 50.0 | 0.5 / 8.0 → 0.5 / 8.0 | 5.1 / 7.6 | 99.7 / 0.0 / 0.3 / 0.0 / 0.0 | 49.9 / 0.0 / 0.1 / 0.0 / **50.0** / 0.0 | 0.013 / 0.0171 | 6,212(12.8) / 6,186(12.9) | 23.2(1.73) / 23.2(1.73) | 0.0(0.962) / 0.0(0.962) |
| L2 | 771 / 773 | 0 / 0 | 50.0 / 50.0 | 1.0 / 9.5 → 1.0 / 9.4 | 9.1 / 11.5 | 99.2 / 0.0 / 0.8 / 0.0 / 0.0 | 46.7 / 0.0 / 0.3 / 0.0 / **53.0** / 0.0 | 0.0246 / 0.0353 | 3,239(18.3) / 3,207(18.8) | 2.3(1.37) / 2.7(1.39) | 9.7(1.47) / 8.7(1.45) |
| L3 | 414 / 411 | 0 / 0 | 50.4 / 50.1 | 2.0 / 9.8 → 2.0 / 9.5 | 14.0 / 16.0 | 96.4 / 0.0 / 2.7 / 1.0 / 0.0 | 41.4 / 0.0 / 1.0 / 0.0 / **57.7** / 0.0 | 0.0733 / 0.0765 | 1,709(20.1) / 1,644(20.3) | 0.0(1.18) / 0.0(1.2) | 21.5(1.87) / 21.9(1.85) |
| L4 | 211 / 208 | 2(0.9) / 2(1.0) | 53.2 / 50.4 | 3.7 / 9.7 → 3.7 / 9.1 | 20.6 / 21.8 | 90.9 / 0.0 / 4.8 / 4.3 / 0.0 | 41.7 / 0.0 / 0.5 / 0.0 / **57.8** / 0.0 | 0.158 / 0.124 | 908(20.5) / 823(22.1) | 0.0(1.17) / 0.0(1.15) | 27.8(1.82) / 27.7(1.98) |
| L5 | 114 / 104 | 6(4.6) / 0 | 55.8 / 49.8 | 3.5 / 8.6 → 3.7 / 7.3 | 29.0 / 26.5 | 87.0 / 0.0 / 7.4 / 5.6 / 0.0 | 45.2 / 0.0 / 2.9 / 0.0 / **51.9** / 0.0 | 0.233 / 0.301 | 449(22.0) / 425(23.8) | 0.0(1.11) / 1.9(1.12) | 21.3(1.78) / 26.9(1.88) |
| L6 | 64 / 55 | 4(4.9) / 0 | 59.4 / 49.7 | 6.6 / 7.4 → 7.1 / 6.5 | 37.3 / 33.1 | 68.3 / 0.0 / 25.0 / 6.7 / 0.0 | 47.3 / 0.0 / 10.9 / 0.0 / **41.8** / 0.0 | 0.45 / 0.686 | 262(20.6) / 206(24.3) | 3.3(1.12) / 0.0(1.04) | 23.3(1.84) / 12.7(1.76) |
| L7 | 39 / 33 | 4(8.4) / 0 | 68.0 / 53.1 | 11.5 / 6.2 → 13.2 / 3.3 | 45.8 / 42.9 | 34.3 / 0.0 / 54.3 / 11.4 / 0.0 | 60.6 / 0.0 / 6.1 / 0.0 / **33.3** / 0.0 | 0.888 / 0.767 | 146(22.6) / 113(26.5) | 0.0(1.01) / 0.0(1.04) | 8.6(1.5) / 12.1(1.46) |
| L8 | 28 / 22 | 0 / 2(15.9) | 76.6 / 57.7 | 19.3 / 2.7 → 22.8 / 0.3 | 52.1 / 52.3 | 28.6 / 7.1 / 46.4 / 17.9 / 0.0 | 55.0 / 0.0 / 10.0 / 0.0 / **35.0** / 0.0 | 0.852 / 1.05 | 102(25.5) / 50(34.0) | 0.0(1.1) / 0.0(1.04) | 21.4(1.62) / 5.0(1.3) |
| L9 | 19 / 15 | 4(28.6) / 0 | 87.0 / 49.6 | 31.9 / 1.0 → 0.1 / 0.0 | 53.8 / 45.9 | 33.3 / 0.0 / 33.3 / 33.3 / 0.0 | 33.3 / 0.0 / 20.0 / 0.0 / **46.7** / 0.0 | 1.5 / 1.77 | 38(39.5) / 27(48.1) | 0.0(1) / 0.0(1) | 0.0(1.27) / 0.0(1.21) |
| L10 | 14 / 11 | 5(36.7) / 0 | 93.7 / 49.6 | 0.1 / 0.0 → 0.2 / 0.0 | 94.0 / 55.2 | 22.2 / 0.0 / 22.2 / 55.6 / 0.0 | 18.2 / 0.0 / 63.6 / 0.0 / **18.2** / 0.0 | 0.944 / 1.54 | 9(100.0) / 12(91.7) | 0.0(1) / 0.0(1) | 0.0(1.22) / 0.0(1.25) |
| L11 | — / 1 | — / 0 | — / 50.0 | — → 0.0 / 0.0 | — / 13.4 | — | 0.0 / 0.0 / 100.0 / 0.0 / **0.0** / 0.0 | — / 1.6 | — / 1(100.0) | — / 0.0(1) | — / 0.0(1.16) |

#### (c) 全 2,470(前)/ 2,471(後)メッシュ(非ページ化)の合計(Greedy。母集団の差は上の条件)

| 項目 | 段階 1 の前(継ぎ目 Protect = 固定) | 段階 1 の後(継ぎ目 = 値段づけ + D2') |
|---|---|---|
| クラスタ合計(LOD0 / 根) | 186,493(86,800 / 4729) | 182,608(86,819 / 3483)= **-2.1%**(根 **-26%**) |
| 三角形合計(根の分) | 20,052,908(306,649) | 19,916,049(232,514)= -0.7%(根 **-24%**) |
| 段数(発行があった最深の段) | 11 | 11 |
| 葉の停止理由・全段(三角形律速 / 頂点律速 / 端数) | 69.2 / 18.4 / 12.4% | 71.7 / 15.6 / 12.6% |
| 同 LOD0 だけ(tri/cl) | 83.7 / 12.9 / 3.4%(116.0) | 83.7 / 12.9 / 3.4%(116.0) |
| 持ち越し(stall グループ / small / empty / 単独。持ち越したクラスタの延べ数) | stall 947 / 0 / 0 / 0(cl 6,017) | stall 155 / 0 / 0 / 0(cl 468) |
| D2'(disc)が段の誤差を決めたグループ / 親を作れたグループ | —(項が無い)/ 25,914 | 11,002 / 25,884 = 42.5% |
| sloppy 採用 / 部品削除のグループ | 515 / 1400 | 153 / 30 |
| テストの所要(gtest 合計) | 262 秒 | 375 秒 |

#### (d) 全 2,470 / 2,471 の段ごと(欄は (b) と同じ)

| 段 | groups 前 / 後 | stall grp(持ち越し cl %)前 / 後 | simp/in % 前 / 後 | lock submesh / border % 前 → 後 | seam % 前(固定)/ 後(固定ではない) | stepErr 前 simp / sloppy / edge / prune / other % | stepErr 後 simp / sloppy / edge / prune / **disc** / other % | stepErr avg(m)前 / 後 | 発行 cl(partial %)前 / 後 | r/child ≥2 %(avg)前 / 後 | r/extent ≥2 %(avg)前 / 後 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| L0 | — | — | — | — | — | — | — | — | 86,800(3.4) / 86,819(3.4) | — | — |
| L1 | 11,561 / 11,564 | 8(0.1) / 0 | 50.4 / 50.0 | 1.1 / 6.7 → 1.1 / 6.7 | 10.0 / 13.2 | 93.7 / 0.1 / 4.6 / 1.5 / 0.0 | 52.7 / 0.0 / 4.3 / 0.0 / **42.9** / 0.0 | 5.1 / 5.16 | 47,012(16.4) / 46,661(16.4) | 16.3(1.58) / 16.3(1.58) | 0.0(0.991) / 0.0(0.991) |
| L2 | 6,471 / 6,477 | 65(0.7) / 23(0.1) | 51.1 / 50.0 | 1.9 / 7.2 → 2.0 / 7.0 | 13.8 / 16.8 | 91.1 / 0.7 / 6.6 / 1.7 / 0.0 | 50.9 / 0.0 / 6.7 / 0.0 / **42.4** / 0.0 | 7.49 / 7.96 | 24,972(21.3) / 24,397(22.0) | 1.0(1.22) / 1.0(1.23) | 7.7(1.42) / 7.0(1.41) |
| L3 | 3,610 / 3,564 | 113(2.3) / 19(0.3) | 52.4 / 50.0 | 3.2 / 7.0 → 3.2 / 6.6 | 18.7 / 20.9 | 88.2 / 0.9 / 8.9 / 2.0 / 0.0 | 50.8 / 0.0 / 8.0 / 0.0 / **41.1** / 0.0 | 6.5 / 7.84 | 13,236(23.3) / 12,525(24.8) | 0.1(1.11) / 0.0(1.11) | 13.1(1.57) / 12.4(1.56) |
| L4 | 2,078 / 1,976 | 117(5.7) / 11(0.3) | 55.3 / 50.2 | 4.9 / 6.1 → 5.1 / 5.2 | 25.4 / 26.2 | 80.4 / 0.7 / 15.3 / 3.6 / 0.0 | 46.9 / 0.0 / 10.4 / 0.0 / **42.7** / 0.0 | 6.01 / 7.67 | 7,020(25.1) / 6,316(27.9) | 0.1(1.06) / 0.0(1.06) | 14.1(1.61) / 12.3(1.53) |
| L5 | 1,283 / 1,130 | 144(12.0) / 21(1.1) | 60.9 / 51.2 | 7.8 / 4.9 → 8.2 / 3.2 | 32.4 / 32.2 | 72.0 / 2.1 / 19.1 / 6.8 / 0.0 | 40.1 / 0.2 / 14.6 / 0.0 / **45.1** / 0.0 | 4.52 / 6.54 | 3,677(29.2) / 3,211(32.8) | 0.0(1.03) / 0.2(1.03) | 11.5(1.58) / 9.0(1.44) |
| L6 | 845 / 687 | 157(22.6) / 32(2.9) | 69.7 / 53.0 | 11.0 / 5.0 → 12.8 / 1.9 | 40.4 / 38.1 | 55.5 / 3.1 / 20.5 / 20.9 / 0.0 | 40.8 / 0.6 / 14.8 / 0.0 / **43.8** / 0.0 | 0.471 / 0.596 | 1,934(33.7) / 1,579(39.8) | 0.3(1.02) / 0.0(1.01) | 7.6(1.51) / 2.6(1.36) |
| L7 | 463 / 375 | 101(30.1) / 30(6.8) | 78.0 / 56.4 | 10.2 / 5.5 → 16.3 / 0.5 | 48.3 / 42.3 | 48.6 / 2.5 / 32.6 / 16.3 / 0.0 | 39.1 / 0.0 / 18.3 / 2.3 / **40.3** / 0.0 | 0.585 / 0.653 | 937(38.1) / 697(47.3) | 0.0(1.01) / 0.0(1.01) | 5.8(1.69) / 1.2(1.33) |
| L8 | 247 / 164 | 71(37.2) / 15(9.9) | 88.2 / 58.2 | 9.0 / 6.9 → 16.3 / 0.1 | 59.2 / 46.8 | 27.8 / 4.5 / 36.9 / 30.7 / 0.0 | 31.5 / 0.0 / 34.9 / 2.7 / **30.9** / 0.0 | 0.806 / 0.836 | 530(32.1) / 270(51.1) | 0.0(1.02) / 0.0(1.01) | 13.6(1.95) / 0.7(1.35) |
| L9 | 158 / 72 | 74(59.0) / 4(4.0) | 95.2 / 54.8 | 8.5 / 10.2 → 5.7 / 0.0 | 65.8 / 41.7 | 31.0 / 7.1 / 25.0 / 36.9 / 0.0 | 23.5 / 0.0 / 30.9 / 5.9 / **39.7** / 0.0 | 0.914 / 1.27 | 224(33.9) / 102(64.7) | 0.0(1) / 0.0(1) | 16.7(2.96) / 0.0(1.32) |
| L10 | 99 / 29 | 58(70.3) / 0 | 98.5 / 55.8 | 0.0 / 13.8 → 0.0 / 0.0 | 76.9 / 33.0 | 39.0 / 0.0 / 9.8 / 51.2 / 0.0 | 34.5 / 0.0 / 24.1 / 13.8 / **27.6** / 0.0 | 0.497 / 0.733 | 122(31.1) / 30(96.7) | 0.0(1) / 0.0(1) | 22.0(3.28) / 0.0(1.32) |
| L11 | 46 / 1 | 39(85.1) / 0 | 100.0 / 50.0 | 0.0 / 18.9 → 0.0 / 0.0 | 80.7 / 13.4 | 14.3 / 57.1 / 0.0 / 28.6 / 0.0 | 0.0 / 0.0 / 100.0 / 0.0 / **0.0** / 0.0 | 0.0264 / 1.6 | 29(24.1) / 1(100.0) | 0.0(1) / 0.0(1) | 85.7(5.69) / 0.0(1.16) |

#### (e) cooked フォルダの統計(`DISABLED_CookedMeshStatistics` / `DISABLED_SubmeshBoundaryShareOfRoots`。`Cooked` を A/B で差し替えて取得。現行 schema 版の全 cooked = 3,007 メッシュを数えるので、**B は 1,227 件だけ再 cook した混在状態**)

| 項目 | A(旧) | B(新。Venice + RenderCheck の closure だけ再 cook) |
|---|---|---|
| meshes(paged / 木あり) | 3,007(537 / 2,309) | 3,007(536 / 2,309) |
| clusters(LOD0 / 根 / tiny<16) | 296,513(136,355 / 6,419 / 5,540) | 292,043(136,355 / 5,068 / 5,352)= −1.5%(根 **−21%**) |
| triangles(LOD0 / 根) | 31,722,522(15,866,476 / 428,443) | 31,481,046(15,866,476 / 337,836)= −0.8%(根 **−21%**) |
| hierarchyBytes(paged)/ pagedRootBytes | 3,856,184(1,391,860)/ 41,745,936 | 3,822,176(1,367,428)/ 40,109,568 |
| サブメッシュ単一(LOD0 tris / 根 tris) | 1,888(4,411,656 / 163,147) | 1,889(4,413,988 / 138,932) |
| サブメッシュ複数(LOD0 tris / 根 cl / 根 tris) | 582(5,660,314 / 2,047 / 147,944) | 582(5,660,314 / 1,786 / 129,925) |
| 複数の根のうちサブメッシュ境界の位置に触れる(cl / tris。根 tris に対する %) | 1,200 / 83,281(56.3%) | 1,152 / 82,694(63.6%) |
| 共有位置 / 全位置 | 31,599 / 5,509,372 | 31,599 / 5,510,844 |

#### 読み方(§6 の 2 で見るもの。推定は推定と書く)
- **持ち越し(stall)**: 上位 12 で 25 → **4** グループ(L4 2・L8 2。持ち越しクラスタ 152 → 34)、全体で 947 → **155**(L8 以降 71 / 74 / 58 / 39 → 15 / 4 / 0 / 0。持ち越しクラスタ延べ 6,017 → 468)。深い段の持ち越し % は全体で L8 37.2 → 9.9%、L9 59.0 → 4.0%、L10〜L11 70〜85% → 0。
- **簡約率(simp/in)**: 全段 50〜58%(目標 50%。上位 12 は L8 57.7%、全体は L8 58.2% が最大)。前は L5 以降 56〜100%。
- **固定の内訳(positions lock)**: `border%`(グループ境界)は前後で同じ水準(L1〜L4 6〜10%、深い段ほど低く L8 以降 0〜0.3%)。`submesh%`(サブメッシュ境界)は上位 12 の L7〜L8 で 13〜23%、全体の L6〜L8 で 13〜16%(前 9〜11%)= 継ぎ目の固定が消えた分、**残る固定の主役はサブメッシュ境界**(段階 2 の対象)。上位 12 の L9〜L10 と全体の L9 以降は 0〜6%(そこまで残るサブメッシュ境界が少ない)。`seam%`(固定ではない)は深い段ほど高い(上位 12 L8 52%、全体 L8 47%)が、前(固定。全体 L9〜L11 66〜81%)より L9 以降は下がった(全体 L9 65.8 → 41.7%、L10 76.9 → 33.0%、L11 80.7 → 13.4%)。seam 率が残るのは継ぎ目の位置が根の近くまで残るため(値段づけで動いた位置も、別の複製と属性が違えば継ぎ目として数え続ける = 推定。見た目は §6 の 4 の差分画素で見る)。
- **stepErr の内訳**: **D2'(disc)が段の誤差を決めたグループは上位 12 で 51.8%(1,601 / 3,091。L1〜L5 50〜58%、L6 42%、L7〜L8 33〜35%)、全体で 42.5%(11,002 / 25,884。L1〜L9 40〜45%)** = §8 の「不連続の項が段の誤差を支配するか」は、半分のグループで支配する。`edge`(辺の上限)は全体の L5〜L10 で 15〜35%(前 10〜37%)、`prune` は上位 12 で 0・全体で L7〜L10 に 2〜14%(前 16〜51%)= Permissive で継ぎ目を固定しないと自由な部品は縮約で消える(§5.3 の 8)。`sloppy` の採用は上位 12 で 6 グループ(前 14)、全体で 153(前 515)で、段の誤差を決めたのは全体の L5〜L6 の 0.2〜0.6% だけ。
- **根**: 上位 12 で 73 → 62(−15%)、根の三角形 6,463 → 5,808(−10%)。全体で 4,729 → **3,483(−26%)**、根の三角形 306,649 → **232,514(−24%)**。cooked フォルダ(混在)では根 6,419 → 5,068(−21%)、根の三角形 428,443 → 337,836(−21%)。E7(§1.1。c01 の実行時で根 −40%)より小さいのは母集団の違い(非ページ化だけ・配置の重みなし)= 推定。実行時の値は §6 の 3〜5 で見る。
- **clustersPartial(端数)**: 全段の割合は変わらない(上位 12 8.9 → 8.9%、全体 12.4 → 12.6%)。深い段の端数 % は上がる(全体 L8 32.1 → 51.1%、L9 33.9 → 64.7%)が、発行クラスタが減った段(530 → 270、224 → 102)での割合で、件数は減っている(L8 170 → 138、L9 76 → 66)= 断片化の増加ではない。
- **LOD 球の比**: `r/child ≥2` は L1 で同じ(上位 12 23.2%、全体 16.3% = LOD0 とグループ化は属性を見ない)、L2 以降 ≤3.3%。`r/extent ≥2` は深い段で下がる(全体 L8 13.6 → 0.7%、L9 16.7 → 0.0%、L10 22.0 → 0.0%。平均 1.95 / 2.96 / 3.28 → 1.35 / 1.32 / 1.32)= 持ち越しが消えて球の累積が減った(推定)。
- **cook 時間**: テスト exe(Debug、Greedy + Spatial の 2 変種)で上位 12 が 68 → 78 秒(+15%)、全体が 262 → 375 秒(+43%)= D2'(グループごとの不連続線の二方向距離)の費用(推定。内訳は未計測)。Profile の実 cook は Venice の closure 584 メッシュで 15 秒(段階 1 前の同条件の値が無いので比較不可)。
- 変わらないもの: LOD0(上位 12 のクラスタ 11,597。全体の 86,800 → 86,819 は母集団の 1 件分)、`border%`、L1 の LOD 球の比。段数は上位 12 で 10 → 11(L11 に 1 グループ)。
- (e) は B が混在状態なので、根 −21% は「再 cook した 1,227 件の分」。全件を B にするには残りのレベルの closure も cook する(§6 の 7 の全テストの前に判断)。
- 採否(§0)の条件は実行時の計測(§6 の 3〜6)で決める。本節は「cook 診断の持ち越しと固定率が下がる」の条件を満たしたことだけを示す。

### 9.2 待ち点の再計測(`r.RenderGraph.WaitAtDependency` 1 / 0。cook A)

条件: 2026-10-12 22:16〜22:21、cook A(`Cooked_A_stage1` を `Cooked` に差し替え。8 run すべて `予約 capacity=6667952`)、Profile の Zen-Entry(21:49 ビルド = `VeniceGpuGapPlan.md` §8.1 の第 3 段後の修正を含む)、`c01_ab.py --config wp1= --config wp0="r.RenderGraph.WaitAtDependency 0" --rounds 4`(ABBA、run あたり 700 フレーム、`[GpuFrame]` はウォームアップ 2 区間を捨てた 4 区間 × 4 run = n 16 の中央値、括弧 = min..max)。

| 指標 | wp1(既定 1) | wp0(0) | 差 |
|---|---|---|---|
| GPU 壁時計 `[GpuFrame]`(ms) | 23.071(21.902..23.501) | 23.767(23.417..24.137) | **−0.696** |
| run ごとの中央値 | 21.999 / 23.067 / 23.186 / 23.126 | 24.046 / 23.799 / 23.434 / 23.491 | 最悪の wp1 run(23.186)が最良の wp0 run(23.434)より速い |
| RenderWait(ms) | 3.142(1.188..4.059) | 4.293(1.787..4.766) | −1.15 |
| Render(CPU)(ms) | 19.695(19.118..20.605) | 19.229(18.738..22.109) | +0.47 |
| rg graphics パス和(ms、単発 n 4) | 22.457(21.783..22.886) | 22.534(21.728..23.041) | −0.08 |
| rg 全パス和(ms、単発 n 4) | 23.299(22.625..23.736) | 23.205(22.393..23.719) | +0.09 |
| rg `gpuFrameMs`(ms、単発 n 4) | 22.540(21.862..22.963) | 23.825(22.921..24.347) | −1.29 |
| batch2 の待ち点 | `Passes.DecalPrepare` pos#36(§8.2 と同じ) | pos#0 | |

- **再現した**: 第 3 段後の修正(FrameOrder の待ち・前グラフ待ち)を含むビルドでも wp1 が速い(−0.70 ms。前回 §8.2 は −0.40 ms)。区間の範囲は端で少し重なる(wp1 max 23.501 > wp0 min 23.417)が run の中央値は重ならない。`r.RenderGraph.WaitAtDependency` の既定 1 は維持。
- **絶対値が前回(20.09 / 20.49 ms)より +3 ms 高い**。同じ cook A・同じ CVar で、増えたのは `ShadowCascade1〜3`(単発 wp1 r1 の比較: 3.131 → 4.232、4.462 → 5.439、1.322 → 1.732 = +2.5 ms)と `VisBufferRaster`(+0.2)で、`SsrTrace` / `RayTracingSceneBuild` / `DeferredLighting` は同じ(±0.03)。原因は未確認。候補 = §9.4 の VRAM 逼迫(専用 VRAM 7.35〜7.46 GB / 8 GB、Zen の 0.5〜0.9 GB が共有メモリへ)と、21:49 の Profile 再ビルドに入った実行時の変更(22:02 のコミット 4 件)。wp1 r0 の 21.999 は他の run より 1 ms 速く、その run の先頭区間は 21.9〜22.1 ms = §9.4 の A の「劣化前」の値に近い(推定)。
- 生データ: `E:/Temp/UeSceneComparison/all/perf_zen_x/stage1_waitpoint/`(`ab_summary.json`、`wp{1,0}/r{0..3}/c01_canal_ew/run0.log` / `run0_rg.json`)。

### 9.3 画質(参照 T = 0.125 との差分画素。§6 の 3〜4)

条件: 22:21〜22:29、cook A / B それぞれで `r.VisBuffer.LodPixelError` 0.125(参照。ref1 / ref2 = 同じ条件で 2 回)/ 1 / 2 / 4 の run(CVar は T 以外既定、`stats.Meshlet` なし、690 フレーム目のスクリーンショット 1920×1080)。差分 = `stage1_imgdiff.py`(`img_diff_align.py` と同じ: 整数平行移動 ±48 で位置合わせ、行 < 560 = 水面より上、max|ΔRGB| > 8 / > 32 の画素数。位置合わせの結果はすべて (0,0))。数を取る run(`stats.Meshlet 100` 入り)は 22:21〜22:27 の `tsweep_{A,B}_{T}` で、画像の run とは別。

| 比較 | > 8 | > 32 | 備考 |
|---|---|---|---|
| 床: A(ref1) vs A(ref2) | 1,247 | 199 | 同じ cook を 2 回撮った差。過去の 3〜5k より小さい(推定: 同じフレーム番号で TAA が収束) |
| 床: B(ref1) vs B(ref2) | 1,050 | 86 | |
| **参照の同等性: A(ref1) vs B(ref1)** | **13,264** | **2,796** | 床の 10 倍 → 参照は同等ではない。以下 B は**共通参照 A(ref1)** に対する差で判定(§6 の 4) |
| 同 A(ref2) vs B(ref2) | 13,477 | 2,861 | 再現 |
| A(T=1) vs A(ref1) | 55,897 | 9,979 | A(T=1) vs A(ref2) は 55,965 / 10,006(床の寄与 ≈ 70 画素) |
| A(T=2) vs A(ref1) | 77,502 | 16,231 | |
| A(T=4) vs A(ref1) | 111,922 | 28,068 | |
| B(T=1) vs B(ref1) | 43,356 | 7,108 | 自分の参照 |
| B(T=2) vs B(ref1) | 61,407 | 11,151 | |
| B(T=4) vs B(ref1) | 100,412 | 22,220 | |
| **B(T=1) vs A(ref1)** | **46,085** | **6,893** | 共通参照。A(T=1) の 55,897 / 9,979 より少ない(−18% / −31%) |
| B(T=2) vs A(ref1) | 63,877 | 11,113 | A(T=1) と同じ三角形数(下の表)での比較 = A(T=1) より多い(+14% / +11%) |
| B(T=4) vs A(ref1) | 102,239 | 21,811 | |
| A(T=1) vs B(T=1) | 39,774 | 7,387 | 同じ T での cook 間の差 |
| B(T=2) vs A(T=1) | 56,422 | 10,885 | |

主ビューの描画量(`stats.Meshlet` の `main.phase1`、最後の 100 フレーム区間。`tsweep_{A,B}_{T}`。括弧 = masked クラスタ / judged / leaves / root クラスタ・三角形):

| T | A クラスタ / 三角形 | B クラスタ / 三角形 | B/A |
|---|---|---|---|
| 0.5 | 57,017 / 5,623,120(12,335 / 1,151,224 / 132,703 / 605・31,221) | 69,353 / 7,017,565(15,443 / 759,862 / 104,113 / 473・22,664) | +21.6% / +24.8% |
| 1 | 46,082 / 4,446,082(8,091 / 1,099,994 / 126,862 / 793・44,232) | 56,548 / 5,593,200(10,599 / 699,569 / 97,594 / 557・30,455) | +22.7% / +25.8% |
| 2 | 37,179 / 3,611,740(4,205 / 1,060,378 / 122,153 / 1,486・82,142) | 46,049 / 4,571,038(7,062 / 638,764 / 90,414 / 630・37,427) | +23.9% / +26.6% |
| 4 | 30,178 / 2,952,175(1,934 / 1,019,073 / 117,115 / 1,831・109,816) | 36,187 / 3,577,396(4,432 / 543,588 / 79,280 / 819・54,001) | +19.9% / +21.2% |

影(CSM 4 カスケード。T に依らずほぼ一定。`cascade1 / 2 / 3` のクラスタ・三角形・root クラスタ): A 41,206 / 3,784,585 / 725、118,898 / 10,777,644 / 2,557、183,567 / 16,630,874 / 8,135 → B 55,416 / 5,356,526 / 351、158,917 / 15,369,968 / 1,705、244,606 / 23,445,594 / 4,213(クラスタ +33〜35%、三角形 +41〜43%、root クラスタ −33〜52%。cascade3 の root 三角形 394,127 → 190,793)。

- **同じ T で B は細かい LOD を選ぶ**(主ビューの三角形 +26%、影 +41%)。段の誤差に D2'(不連続線のずれ)が乗った分、同じ T で親が「許容を超える」と判定されて子へ降りる(§9.1 の stepErr で disc が半分のグループを決めている)。judged は −36%(予約 capacity −20% と持ち越しの消失)、root クラスタは主ビュー −30%・影 −33〜52%。
- **画質条件(§0、共通参照)**: 既定の T = 1 で B(46,085 / 6,893)は A(55,897 / 9,979)より差が少ない = **満たす**。ただし三角形数も +26% なので「同じ三角形数で同じ画質」ではない: 三角形数を揃えた B(T=2) は A(T=1) より差分が +14% / +11% 多い。B の 1 画素は A の 1 画素より厳しい尺度になった(D2' の分)= 同じ画質に対する三角形数は段階 1 の前後で大きく変わらない(推定。T の連続 sweep は未)。
- 拡大(`stage1_diffs/*_crop{0,1,2}.png`、160×160 を 3 倍、左 = a / 中 = b / 右 = 差): 差 > 32 が集まるのは橋の手すり・花壇(細い形状と Masked)と橋の裏面(y 320〜480、x 640〜1,120)。A(ref1) vs B(ref1) の差も同じ場所(橋の裏面の縞 = 継ぎ目の値段づけで動いた境界の分と推定)。テクスチャのずれ(UV の流れ)は 3 倍拡大では見えない。
- 画像の場所: `E:/Temp/UeSceneComparison/all/perf_zen_x/stage1_shots/shots_{A,B}_{ref1,ref2,t1,t2,t4}/c01_canal_ew/shot.png`、差分のヒートマップと切り出し `…/stage1_diffs/<比較>_diff.png` / `_crop{0,1,2}.png`、数値 `…/stage1_diffs/diffs.json`。

### 9.4 c01 の交互 A/B(採否の本体。cook A vs B、CVar は既定 = T 1)

条件: 22:41〜22:44、`stage1_cookab.py`(cook フォルダを rename で入れ替えて A, B, B, A, A, B, B, A の 4 往復。run = `zen_perf.py --direct --no-cook` 700 フレーム、`stats.Meshlet` なし。各 run の `予約 capacity=` を確認: A 6,667,952 × 4、B 5,332,273 × 4)。`[GpuFrame]` = ウォームアップ 2 区間を捨てた 4 区間 × 4 run = n 16。

| 指標 | A(旧 = 継ぎ目 Protect) | B(段階 1) | 差 |
|---|---|---|---|
| GPU 壁時計 `[GpuFrame]`(ms) | 23.151(22.932..23.577) | 21.565(21.495..21.707) | **−1.586(−6.8%)**。範囲は重ならない |
| run ごとの中央値 | 23.029 / 23.216 / 23.151 / 22.985 | 21.517 / 21.541 / 21.626 / 21.623 | |
| RenderWait(ms) | 3.377(2.617..3.832) | 2.699(1.951..3.144) | −0.68 |
| Render(CPU)(ms) | 19.487(19.319..20.407) | 18.662(18.208..19.420) | −0.83 |
| Sim(ms) | 0.039 | 0.039 | |
| rg graphics パス和(ms、単発 n 4) | 22.815(22.384..23.651) | 21.143(20.973..22.567) | −1.67 |
| rg 全パス和 / `gpuFrameMs` | 23.665 / 22.902 | 21.992 / 21.224 | −1.67 / −1.68 |

パス別(run ごとの単発ダンプ 4 本の中央値 ms、括弧 = min..max):

| パス(群) | A | B | 差 |
|---|---|---|---|
| MeshletCull 系 合計(Cull / Hierarchy / Bit / InstanceCull / DeferredCullList) | 2.795(2.567..3.014) | 2.154(2.146..2.167) | −0.64 |
| 　`MeshletHierarchyLevelMulti` / `MeshletHierarchyLevel` / `MeshletCullWork` | 0.851 / 0.242 / 0.369 | 0.611 / 0.150 / 0.252 | −0.24 / −0.09 / −0.12 |
| `VisBufferRaster`(+Append) | 1.830(1.800..1.833) | 1.738(1.722..1.746) | −0.09 |
| VisBufferResolve 系 合計 | 1.220(0.924..1.309) | 1.299(1.292..1.305) | +0.08(`CaptureDepth` 0.334 → 0.409。A の min 0.035 はばらつき) |
| 影 合計(`ShadowCascade*` + `MeshletShadow*`) | 13.269(12.939..13.864) | 11.999(11.951..13.540) | −1.27 |
| 　`ShadowCascade0 / 1 / 2 / 3` | 0.516 / 1.693 / 4.221 / 5.539 | 0.457 / 1.478 / 3.606 / 4.950 | −0.06 / −0.21 / −0.62 / −0.59 |
| 　`MeshletShadowBinScatter` | 1.054(0.895..1.253) | 1.343(1.272..1.654) | +0.29 |
| その他(`SsrTrace` / `DeferredLighting` / `MeshVelocity`) | 0.904 / 0.462 / 0.304 | 0.919 / 0.463 / 0.353 | ±0.05 |

- 数字だけ見ると B が −1.6 ms(影 −1.3、カリング −0.6)。**ただし B は主ビューで +26%・影で +41% 多い三角形を描いている(§9.3)のに影のラスタが 10% 速い**。これを cook の効果と言い切れない理由が下の VRAM の条件。
- **VRAM の逼迫(計測条件の欠陥。要再計測)**: この PC は RTX 3070(8 GB)で、計測中は他プロセスが専用 VRAM を 3.6 GB 占有(`dwm` 2.97 GB、Norton `model_host` 1.4 GB、ほか)。run 中の専用 VRAM は 7.35〜7.46 GB / 8 GB で、Zen-Entry の GPU メモリは **A = 専用 3,742 MiB + 共有 935 MiB、B = 専用 3,850 MiB + 共有 471 MiB**(`GPU Process Memory` カウンタ、5 秒間隔。`stage1_vram_cookab.csv`)= A は B より 464 MiB 多くシステムメモリへ退避している(A の足跡は +357 MiB: 起動時の使用も A 3,290〜3,324 MB / B 2,921 MB)。Zen 自身の予算(5,377 MB)は超えていない(`[RhiMemory]` の警告なし)が、物理 VRAM は満杯。
- 退避の影響が見える形: **A の `[GpuFrame]` は run の先頭 2 区間が 20.3〜20.9 ms で、3 区間目から 23.0〜23.3 ms に上がる**(4 run すべて)。B は先頭から 21.3〜21.8 で平ら。A の先頭区間は VRAM が空いていた 17:47 の計測(`VeniceGpuGapPlan.md` §8.2 の 20.09 ms)と同じ水準 = A の定常値 23.1 は退避で遅くなった値(推定)。退避が無い条件での A は 20.1〜20.9、B は 21.5 前後の可能性があり、その場合 B は**遅い**。
- したがって §9.4 の −1.6 ms は採否の根拠にできない。再計測は §9.4.1(テクスチャプールを両方同じ上限にして退避を避ける)と、VRAM の空いた PC / 他アプリを閉じた状態で行う。
- 生データ: `E:/Temp/UeSceneComparison/all/perf_zen_x/stage1_cookab/`(`ab_summary.json`、`cookab_runs.json`、`{A,B}/r{0..3}/c01_canal_ew/`)。表は `stage1_cookab_report.py`。

### 9.5 計測条件の訂正(VRAM)と cook A/B の取り直し(2026-10-13)

**(a) テクスチャプールを 512 MB に固定する**(`r.Streaming.PoolSizeMB 512`。以後の撮影と時間計測はすべてこの値)。700 フレーム、プロセスの GPU メモリ(専用 / 共有)を
2 秒ごとに記録。他プロセスの専用 VRAM は Zen 起動前に adapter 全体で 3.59〜3.62 GB / 8 GB(`dwm` 2,963 MiB・Norton `model_host` 1,415 MiB ほか。UE エディタは無し)。

| cook / pool | Zen 専用 | Zen 共有(最大) | D3D12 局所使用 | 局所 − 専用 | adapter 専用の最大 | 常駐タイル | `[GpuFrame]` 中央値 |
|---|---|---|---|---|---|---|---|
| B 0(既定) | 3,849 | 486(613) | 3,904 | 55 | 7,470 | 1,068 | 21.51 |
| B 1024 | 3,808 | 458(682) | 3,863 | 55 | 7,429 | 1,020 | 41.29(run 全体。原因は未確認) |
| B 512 | 3,359 | 402(682) | 3,351 | −8 | 6,980 | 512 | 20.15 |
| B 256 | 3,099 | 424(616) | 3,091 | −8 | 6,695 | 256 | 20.04 |
| A 0(既定) | 3,805 | 870(997) | 4,243 | 438 | 7,401 | 1,068 | 20.22 |
| A 1536 | 3,746 | 902(997) | 4,248 | 502 | 7,342 | 1,068 | 23.47(区間 3 から 23.5) |
| A 512 | 3,255 | 839(998) | 3,694 | 439 | 6,915 | 512 | 20.08 |
| A 128 | 2,933 | 776(1,000) | 3,309 | 376 | 6,605 | 128 | 19.69 |

(MiB。B 1536 / 128・A 1024 / 256 は省略 = 生データ。)B は 512 以下で退避 ≈ 0(局所 − 専用 = −8 MB)。A は 128〜1,536 のどれでも 0.4〜0.5 GB が退避したまま
(物理に 1.2〜1.6 GB の空きがあっても戻らない。原因は未確認)だが、512 以下では §9.4 の 23 ms 台の遅い状態は出ない。「Zen の共有 < 100 MiB」はどの値でも
満たせない(upload / readback のヒープ 257 MB とリング 48 MB は常に共有側)。

**(b) 共通参照 = 主ビューも影も LOD0**(`r.VisBuffer.LodPixelError 0;r.Shadow.Meshlet.LodPixelError 0`、pool 512。全変種で同じ 1 枚 = `curve/reference/ref.png`)。
遠くの水面(c01 の橋の下の運河、x 600..1080 / y 500..560)は同じ cook を 2 回撮っても 400〜3,700 画素変わるので、行 < 560 からこの箱も除いて数える。

| 条件 | 床 A1−A2(> 8 / > 32) | 床 B1−B2 | cook 間(A−B の 4 組) |
|---|---|---|---|
| 主ビューだけ LOD0(影は 1) | 427 / 42 → 3 / 0 | 1,994 / 463 → 4 / 0 | 7,854〜7,935 → 3,941〜3,944 / 203〜205(影の LOD の差) |
| **主ビュー + 影 LOD0** | 3,674 / 1,332 → 3 / 0 | 1,625 / 278 → 5 / 0 | 5,927〜6,092 → **5〜10 / 0〜1 = 床の範囲** |
| 同 + `ForceAllResident` | 2,278 → 4 | 3,718 → 5 | 5,661〜5,771 → 5〜7 |

(矢印の左 = 従来の行 < 560、右 = 水面の箱も除く。)ページ化メッシュの全常駐は不要。§9.3 の画像に箱を当てはめると、A(T=1)vs A(ref1)55,897 → 48,311、
B(T=1)vs A(ref1)46,085 → 38,858。

**(c) cook A / B の交互 A/B(pool 512、ABBA 4 往復、700 フレーム、n = 16)**: capacity は A 6,667,952 × 4 / B 5,332,273 × 4。

| 指標 | A(段階 1 の前) | B(段階 1) | B − A |
|---|---|---|---|
| `[GpuFrame]`(ms) | 19.605(19.018..20.227) | 20.131(20.088..20.176) | **+0.526(+2.7%)**。B の全 run が A の全 run より遅い |
| RenderWait / Render(CPU) | 1.18 / 18.14 | 2.13 / 17.78 | |
| MeshletCull 系 / VisBufferRaster + Append / VisBufferResolve 系 | 2.505 / 1.625 / 1.251 | 2.169 / 1.736 / 1.293 | −0.34 / +0.11 / +0.04 |
| 影 合計(カスケード 0 / 1 / 2 / 3) | 9.514(0.42 / 1.28 / 3.05 / 4.49) | 10.596(0.46 / 1.46 / 3.59 / 4.76) | **+1.08** |
| Zen 共有 VRAM(MiB) | 712〜775 | 392〜422 | A は退避 ≈ 0.4 GB が残ったまま |

- **§9.4 の「B が −1.6 ms」は逆転した**。退避の起きない条件では段階 1 は三角形が増えた分(影 +41%)だけ遅い。§9.4 は採否に使わない。
- 生データ: `E:/Temp/UeSceneComparison/all/perf_zen_x/curve/cookab_pool512/`(`ab_summary.json`、`cookab_runs.json` に run ごとの VRAM)。
- 基準の曲線(pool 512、共通参照、箱を除く): A = T 0.5 / 1 / 2 / 4 で 5.62M / 4.45M(55,425 / 8,567)/ 3.61M(74,381 / 14,474)/ 2.95M(107,085 / 25,936)、
  B = 7.02M / 5.59M(40,354 / 4,763)/ 4.57M(56,632 / 8,666)/ 3.58M(93,269 / 19,378)。影 A 32.3M / B 45.7M。三角形数がほぼ同じ所(B T=2 4.57M で 56.6k、
  A T=1 4.45M で 55.4k)= **同じ画質での主ビューの三角形数は段階 1 の前後でほぼ同じ**(`curve/{base_A_stage1,base_B_stage1}/curve.json`)。

### 9.6 変種の曲線(2026-10-13。`MeshletCookQuality.md` §13.3 の実験 2・3)

**切り替え口**: `MeshletBuildOptions` に `discontinuityBound`(`Full` / `EdgeCapped` / `Off`)・属性の重み 4 本(法線 / UV0 / 色 / UV1)・`simplifyErrorClamped` を足し、
cook の値は `MeshCookHostApi.cpp` の `kCookMeshletOptions` 1 か所で決める(StaticMesh / SkinnedMesh の cook 3 か所が `CookMeshletOptions()` 経由で使う)。
構造体の既定は段階 1 と同じ値で、既定のまま cook し直した結果は cook B とバイト一致(違うのは `.cookmanifest` 585 件だけ)。`EdgeCapped` は簡約の誤差と同じ
`ErrorEdgeLimit` で D2' を頭打ちにし、`Off` は不連続線を測らない。どの方式でも簡約の結果(クラスタ・三角形)は同じで誤差の値だけが変わる。
テスト = `MeshletCookTest.DiscontinuityBoundOptionsChangeOnlyStepError` / `AttributeWeightOptionsReachSimplifier` / `SimplifyErrorClampedOptionReachesSimplifier`
(わざと壊して落ちることを 2 通りで確認)、`DiscontinuityDeviationEntersStepError` は `discontinuityBound = Full` を明示。

**属性誤差の単位**(`MeshletCookTest.DISABLED_MeshoptAttributeErrorUnit`): 板を 10 倍にすると `result_error` もちょうど 10 倍、頂点配列の広がりだけ 10 倍では 0.97 倍
= 1.3 の属性誤差は局所の辺長に比例する。Zen の尺度係数(`clamp(平均辺長 / 0.05 m)`)を掛けた実効値は辺長の 2 乗に比例(10 倍で 100 倍)= 二重掛け
(`MeshletCookQuality.md` §13.5)。

**曲線**(pool 512、共通参照、箱を除く。各欄 = 主ビューの三角形 / > 8 / > 32。影 = 4 カスケード合計で T に依らずほぼ一定。同じ cook の撮り直しの揺れ = > 8 ±20 / > 32 ±9):

| 変種 | 内容 | T = 1 | T = 2 | T = 4 | 影 | capacity |
|---|---|---|---|---|---|---|
| V0_A | cook A(再 cook なし) | 4,446,124 / 55,413 / 8,571 | 3,611,809 / 74,398 / 14,471 | 2,952,246 / 107,097 / 25,927 | 32.34M | 6,667,952 |
| V0_B | cook B(再 cook なし) | 5,593,336 / 40,343 / 4,761 | 4,571,242 / 56,616 / 8,658 | 3,577,426 / 93,275 / 19,385 | 45.71M | 5,332,273 |
| V1_discOff | D2' Off | 4,276,876 / 57,924 / 8,646 | 3,407,839 / 77,774 / 15,059 | 2,665,745 / 115,091 / 27,319 | 30.25M | 5,332,273 |
| V2_discEdgeCapped | D2' EdgeCapped | 5,573,954 / 40,427 / 4,773 | 4,519,490 / 56,848 / 8,692 | 3,419,552 / 93,997 / 19,776 | 45.49M | 5,332,273 |
| V3_discOff_fixedWeights | V1 + 係数なし | 3,887,429 / 67,166 / 8,407 | 2,616,483 / 109,472 / 17,561 | 1,658,942 / 168,463 / 36,537 | 27.76M | 5,330,158 |
| V4_discOff_readmeWeights | V3 + 重み 1 / 16 / 1 / 16 | 5,624,049 / 36,416 / 4,738 | 4,082,805 / 58,058 / 10,681 | 2,814,966 / 96,172 / 22,193 | 44.63M | 5,347,124 |
| V5_…_clamped | V4 + ErrorClamped | 5,366,147 / 38,210 / 5,231 | 3,692,884 / 66,128 / 13,024 | 2,384,275 / 107,441 / 26,115 | 42.57M | 5,241,962 |

- V3 は T = 0.5 も撮った(5,637,855 / 38,792 / 3,544)。capacity は V1 / V2 が B と同じ(D2' は簡約の結果を変えない = 設計どおり)、V3〜V5 はそれぞれ違う = cook が効いている
  (加えて `.znasset` のバイト比較で確認)。cook = Profile の cook ツールのビルド 4〜6 秒 + Venice の closure 584 件 8〜11 秒。
- **主ビューの曲線だけで見ると V5 が最良**(> 8 を A の T = 1 / 2 / 4 に揃える補間で A 比 −6.5 / −8 / −19%)だが、**影の三角形は V4 / V5 が A より 32〜38% 多い**。
  V3 は影 −14%・同じ三角形数の > 32 が A より 13〜27% 少ない(> 8 は A と同等)。V2(EdgeCapped)は B とほぼ同じ。
- 生データ: `E:/Temp/UeSceneComparison/all/perf_zen_x/curve/<変種>/`(`curve.json` / `curve_details.json` / `count_T*` / `shot_T*` / `diff_T*`)。

### 9.7 同じ画質での GPU 比較と既定の決定(2026-10-13)

**方法**: 影は GPU 時間の約半分で、段階 1 が遅かった主因も影(§9.5 (c))なので、主ビューの曲線だけでは選ばない。採否 = **同じ画質での GPU 壁時計**。
候補ごとに主ビューの T(`r.VisBuffer.LodPixelError`)を「> 8 が A の T = 1(55,413)と同じ」になる値に合わせ(1 枚撮って目標の ±5% を確認、外れたら 1 回だけ補正)、
影のしきい値は既定 1 のまま。> 32 が A より床(9 画素)の 2 倍を超えて悪化する候補は落とす。ユーザーの質問に合わせて V4 も加えた 5 構成を
「A V1 V3 V4 V5 V5 V4 V3 V1 A」× 2 周(各 4 run、700 フレーム、stats なし、run の前に 20 秒待つ、n = 16)。cook の切り替えは `kCookMeshletOptions` の書き換え →
cook ツールのビルド → cook(DerivedCache から 1.4〜1.8 秒)で、毎回メッシュ 584 件の `.znasset` の SHA-1 がその変種の最初の cook と一致(584 / 584)、
A は `Cooked_A_stage1` の rename。capacity は計測 20 run・校正 11 run のすべてで期待値と一致。

| 構成 | 主ビューの T | 主ビュー クラスタ / 三角形(A 比) | 影 クラスタ / 三角形(A 比) | > 8(校正 / 計測 run の中央値) | > 32(A 比) | 判定 |
|---|---|---|---|---|---|---|
| A | 1 | 46,083 / 4,446,090 | 354,967 / 32,339,867 | 55,469 / 55,420 | 8,578 | 基準 |
| V1(D2' Off) | 0.916(外挿) | 45,132 / 4,408,915(−0.8%) | 327,692 / 30,254,133(−6.4%) | 55,257 / 55,312 | 7,928(−7.6%) | 残す |
| V3(D2' Off + 係数なし) | 0.796(0.75 は −5.5% で補正) | 45,740 / 4,391,623(−1.2%) | 304,776 / 27,768,534(−14.1%) | 54,080 / 54,072 | 5,811(−32.3%) | 残す |
| V4(V3 + 重み 1 / 16 / 1 / 16) | 1.838 | 41,908 / 4,165,768(−6.3%) | 449,776 / 44,608,451(+37.9%) | 54,074 / 54,030 | 9,441(+10.1%) | **落とす** |
| V5(V4 + ErrorClamped) | 1.533 | 42,206 / 4,203,027(−5.5%) | 431,090 / 42,564,708(+31.6%) | 54,248 / 54,252 | 9,655(+12.6%) | **落とす** |

| 構成 | `[GpuFrame]` 中央値 [min..max](n 16) | A との差 | run ごとの中央値 | RenderWait / Render(CPU) | GPU 使用率 | Zen 共有 VRAM(MiB) | 影 合計(カスケード 3) |
|---|---|---|---|---|---|---|---|
| A | 19.197 [18.834..20.218] | 0 | 20.070 / 19.133 / 19.181 / 19.120 | 1.230 / 17.870 | 100% | 806 / 711 / 710 / 711 | 9.711(4.481) |
| V1 | 16.774 [16.714..16.947] | −2.422 | 16.862 / 16.773 / 16.745 / 16.752 | 0.162 / 17.594 | 94.5% | 389〜392 | 8.401(3.475) |
| **V3** | **16.415** [16.330..16.502] | **−2.782** | 16.415 / 16.442 / 16.330 / 16.474 | 0.162 / 17.425 | 91.5% | 390〜391 | **7.755**(3.222) |
| V4 | 19.614 [19.582..19.685] | +0.418 | 19.606 / 19.608 / 19.634 / 19.612 | 1.924 / 17.431 | 100% | 391〜402 | 10.696(4.611) |
| V5 | 19.303 [19.265..19.346] | +0.106 | 19.300 / 19.290 / 19.328 / 19.306 | 1.688 / 17.339 | 100% | 390〜400 | 10.439(4.453) |

- 範囲(区間の min..max と run ごとの中央値の min..max の両方)が重ならない差: V3 − V1 −0.359、V1 − A −2.422、V3 − A −2.782、V4 − V1 +2.840、V5 − V1 +2.529、
  V4 − V3 +3.200、V5 − V3 +2.888、V5 − V4 −0.312。重なる: V4 − A +0.418、V5 − A +0.106。差の出どころはほぼ影(パス別は生データ。MeshletCull 系は
  A 2.697 / V1 2.389 / V3 1.923 / V4 2.056 / V5 1.995 ms、VisBufferRaster + Append は 1.35〜1.63 ms)。SM クロックは全構成 1,935〜1,950 MHz・56〜57℃。
- 但し書き: (1) **A は VRAM の退避が残る**(Zen の共有 710〜806 MiB、他は 389〜402)。退避の多い A の r0(806 MiB)は 20.07 ms で他の A の run より 0.9 ms 遅く、
  A のカスケード 3(4.48 ms)は三角形数から見込む値(約 3.65 ms)より重い = **V1 / V3 と A の差の一部は退避の分かもしれない(推定)**。V1 / V3 / V4 / V5 の間は
  退避が揃っているので比較は汚れていない。(2) **V1 / V3 では CPU が律速**(RenderWait 0.16 ms、GPU 使用率 91〜95%、CPU の Render 17.4〜17.6 ms > GpuFrame)=
  GPU の短縮はそのままフレーム時間にはならない(推定)。(3) V3〜V5 の > 8 は目標より 2.1〜2.4% 低い所(画質が少し良い側 = 三角形が多い側)で止まった。
- 生データ: `E:/Temp/UeSceneComparison/all/perf_zen_x/curve/gpu_eqq/`(`driver2.json` = 本番、`driver.json` = 校正と止まった 1 回目、`calib/`、`ab2/<構成>/r<n>/`)。
  1 回目は同じ変種へ戻したときの cook が DerivedCache から戻る(「0 cooked」)のを「切り替わっていない」と判定して止まったので、判定を `.znasset` の SHA-1 に直して最初から取り直した。

**V4(ユーザーの質問)**: 採用できない。主ビューだけなら同じ画質で A より −6.3%(4.17M)と良いが、影の三角形が +38%(44.6M)・> 32 が +10%(床の 2 倍超)で落選、
GPU は 19.61 ms で A と差が無い(範囲が重なる)。V1 より +2.84 ms、V3 より +3.20 ms 遅い。V5 も同じ形(V4 より −0.31 ms だが > 32 が +12.6%)。
原因: cook はグループごとに誤差を 1 本(`MeshletCullInfo::lodError`、`RenderMesh.h`)しか持たず、CSM のカリングも同じ値で段を選ぶ
(`CascadedShadowRenderer.cpp` が同じ `MeshletCullPass` の `cullView` を作り、`MeshletCull.slang` :836-838 が `cull.lodError` / `cull.parentError` を投影する = コードで確認)。
属性の重みを上げると段の誤差が上がり、深度だけの影まで細かい段を選ぶ(この因果は三角形数の増え方からの推定)。

**決定**:
1. **cook の既定 = V3**(`kCookMeshletOptions`: `discontinuityBound = Off`、`scaleInvariantWeights = false`、重み 法線 0.5 / UV0 0.25 / 色 0.5 / UV1 0.25、
   `simplifyErrorClamped = false`)。同じ画質で GPU 壁時計が最小で、V1 との差も範囲が重ならない。影の三角形も最少。
2. **主ビューの既定 T(`r.VisBuffer.LodPixelError`)を 1 → 0.8**(`PipelineCommon.cpp`)。V3 の同じ画質の T(0.796)が 1 から 10% 以上離れるので、画質を段階 1 の前に
   揃える。影のしきい値(`r.Shadow.Meshlet.LodPixelError`)は 1 のまま(比較も 1 で測った)。テストと RenderCheck のシナリオは既定 T を前提にしていない
   (テストは `lodPixelThreshold` を明示、シナリオは T を設定しない = grep で確認)。計測用の `MeshletPerfBenchmark` の「LOD 既定」は 0.8 に合わせた。
   確認(cook し直した後、Profile の Zen-Entry に `r.VisBuffer.LodPixelError 0.8` を明示。pool 512): capacity 5,330,158、主ビュー 45,633 / 4,379,659、影 27,768,534、
   > 8 = 54,620(目標 55,413 の −1.4%)、> 32 = 6,099、位置合わせ (0, 0)(`curve/final_V3_T0.8/`)。
   **2026-10-14 に既定を 1.0 へ戻した**(ユーザー決定。`MeshletCookQuality.md` §27: AA 無し同士で UE の既定 MaxPixelsPerEdge 1 と diff8・差の総量で同じ水準、主ビューの三角形 −11% = 4.38M → 3.89M)。`MeshletPerfBenchmark` の「LOD 既定」も 1 に合わせた。**同日に 0.8 へ戻した**(ユーザー決定。§28.8 で diff32 も含めると T 1.0 は UE より大きな差を許していた。`MeshletPerfBenchmark` も 0.8 に戻した)。
3. **D2' は opt-in の実験経路(cook の既定 Off)**。契約文を直した: `VertexColorUv1.md` §2.5 / §7、`MeshletCookQuality.md` §0 / §1 / §3、`MeshletRevision.md` A4。
   重みの係数は `MeshletCookQuality.md` §9 / §13.5。`MeshletBuildOptions` の構造体の既定(D2' Full・係数あり)は変えない(cook ホストを通らない生成 =
   テスト・エディタのプレビュー `EffectPreviewController` / `MaterialPreviewController`・植生のランタイム生成 `FoliageFeature` が段階 1 の値のまま。揃えるかはユーザー判断)。
   → **(2026-10-13 追記)揃えた**: 構造体の既定を V3 にし、`kCookMeshletOptions` は既定そのまま(`{}`。実験の上書きだけ書く)= 既定値の出どころは構造体の 1 か所。
   cook ツールを作り直して Venice の closure を cook し直した結果は揃える前とバイト一致(§9.8 の注)。段階 1 の値で cook するには `kCookMeshletOptions` に
   `.scaleInvariantWeights = true, .discontinuityBound = zen::MeshletDiscontinuityBound::Full` を書く。既定に頼っていたテストのうち段階 1 の前提を見るものは
   options を明示した(§9.8 の注)。
4. cook し直し: Profile の cook ツールをビルドし、Venice の closure(584 cooked / 751 up to date)と RenderCheck の 26 レベルの closure(`PL_Sponza` 377 cooked、
   `PL_DistantShadows` 0、`GltfFeatureTests` の 24 レベル 計 238)を cook(`curve/final_V3_T0.8/cook_*.log`)。他のレベルのメッシュは古い cook のまま(混在。§9.1 と同じ)。
5. **次の手(実装はしない)**: 影の LOD に属性込みの誤差を使っている問題 = 位置だけの誤差を影用に持つ(cook で重み 0 の簡約の誤差も取る、または誤差を 2 本持つ。
   `MeshletCookQuality.md` §13.2 の 2')。これが入れば属性の重みを上げても影が細かくならず、V4 / V5 の主ビューの利得(同じ画質で −6%)を取りにいける。
   ほかに V3 の上での ErrorClamped、B1 `meshopt_simplifyWithUpdate`(同 §13.2 の 1)。

### 9.8 RenderChecks と全テスト(2026-10-13)

条件: §9.7 の決定(`kCookMeshletOptions` = V3、`r.VisBuffer.LodPixelError` の既定 0.8)を入れ、Profile の cook ツールで Venice と RenderCheck の 26 レベルの closure を
cook し直した後(§9.7 の 4)。Debug ビルド。

- `.\Verify.ps1 -SkipRegen -SkipTests -SkipPresubmit -RenderChecks`: **5 シナリオすべて PASS**(比較 67 件 PASS / FAIL 0。distant-shadows 74 秒・gltf-feature-tests 583 秒・
  gpu-validation 224 秒・mesh-streaming 94 秒・texture-streaming 80 秒、合計 17.7 分)。しきい値・許可した警告は変えていない。Golden 画像はまだ無い(`RenderCheck.md` §7)
  ので更新の対象は無い。mesh-streaming の `similar(albedoLegacy, albedoMeshlet)` は変化 8.263% / PSNR 26.23 で PASS。出力 = `Saved/RenderCheck/20261013-021307/`。
- テスト(Debug、`--require-gpu`): `Zen-RendererTests` の cook 関係(`MeshletCookTest.*:FoliageMeshletTest.*:MeshVertexAttributes.*:MeshStreamingLayoutTest.*:MeshletCookedAssetAudit.*`)
  62 PASS(cook し直した Sandbox の cooked を `MeshletCookedAssetAudit.AllCookedMeshesSatisfyInvariants` が監査)、全件 656 件 = 655 PASS / 1 SKIP
  (`RiverFlowBake.DumpedDomainFromRealTerrain` = 既存の SKIP)、`Zen-EngineTests` 355 PASS、`Zen-RenderIntegrationTests` 29 PASS。presubmit 違反 0 件。
- 片付け: 計測用に退避した cook B(`Samples/Sandbox/Intermediate/Cooked_B_stage1`)は消した(段階 1 の値 = 当時の `MeshletBuildOptions` の構造体の既定。2026-10-13 に構造体の既定を V3 に
  揃えたので、今は `kCookMeshletOptions` に `.scaleInvariantWeights = true, .discontinuityBound = Full` を書いて cook すれば作り直せる。既定のまま cook し直した結果が cook B とバイト一致することは §9.6 で確認済み)。
  cook A(`Cooked_A_stage1`。段階 1 の前のコードでしか作れない)は残す。
- **注(2026-10-13・構造体の既定を cook の既定に揃えた)**: `MeshletBuildOptions` の既定を V3(`discontinuityBound = Off`・`scaleInvariantWeights = false`)にし、
  `kCookMeshletOptions` を `{}` にした。Profile の cook ツールを作り直して Venice の closure を cook し直した(584 cooked)結果、書き換わった `.znasset` 585 件
  (メッシュ + プロジェクト設定)の SHA-1 が揃える前の cook と全件一致。テスト(Debug、`--require-gpu`): cook 関係の 5 スイート 66 PASS、`Zen-RendererTests`
  全件 678 = 677 PASS / 1 SKIP(`RiverFlowBake` の既存の SKIP)、`Zen-EngineTests` 355 PASS、`Zen-RenderIntegrationTests` 29 PASS。段階 1 の挙動を見るテスト
  (`DiscontinuityDeviationEntersStepError` / `DiscontinuityBoundOptionsChangeOnlyStepError` / `SimplifyErrorIsCappedByEdgeLength` / 属性の重みのテスト)は
  元から options を明示していたので書き換えは不要だった(既定に頼るテストは既定が変わっても前提の ASSERT ごと通った)。`Cooked` の Venice と RenderCheck の closure は V3、他のレベルは古い cook のまま。

## 付録 A. 段階 3(多マテリアルクラスタ)で変える箇所(保留。見積りは日の粗さ)

| 範囲 | 変更 | 目安 |
|---|---|---|
| 形式 | `StaticMeshMeshlet.counts` の slot<<16(`RenderMesh.h` :111、32 B は凍結契約)→ クラスタ内の材質範囲表 {slot, firstTri, triCount}(三角形を材質順に並べる)。別区画に置いて header には先頭 slot / 範囲 offset を残すか、header を広げて全マテリアルを焼き直す(`MeshletGpuScene.slang` :7-9 の CacheStamp)。product 欄・ロード検査・ページ本体の区画(`BuildMeshStreamingLayout.cpp` :99-113 / :463-479)・`ValidateMeshStreamingPage`・MeshStreamer の導入時パッチ | 2〜3 日 + 全メッシュ再 cook |
| cook | `EmitMeshlet`(:216-262): 材質混在の index 列でクラスタ化し、クラスタ内で材質ソートして範囲を出す(三角形 → 材質は段階 2 の多数決がそのまま使える) | 1〜2 日 |
| ローダ | `MeshletGpuScene.slang` :218-221 / :247-279 に `MeshletMaterialSlotOfTriangle(meshletData, header, tri)` | 0.5 日 |
| HW ラスタ | `VisBufferRaster.slang` 不透明 MS :111-127(Masked / TwoSided をクラスタ単位で決めて `SetMeshOutputCounts`)→ 三角形単位の述語で詰める(プレフィックス和)か縮退で捨てる。Masked MS :254-257 は範囲単位 | 1〜2 日 |
| SW ラスタ | `VisBufferSwRaster.slang` :208-213 三角形ごとの Masked 除外・TwoSided の巻き順 | 0.5〜1 日 |
| カリング | `MeshletCull.slang` :919-920 / :952-953 クラスタに「いずれかの範囲が TwoSided / Masked」の保守的フラグ | 0.5 日 |
| 影 | `MeshletShadowRaster.slang` :140-146 / :216-222、`MeshletShadowBin.slang` :59-100(1 要素 = 1 ビン → (slot, 範囲) ごと。`ShadowOpaqueBins.md` §3 の契約を範囲単位に)、`MeshletShadowSwRaster.slang` :191-192 | 1〜2 日 |
| リゾルブ | `VisBufferResolveQuad.slang` :39-50 / `VisBufferResolve.slang` :110-129 / `VisBufferResolveBin.slang` :141(payload の triangleIndex 7 bit で範囲表を引く)。cook 済み DXIL の焼き直し | 0.5 日 + 全マテリアル再 cook |
| デバッグ | `DebugView.slang` :637 / :1028-1033 / :1112、`MeshletStats.slang` :67 | 0.5 日 |
| C++ / テスト | MeshletScene は不変(hasMasked はインスタンス単位)。代用形状(:420-456)は三角形ループ済みなので per-triangle slot へ。テストの slot 読み(`MeshletCookTest.cpp` :83 / :267-296、`MeshletCookedAssetAuditTest.cpp` :188-203、`FoliageMeshletTest.cpp` :130 / :182、`MeshVertexAttributesTest.cpp` :122、`GridTopology.cpp` :40) | 1.5 日 |
| 影響なし | RT(サブメッシュ単位)、TextureStreamer、ピッキング / velocity | — |

合計の目安 8〜12 日 + メッシュとマテリアルの全再 cook + RenderCheck(`gpu-validation` 含む)。段階 2 の数字(断片化・根・GPU 壁時計)を見てから着手を判断する。
