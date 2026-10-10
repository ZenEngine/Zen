# メッシュレットの階層カリング(DAG グループの木で判定する仕事を絞る)

状態: 実装済み・**既定オフ**(`r.Meshlet.HierarchyCull 0`。2026-10-11)。Venice c01 では木の経路の固定費(走査・展開・クリア)が
判定の削減分を上回り、カリング合計で 0.2 ms 遅い(§5)。木のデータ(cook)・経路・テストは残し、cook 側の改善(クラスタ数・
グループの分布が変わる)の後に再評価する。参考: meshoptimizer の demo `clusterlod.h`(`clodBuildHierarchy` / `nanite.cpp` の
`countTriangles`。MIT、Copyright (c) 2016-2026 Arseny Kapoulkine)。木の作り方を取り入れた箇所は `@thirdparty` と `clusterlod.tps`。

## 1. 問題(Venice c01・100 フレーム平均)
| ビュー | 予約スロット | 描くクラスタ | 割合 |
|---|---|---|---|
| 主ビュー | 1,979,200 | 45,729 | 2.3% |
| カスケード 0〜3 | 75k / 277k / 722k / 959k | 8.8k / 24k / 46k / 45k | 12 / 8.7 / 6.4 / 4.7% |
- 可視インスタンスの **DAG の全クラスタ**を予約し(MeshletCull.slang CsInstanceCull)、判定(CsMeshletCull = 1 スレッド 1 スロット)・
  順序なしの埋め・詰めの散布がスロット数に比例する。9 割以上が「判定して捨てるだけ」。時間: 主ビューの判定 0.40 ms・影の判定 0.44 ms・
  影の埋め 0.17 ms・詰めの散布 主 0.10 / 影 0.32 ms(c01)。
- 実行時にグループの表は無い(cook 専用。RenderMesh.h の MeshletDagGroup)。グループの球と誤差はメンバーの cullInfo の parent* に複製されて残るだけ。

## 2. 方針: 予約(スロット番号)は今のまま、判定する仕事だけを木で絞る
スロット = インスタンスの base + (クラスタ番号 − 予約の先頭)。主ビューは決定的なスキャン、影は順序なし(MeshletUnorderedSlotAlloc.md)。
判定するスロットを「木で残ったグループのクラスタ」に絞る。詰めた後の並びは各区画(HW / SW)の中でスロット順のまま = 決定性を保つ。
**結果(描く集合・並び・要求ページ)は従来と同じ**(§4 のテストが保証)。

### 2.1 データ(cook。`meshlet_hierarchy::kFormatVersion = 2`)
- DAG の段ごとに、その段のグループを葉にした木を作る(枝 = 最大 8。`meshopt_spatialClusterPoints` でグループの球の中心を空間的にまとめ、
  1 段ずつ上へ)。**FinalizeMeshletBoundsForQuantization の後**に作る(量子化後の球・誤差と一致させる)。
- 根のクラスタ(グループに属さない)は、最後の木 =「maxParentError = FLT_MAX の葉 1 枚」に入れる(球は根のクラスタの LOD 球を全部包む)。
- 深さ優先の前順に並べ、各ノードに部分木の次の番号(skip)を持たせる。ノード(48 B・`MeshletHierarchyNode`):
  `{center xyz, radius, maxParentError, minSelfError, skip, memberOffset, memberCount, pad[3]}`(内部ノードは memberCount = 0)。
  - 葉 = 1 グループ: 球 = members の parent 球(= members の LOD 球も包む)、maxParentError = members の parentError、
    minSelfError = members の lodError の最小。
  - 内部ノード: 球は子の球を全部包む(float の丸めで子がはみ出さないよう double で測った到達距離まで広げる)、maxParentError は子の最大、
    minSelfError は子の最小。
- 詰め方(uint の列): `[0]` 木の数 L(段ごと + 根の葉。**≤ kMaxTrees = 32**)、`[1]` ノード数 N、`[2]` メンバー数 M(= 全クラスタ数)、
  `[3]` 形式の版、`[4 .. 4+L]` 段ごとの木の根のノード番号(最後 = N)、16 B 境界まで 0、ノード N × 12 語、メンバー一覧 M 語。
