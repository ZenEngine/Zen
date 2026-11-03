# メッシュレット影の Masked 対応(マテリアルごとの影ラスタ)

状態: 第 1 段(ビン方式・HW)と第 2 段(不透明の SW ラスタ。既定 Off)実装済み・未コミット(2026-10-10)。第 3 段(Masked の SW)は見送り(§3.7)。関連: `Foliage.md` §41・§98(予定として記載済み)、`MeshletRevision.md` B2(バケット × 可視リスト全域の dispatch)、
`VisBufferRasterMask.slang`(主ビューの Masked の凍結契約)。

## 1. 背景と目的

- 今のメッシュレット影は深度だけの共有 MS(`MeshletShadowRaster.slang` / `MsMeshletShadowRaster`、PS 無し)で、マスクを評価できない。
  そのため Masked のスロットを 1 つでも含むインスタンスは、影だけ**インスタンスごと**従来経路に落ちる
  (CPU: `MeshFeature.cpp` `MeshletShadowPathSupported`、GPU: カリングの `excludeFlagsMask = kMeshletInstanceFlagHasMasked`
  ― `CascadedShadowRenderer.cpp:683`・`LocalShadowRenderer.cpp:92`)。
- 従来経路の影の packet には、カスケードごとのカリングも LOD も無い(`ShadowDrawSupport.cpp` `ExecuteShadowPackets` は全部描く)。
- 実測(UE の Venice を写したレベル、1080p、RTX 3070、2026-10-09): GPU 43 ms のうち影 35 ms(カスケード 4 枚)。影を切ると 7.5 ms。
  `r.Shadow.Meshlet 0`(全部従来経路)で影 76 ms・CPU の描画 57 ms = 従来経路の影の packet が重さの主因。
- 目的: Masked のスロットの影もメッシュレット経路(GPU のカリング・LOD)で描く。主ビューと同じ「バケットごとのマテリアル専用ラスタ」を
  影に広げる(`Foliage.md` §98 の予定どおり)。

## 2. 主ビューの今の仕組み(前提)

- 各スロットの `bucketWord`(`MeshletGpuScene.slang:225`): bit0-23 = バケット番号、bit24 = Masked、bit25 = TwoSided。
- `MeshletScene::AcquireBucket`(`MeshletScene.cpp:821`)= バケットの同一性は「リゾルブ PSO × 両面」。`_maskedRasterBuckets[i]` = マスクラスタ PSO。
- `VisBufferPass::AddPass` が opaque → 両面 → Masked のバケットごとに**同じ間接引数(可視リスト全域)**で `DispatchMeshIndirect`。
  `MsVisBufferRasterMasked` は自分のバケット以外のスロットを 0 三角形にする。opaque の MS は Masked のスロットを飛ばす。
- マスク評価 PS = cook 産 `VisBufferMaskPixelStage<M>`(`alphaTestPasses` で discard、payload を返す)。varyings は凍結契約
  (`VisBufferMaskVertex` / `VisBufferMaskPrimitive`)。

## 3. 設計

### 3.0 データの置き場(GPU のデータを増やさない)

「この面の影を誰が描くか」の印をどこに持つかの検討。

| 置き場 | 大きさ・制約 | 判断 |
|---|---|---|
| インスタンスレコード(80B。`MaterialObjectContext.md` §58、`kMeshletInstanceStrideBytes`) | 空きバイト無し・`flags` は bit0..7 が印、8..15 が距離フェード、16..31 が風のスケールで空きビット無し(`MeshStreaming.md` §5.3、`GeometryArena.md` §33)。レコードは cook 済みリゾルブ DXIL と共有の凍結契約で、CPU(`MeshletScene`)と GPU(植生の散布 CS)の両方が書く(書き手の網羅は未確認。`GeometryArena.md` §33 の「書き手 5 つ」は旧 128B レコードの SRV 欄の記述) | 使わない。広げると全インスタンス × 16B(Venice 4.4 万個で約 0.7MB)とカリングの読み込みが増え、全マテリアルの再 cook と書き手全員の移行が要る |
| インスタンスごとの並列配列(`GameTime.md` §4.1 の逃げ道) | 4B × インスタンス数 + カリングで 1 回多く読む | 使わない(下の置き場で足りる) |
| **スロット表**(8B/要素 `{paramOffset, bucketWord}`。bit24 = Masked が既にある) | 容量の追加 0B。読み込みは、両面のバケットがあるシーンでは影の共有 MS が既に読んでいる(`MeshletShadowRaster.slang:103`)。片面だけのシーンでは Masked の判定のために新しく 1 回読む(Masked のバケットが無いシーンは読まない = `hasMaskedBuckets`) | **使う** |
| バケットの並列配列(CPU 側。`MeshletScene` の `_maskedRasterBuckets` と並べる) | PSO ハンドル 8B × バケット数(数十) | 使う(影用 PSO) |