- **保存**: メッシュの product のバルク `meshletHierarchy`(フィールド 57/58 = 語数・チャンク)。ページ化メッシュはクラスタ番号の振り直し
  (BuildMeshStreamingLayout)の後の番号でメンバー一覧を書く(`RemapMeshletHierarchyMembers`。失敗は書き出しの失敗)。
  根ブロックの中身とその検証は変えない。
- **ロード**: 位置はメッシュレットの SRV からの相対バイト(MeshletMeshGpu の `hierarchyOffsetBytes`(byte 72)。0 = 木なし)。
  - 非ページ化: StaticMeshRenderResource がメッシュレットの GPU バッファの末尾(ストリーミングヘッダの後)に連結する。
  - ページ化: `MeshStreamer::Register` が根ブロック + 木の領域をまとめて 1 つの割り当てで確保し、木は根の直後に書く
    (`registration.hierarchyOffsetBytes`)。解放・公開は根と同じ。**根の領域が足りなければ登録失敗**(木がオフでも同じ。§6)。
  - 凍結契約の表の並びは変えず、カリングのシェーダだけが生で読む(共有のローダは変えない)。
  - ロード時に不変条件(§4)を検証し、崩れていればエラーのログを出して木なし(壊れたデータでも描画は続く。読めないチャンクも同じ)。
- **旧 cook**: product の宣言が変わっているので旧版の product はロードされない = 再 cook 必須。形式の版が違う木は「壊れている」扱い(木なし)。
  「木なし」は今の版で木を作らないメッシュ(DAG なし・グループ 0 個)と、検証に落ちたメッシュだけ。

### 2.2 実行時(`CsMeshletHierarchy*` / `CsMeshletCandidateClear` / `CsMeshletCullWork`。MeshletCullPass.cpp `AddHierarchyPasses`)
木を使うのは**クラスタ単位の切り口を判定している場合だけ**: `cullInfoOffsetBytes != 0 && (clusterLodEnabled || ページ化) && 木あり`。
閾値は CullResolvedSlot と同じ実効値(LOD 無効のページ化は 0)。それ以外(LOD 無効の非ページ化 = 離散 LOD の範囲、DAG なし)は
予約範囲をそのまま仕事にする(「予約範囲の葉」= 64 クラスタの塊。判定する範囲 `[0, min(予約総数, 容量))` に入る分だけ積む)。
容量の境目をまたぐインスタンスも予約範囲の葉(展開が範囲内のスロットだけ積む)、範囲の外のインスタンスは何も積まない。

1. **CsInstanceCull / スキャン(順序なしの埋めは不要)**: 今のまま。
2. **CsMeshletHierarchyCountersClear**: 木のカウンタ {葉の数, 仕事の数} を 0 に。
3. **CsMeshletHierarchyTraverse**: **1 グループ(64 スレッド)= 1 インスタンス**。レーン = 段の木の根で、段を丸ごと捨てるかを判定して
   groupshared に置き、残った段の葉(= グループ)を 64 スレッドで手分けして判定する。**内部ノードは読まない**(段の根と葉だけ。
   skip も使わない。v1 の「1 スレッドが前順を skip で辿る」は 1 レーン直列で遅かった)。残った葉を**葉の一覧**(uint2 {インスタンス, 葉})へ
   wave でまとめて追記。捨てる条件(`hierarchyPrune`。モード 2 では捨てない):
   - **細かすぎ**: `ProjectedClusterError(ノードの球, maxParentError) ≤ 閾値`(ProjectedClusterError と同じ式)。
   - **粗すぎ**: `ProjectedClusterErrorLowerBound(ノードの球, minSelfError) > 閾値`(透視は最も遠い点 `距離 + 半径` で割る下限。
     平行投影は距離を使わない)。**ページ化メッシュでは無効**(未常駐の細部の代わりに常駐している粗いクラスタを描く =
     EvaluateClusterCut。粗いクラスタも判定に残す)。