増えるのは cook の成果物(Masked のマテリアル 1 個につき影用 PS 1 本の DXIL)だけ。これも 3.2 の再利用案が通れば 0。

### 3.1 分担の単位 = スロット(サブメッシュ)

3.0 のとおり、インスタンス単位の除外をやめ、既にスロット表にある Masked ビットで**スロット単位**に分担する。

| スロット | メッシュレット影 | 従来経路の影の packet |
|---|---|---|
| 不透明 | 共有 MS(今どおり) | 出さない |
| Masked・影用マスク PSO あり | バケットごとの Masked 影 MS + cook 産 PS | 出さない |
| Masked・影用マスク PSO なし(古い cook など) | 描かない(共有 MS も飛ばす) | そのサブメッシュだけ出す(今の HonorMasked) |

- CPU(`MeshFeature::CollectDrawPackets`)と GPU(バケットの影 PSO の有無)を一致させるため、**影用 PSO の有無をバケットの同一性に含める**
  (3.3)。同じソースハッシュでも cook の新旧で影 PS の有無が違いうる(`SourceHash` は生成ソースのハッシュで、追加チャンクの有無や
  CacheStamp を含まない = `MaterialBake.cs:439`。Codex レビュー 1 巡目の指摘)。
- この分担表は **CPU 登録のインスタンス**(`MeshFeature` 経由)に限る。GPU 生成の範囲(植生 `FoliageFeature` → `AcquireGpuInstanceRange`、
  インポスタ)には従来経路の対が無い = 今は Masked の影が出ていない(HasMasked の除外で消えている。既存の欠落)。この変更で CSM・スポットは
  影用 PSO があれば描かれるようになる。影用 PSO が無い / ポイントライトの場合は今どおり描かれない(3.5)。
- カリングの `excludeFlagsMask`(HasMasked)は CSM・スポット・ポイントのすべてで外す。`kMeshletInstanceFlagHasMasked` はビットを残し、
  意味を「Masked のスロットを含む」(情報)に戻す(Foliage の段単位化の議論 `Foliage.md:97` は別件)。
- インスタンスの残り(WPO = `usesVertexStage`)は今どおりインスタンスごと従来経路(`MeshletPathSupported` で除外)。

### 3.2 cook(凍結契約に PS を 1 本足す)

- `VisBufferRasterMask.slang` に `MeshletShadowMaskPixelStage<M>(VisBufferMaskVertex, VisBufferMaskPrimitive)` を足す。
  戻り値なし(深度だけ)、`alphaTestPasses` が偽なら discard。距離フェード(`FoliageFadeDiscard`)は**しない**
  (不透明の影の MS もフェードしない = 影はフェードの対象外で揃える)。
- varyings は主ビューと同じ構造体を使う(新しい凍結契約を増やさない)。payload は 0 を入れる(使わない)。
- **再利用案(先に試す)**: 新しい PS を cook せず、主ビューのマスク PS(`VisBufferMaskPixelStage`。payload を SV_Target0 に返す)を
  色ターゲット無しの PSO にそのまま付ける。D3D12 で PS の出力先が無いのは不正ではない(書き込みが捨てられる)はずだが、
  デバッグレイヤ / GBV が警告を出すかは**未確認**。採用の条件 = PSO の生成が成功し有効なハンドルが返る(`CreateMeshPipeline` は失敗で無効を返す)・
  デバッグレイヤと GBV の警告が無い・従来経路へ倒れずに深度が書かれる(テストで確認)。満たさなければ下の新しい PS を cook する。
  単一の GPU / ドライバで確かめた結果なので、他の環境での挙動は保証しない(RenderChecks の gpu-validation で継続して見る)。
  - 再利用する PS はマスク評価の後に必ず `FoliageFadeDiscard(primitive.fade, …)` を呼ぶ(`VisBufferRasterMask.slang:79`)。
    影はフェードの対象外にするので、影の Masked MS は **`primitive.fade = 0` を必ず出す**(閾値 0 = 棄却しない。`FoliageFade.slang`)。
    非ゼロのフェード値を持つ植生でも影の被覆が変わらないことをテストする。
- `MaterialBake.cs`: Masked のマテリアルに `PsMaterialMeshletShadowMask` を足して cook する(主ビューのマスク PS と並べる)。
  モジュールが `ZnShaders` 配下なので CacheStamp で全マテリアルが再 cook される。
- ポイントライトの距離マップ用の Masked 版 PS は**今回は作らない**(3.5)。

### 3.3 PSO

- `MaterialVertexPath::MeshletShadowMask` を足す(メッシュ PSO)。MS = `Passes.MeshletShadowRaster` / `MsMeshletShadowRasterMasked`、
  PS = 3.2 の cook 産。ステートは `MeshletShadowPass` の深度 PSO と**完全一致**(標準 Z Less・depth clip off・バイアス 32 / 2.5・
  `ApplyShadowCulling` の片面 / 両面・色ターゲット無し・D32)。バイアスや面の扱いがずれるとマスク面だけアクネが出る。
- `MaterialBindingCache` が `binding.meshletShadowMaskPipeline` を作る(主ビューの `visBufferMaskPipeline` と同じ条件 + cook 産 PS がある)。
- `MeshletScene` のバケットに影用 PSO の並列配列 `_maskedShadowBuckets` を足す(`AcquireBucket` が受け取る)。
  バケットの同一性は「リゾルブ PSO × 両面 × **影用 PSO の有無**」にする(3.1。今の `AcquireBucket` は一致したバケットの並列配列を
  上書きする = 新旧 cook が混ざると後から来た方で影の担当が変わってしまう)。CPU 側は binding の影用 PSO の有無で packet を出す/出さないを決め、
  GPU 側はスロットのバケットの影 PSO の有無で描く/描かないを決める = 同じ値から決まる。

### 3.4 シェーダとディスパッチ

- `MsMeshletShadowRaster`(共有): Masked のスロットを飛ばす(`MeshletSlotIsMasked`。`hasMaskedBuckets` を定数に足す。
  主ビューの opaque MS と同じ形)。
- `MsMeshletShadowRasterMasked`(新): `MsVisBufferRasterMasked` と同じバケット一致の判定、頂点は共有 MS と同じ変換
  (風 `ApplyFoliageWind`、カスケードのフィットバッファ `TransformToLightClip`、鏡映は添字の入れ替え)、
  出力は `VisBufferMaskVertex` / `VisBufferMaskPrimitive`。インポスタの頂点変換は共有の影 MS に合わせて**しない**。
- **ビン分け**(`Passes/MeshletShadowBin.slang`・`MeshletShadowPass::AddBinPasses`): 影ビューのカリングの後、raster パスの前に
  Prepare(カウンタ 0・起動引数)→ Classify(可視クラスタごとに Masked のビンを数える)→ Reserve(ビンの区画 {offset, count} と
  ビンごとの DispatchMesh 引数)→ Scatter(区画へ可視リストの slot を書く)の数え上げソートを積む。ビン = バケット × 2 + ラスタの種類
  (0 = HW / 1 = SW の枠。今は常に 0 個)。並びはアトミックで不定だが、深度だけ(Less)の影は描く順で結果が変わらない。
  - 起動の形は参照資料と同じ「一度分類し、各ビンは自分のクラスタだけを起動する」(GDC2024 Wihlidal「Nanite GPU Driven Materials」p38-42
    の raster bin、REAC2025 Capcom スライド 27-31・62 の影のバケット)。0 個のビンは 0 グループ = wave を立てない。
  - 当初は「バケットごとに可視リスト全体を再起動」で実装したが、影はカスケード数だけ起動が掛け算になり、Venice c01 で影が悪化した
    (34.8 → 41.9 ms。LOD 誤差 0)。ビン方式で 33.4 ms(ビン分け 0.57 ms 込み)。