4. **CsMeshletHierarchyArgs(mode 0)**: 展開の起動引数(葉 / 8)、クリアの起動引数(判定する範囲 / 64)、DispatchMesh の引数。
5. **CsMeshletCandidateClear**: 判定する範囲の候補リスト・退避リスト(二相のとき)を空の印にし、ブロックの生存数 {HW, SW} を 0 に。
   後段はこれを ReadWrite で読む(Write にするとクリアがカリングされる)。
6. **CsMeshletHierarchyExpand**: **8 レーン = 葉の一覧の 1 件**。メンバー(または予約範囲の塊)のうちスロットが判定する範囲に入るものを
   **仕事の一覧**(uint2 {インスタンス, クラスタ番号})へ wave でまとめて追記(一覧の容量 = 容量 + インスタンス数)。
7. **CsMeshletHierarchyArgs(mode 1)**: 判定の起動引数(仕事 / 64)。
8. **CsMeshletCullWork**: 仕事 1 件 = 1 スレッド。インスタンスは一覧から(二分探索・slotInstance が不要)。判定は `CullResolvedSlot`
   (CsMeshletCull と共有 = 可視・退避・slotClass・要求 / 使用の印)。結果はそのスロットへ書き、ブロックの生存数を担当(HW / SW)別に
   `InterlockedAdd`。
9. 詰め・相 2 は今のまま(予約範囲を読む。判定しなかったスロットは空の印)。

統計(`stats.Meshlet`): 葉の数と判定した仕事の数(`judged` / `leaves`)。

### 2.3 正しさの根拠
- 捨てる条件は保守的: ノードの球は下の全部の球を包む → 透視の `誤差 / max(距離 − 半径, ε)` はノードの方が大きいか等しく、
  下限 `誤差 / (距離 + 半径)` はノードの方が小さいか等しい(ortho は距離を使わない)。誤差は子の最大 / 最小。
  → ノードの投影誤差 ≤ T なら、下のどのグループの親の誤差も ≤ T。ノードの下限 > T なら、下のどのクラスタの自分の誤差も > T。
- 細かすぎで捨てたグループのメンバーは parentTooCoarse が偽 → 非ページ化の切り口(self ≤ T < parent)にも、ページ化の
  EvaluateClusterCut(描く・要求とも parentTooCoarse が要る)にも入らない = 絵も要求も変わらない。
- 粗すぎで捨てたクラスタは self > T → 非ページ化の切り口に入らない(根のクラスタの葉も同じ = 根が全部粗すぎれば従来も何も描かない)。
- 木は遮蔽・視錐台で枝を切らない(要求は遮蔽の前・二相の退避の契約に触れない)。

## 3. 入れた順
1. データ: cook の木とメンバー一覧・保存・ロードの連結と検証・往復のテスト。
2. 仕事の一覧化(木で切らない = モード 2): カリングの結果が従来とバイト一致(主ビューは並びまで)。
3. 木で切る(モード 1): 0/1/2 で結果が一致。粗すぎの刈り込み(minSelfError・形式の版 2)。走査を 1 グループ 1 インスタンスに。展開を 8 レーンに。
4. 計測(§5)→ 既定オフ。

## 4. 検証
- cook の不変条件(`ValidateMeshletHierarchy`。ロード時とテスト): 大きさ・形式の版・木の数 ≤ 32、段の木の範囲、skip が部分木の次を指す、
  内部ノードの球が子を包み誤差が子の最大 / 最小、葉のメンバーが全クラスタちょうど 1 回、葉の球がメンバーの LOD 球と親の球を包み
  minSelfError ≤ メンバーの lodError、根のクラスタの葉 ⇔ 親の無いクラスタ。ページ化の振り直し後も成り立つ。
- **木の経路を確かに通ったことを必須にする**(検証で木なしに落ちると、壊した版も全部を積む経路で一致してしまう): テストは木のロード成功
  (hierarchyOffsetBytes != 0)・仕事の数 < 予約数(枝が実際に捨てられた)を assert する。壊れたデータは別のテストで「木なし + エラー」を見る。