- `MeshletShadowPass::Dispatch` は深度と距離で共有されている(`ExecuteDepth` / `ExecuteDistance`)。Masked のビンの起動は
  **深度の経路だけ**(`ExecuteDepth` と相 2 の `AddDepthAppendPass`。相 2 は追記領域 [n1, n1+n2) を別にビン分けする)に入れる。
  距離の経路は「共有 MS が Masked のスロットを飛ばす」だけを適用する(3.5)。不透明 → 両面 → 影 PSO のあるバケットのビンの順。
- カスケードのフィット(真 SDSM)・GPU フィット(`CascadedShadowRenderer.cpp:427` 側)の両経路で同じ定数を渡す。

### 3.5 ポイントライト(距離マップ)

- 共有の距離 MS も Masked のスロットを飛ばす(3.4 と同じ定数)。
- Masked のサブメッシュは今どおり従来経路の `ShadowDistance` リスト(マスク discard + 距離 PS)で描く。そのため `MeshFeature` は、
  メッシュレット影の対象のインスタンスでも Masked / WPO のサブメッシュの `MeshShadowDistanceMasked` を出し続ける
  (今は `!shadowByMeshletPath` の内側にあるので外へ出す)。
- GPU 生成の範囲の Masked はポイントライトでは今どおり影が出ない(従来経路の対が無い。3.1)。
- 後で Masked の距離 PS を cook すれば、ここもバケットに乗る(今回の範囲外)。

### 3.6 費用の見込みと危険

- 深度ビューごとの起動 = (1 + 両面の dispatch の有無) × 可視クラスタ数 + 各ビンの要素数(Masked のクラスタの数だけ)+ ビン分けの 4 パス。
  ビンの数だけ空の DispatchMesh(0 グループ)のコマンドが残る(空 dispatch の固定費は Wihlidal p114-115 で 1 本 0.1〜1.2µs)。
- 実測(Venice c01・1080p・RTX 3070・Profile。影 4 カスケードの GPU 時間):

  | 条件 | Masked は従来経路(変更前) | 全体を再起動 | ビン方式 |
  |---|---|---|---|
  | LOD 誤差 0(既定) | 34.8 ms | 41.9 ms | 33.4 ms(ビン分け 0.57) |
  | LOD 誤差 1 px | 21.0 ms | 12.5 ms | 9.9 ms(ビン分け 0.26) |

- 影のメッシュレットの LOD 誤差(`r.Shadow.Meshlet.LodPixelError`)の既定は 2026-10-10 に 0 → 1(1 影テクセル。主ビューの 1 px と同じ基準)へ変えた。
  2026-11-03 に 1 → 2(基準 =「影の LOD の差が主ビューで許している LOD の差の 10% 以下」。`MeshletCookQuality.md` §74・§75)。
  `r.Shadow.Meshlet.LodPixelError.Masked` は既定 0(= 同じ値)なので、葉の影も 2 になる(§48 で葉だけ T 2 を推奨していたのと一致)。
  0 = 最も細かい形に固定(切り分け用)。
- 主ビューのマスク PS を色ターゲット無しの PSO に付けると、D3D12 のデバッグレイヤが PSO 作成時に警告を出す(「PS が RT 0 を期待しているが
  何もバインドされない。書き込みは捨てられるので問題ない」)。§3.2 の採用条件(警告が無い)を満たさない = 影専用の PS を cook するか
  この 1 件を理由付きで抑止するかは未決(ユーザー判断)。

### 3.7 次の段(計画。ユーザー決定 2026-10-10)