- 実行時(RendererTests `MeshletVisBufferTest`):
  - `HierarchyCullMatchesFlatCull`: 0/1/2 で主ビュー(順序あり・並びまで)・順序なし・マルチビュー・透視が一致、影マップの深度(HW / SW)がビット一致。
  - `HierarchyCullClearsDeferredListOfUnjudgedSlots`: 判定しないスロットの退避リストも空に戻す。
  - `PagedHierarchyCullMatchesFlatCullAndRequests`: ページ化メッシュ(根だけ常駐)で描く集合・要求 / 使用ページが一致(閾値 1 px と 0)。
    ページ化で粗すぎの刈り込みを有効にすると落ちる。
  - `MeshStreamerGpuTest.HierarchyIsUploadedRightAfterTheRootBlock`、`MeshletCookTest.Hierarchy*`(CPU の走査・検証・ロード・往復)。
- 壊すと落ちること(確認済み): ノードの誤差を子の最小にする / 内部ノードの球を小さくする / 根のクラスタを積まない / 生存数のアトミックを
  Store にする / 候補のクリアを外す / 退避リストのクリアを外す。

## 5. 計測(Venice c01・Profile・`r.Shadow.Meshlet.Occlusion 2`・2 回とも同じ傾向)
| | 従来(0) | 木(1) |
|---|---|---|
| 主ビュー | 判定 0.40 ms | 走査 0.11 + 展開 0.08 + クリア 0.08 + 判定 0.26 + 引数 ≈ **0.55 ms** |
| 影 4 カスケード | 判定 0.445 + 順序なしの埋め 0.17 = 0.615 ms | 走査 0.28 + 展開 0.10 + クリア 0.06 + 判定 0.17 + 引数 ≈ **0.67 ms** |
| カリングの合計 | **2.34 ms** | **2.54 ms** |

判定数: 主ビュー 予約 1.98M → 判定 980k(描画 45.7k)。影 c0..c3 予約 75k / 277k / 722k / 959k → 判定 17k / 51k / 110k / 160k。
- 判定の仕事は確かに減る(影は 1/4〜1/6、主ビューは約半分)が、平らな判定は 1 スロット 0.2 ns 程度(この分布での平均)と速く、
  Venice は 1 インスタンスあたりの予約が 180 スロット程度しかない。インスタンスごとの走査 + 範囲のクリア + 展開の固定費が上回る。
- 主ビューの判定が半分しか減らない理由は**未確認**(理由別の棄却数を取っていない。遮蔽 / 視錐台で落ちるクラスタが木に残るのは一因)。
- 試す価値がある安い改善(未実施): 走査と展開の 1 カーネル化(葉の一覧の往復と引数のパスを省く)、落ちた仕事への空の印の再書き込みを省く。
  CandidateClear の単純な削除は不可(判定しないスロットが未初期化のまま残り、退避リストの古い値を相 2 が復活させる)。
- ノード単位の視錐台 / 遮蔽の刈り込みは、相 2 が LOD・視錐台を再判定しない契約(CsDeferredCull)と、要求 / 使用の印が遮蔽より前という
  契約(MeshStreaming.md)に触れる大きな変更。木の球は LOD 球を包む契約で、描画用の球(風の膨張・スキン)を包む保証は別に要る。

## 6. 既定オフで残るもの
- ロード時の検証(ノード + メンバーに線形)、非ページ化メッシュの GPU バッファへの連結、ページ化メッシュの根の領域への常駐
  (`Align16(16 + 4 × (木の数 + 1)) + 48 × ノード数 + 4 × 全クラスタ数` バイト / メッシュ。DAG のグループが無いメッシュは 0)、
  MeshletCullPass の 6 本のパイプライン。
- 木を cook で省く設定は持たない(「実行時に初めて分かるもの」を増やさない = cook の形は 1 つ。再評価で採用しないと決めたら形式ごと外す)。