1. ビン方式(済み)。ビンは最初から「バケット × HW/SW」の形。
2. 影の SW ラスタ(不透明。32bit アトミックの深度)を作り、HW と測り比べる(参照: REAC2025 Capcom スライド 32・62 は影の SW を不透明だけで持つ)。
   **済み(既定 Off)**: `Passes/MeshletShadowSwRaster.slang`・`MeshletShadowPass::AddSwRasterPasses`・`r.Shadow.Meshlet.SwRaster` /
   `r.Shadow.Meshlet.SwPixelThreshold`(既定 8 シャドウテクセル)。CSM の正射影だけ(スポットは HW のまま)。
   - 振り分けはカリングの既存のハイブリッド分類(投影半径 < しきい値 = SW。Masked は常に HW。可視リストを [HW][SW] の 2 区画に詰める)。
     一括カリング(AddMultiViewPasses)はハイブリッド分類に非対応なので、SW を有効にするとカスケードごとのカリングになる。履歴二相(mode 1)とは併用しない。
   - SW は 32bit の最小値アトミック(asuint(深度))で深度だけを書き、raster パスの先頭の全画面パス(SV_Depth・Less)で影マップへ合成する。
     面の向き(影のライト基底は右手系 = 主ビューと同じく表は符号付き面積が負)・top-left 規則・D32 の深度バイアス(32 × 2^(最大 z の指数 − 23) + 2.5 × 最大傾き)は
     HW の PSO と同じにする。テスト `MeshletShadowSwRasterMatchesHw`(起伏グリッド・通常/鏡映/両面で被覆が完全一致・深度差 < 2e-5)。
   - **全部を SW にするのは不可**: 近いカスケードの大きい三角形を compute で塗ると c01 で SW だけで 1313 ms(1 フレーム)。SW は小さいクラスタだけ。
   - 実測(Venice・1080p・RTX 3070・Profile。GPU 全体):

     | 条件 | HW だけ | HW+SW 4 | HW+SW 8 | HW+SW 16 |
     |---|---|---|---|---|
     | c01・LOD 誤差 1 px | 18.8 ms | 19.2 | 18.9 | 18.4 |
     | c01・LOD 誤差 0 | 43.6 ms | — | 37.0 | — |
     | c03・LOD 誤差 1 px | 26.3 ms | — | 25.9 | 25.6 |

     三角形が極端に小さい(LOD 0)ときは SW が効く(−6.6 ms)が、影の LOD を 1 px にすると上積みは 0.4〜0.7 ms(2〜3%)。
3. **見送り(2026-10-10 の実測で判断)**: Masked の SW ラスタ(マテリアルごとのマスク評価 CS、UV 微分はエッジ式。Wihlidal p45-49)。
   2 の判断基準(SW が明確に速い)を、影の LOD が適切な条件で満たさない。2026-07-16 の「カプコン型の実用主義」方針のまま。
   影の残りの時間(c01 で 10 ms 前後)の内訳と、静的な影の使い回しを次に調べる。

## 4. 検証

- GPU テスト(RendererTests): Masked のテスト材の板の影をメッシュレット経路で描き、
  - (a) 落とした部分に影が無い、(b) 不透明の部分に影がある、(c) 共有 MS が Masked のスロットを飛ばしている
    (Masked のバケットの dispatch を止めると Masked の部分の影が消える)。
  - 受け渡しの検査: マスクが uv0 だけでなく**パラメータ(paramOffset / materialBufferSrv)・時刻・color0・uv1・positionWS**で変わる
    テスト材を使う(`TestHalfMaskParams` は uv0.x しか読まないので受け渡しの破損を検出できない)。
  - 二重提出の検査: 深度は Less なので同じ深さの二重描画は画像に出ない → `MeshFeature` の影 packet の数(スロット別)を数える
    (メッシュレット影の対象で Masked・影 PSO あり = 0、影 PSO なし = そのサブメッシュの分だけ)。
  - 新旧 cook の混在: 同じソースで影 PSO の有無が違う binding を、登録順を入れ替えて 2 通り置き、バケットが分かれて欠落も二重も無いこと。
  - 経路別: 相 2(相 1 で隠れ・相 2 で復活する配置)、GPU フィット(`r.Shadow.SDSM.Gpu`)、スポット、ポイントの距離マップ
    (Masked の部分が従来経路で描かれる)をそれぞれ通す。
  - わざと壊すと落ちること(共有 MS の飛ばしを外す → (a)、バケット同一性から影 PSO の有無を外す → 混在テスト)を確認する。
- 既存: `MeshletShadow*` / `CascadedShadow*` / `LocalShadow*` のテスト、`.\Verify.ps1`、`.\Verify.ps1 -SkipTests -RenderChecks`
  (gpu-validation シナリオを含む)。
- 実測: Venice の 4 カメラで影の GPU 時間と CPU の Render を測り直す(性能比較の手順は `UeSceneComparison_Findings.md`)。
