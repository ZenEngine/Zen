# レイトレのヒット面のマテリアルを焼く(RT Surface Bake)

作成: 2026-10-09 / 状態: 設計(未実装)
発端: `UeSceneComparison_Findings.md` F-021(グラフを組んだマテリアルはレイトレで一律に灰色 0.5 になり、GI の照り返しが 2〜3 倍強い)。

## 1. 目的と、目的でないもの

**目的**: レイトレのヒット点(GI のプローブ・RT 反射・パストレーサ・デバッグ表示)が、ラスタと同じマテリアルの
**ベースカラー・発光・粗さ・金属・不透明度**を使えるようにする。GI-1.x のような「ヒット点で大量のレイを撃つ」方式でも、
ヒット点の負荷が「テクスチャを数回読む」で済む形にする。

**目的でないもの**
- ヒット点でマテリアルのコードそのものを評価すること(= 段 B。§9。リファレンス用にパストレーサだけで後で行う)。
- 法線マップをヒット点で読むこと(GI には効きにくい。頂点法線の補間のまま)。
- WPO をレイトレの形に反映すること(§8。既定では入れない)。

## 2. 他エンジンのやり方(公開資料)と、この設計の位置

| やり方 | 例 | 中身 |
|---|---|---|
| 属性を面のキャッシュへ写し、ヒット点はキャッシュを読む | UE5 Lumen の Surface Cache(メッシュごとのカードへ実行時にキャプチャ) | GI の大量のレイ向け |
| ヒット点で(簡略化した)マテリアルを評価する | Battlefield V・Wolfenstein: Youngblood・Control(近似の統一パラメータ)・UE の Hit Lighting | 反射など高品質な用途 |

この設計は前者。違いは「メッシュのカード」ではなく**マテリアルの UV 空間**へ焼く点(§3.1)。

出典: Lumen Technical Details(dev.epicgames.com)/ SIGGRAPH 2022 Advances: Lumen / GDC Vault「Ray Traced Reflections in Wolfenstein」/
GTC 2019「Ray-Traced Reflections in Battlefield V」/ Ray Tracing Gems II ch.46 / UE Ray Tracing Performance Guide。

## 3. 決めたこと

### 3.1 焼く単位 = マテリアル(MI ごと)の UV 空間。メッシュではない
- 焼きは compute で、UV 空間の正方形 [0,1]² のテクセルごとに生成シェーダの `evalSurface` を呼ぶ。UV 空間へのラスタ(メッシュ単位)は要らない。
- ヒット点は、ヒットしたメッシュの UV(UV0。マテリアルが UV1 を主に読むなら UV1。§3.4)で、焼いたテクスチャを **wrap** で引く。
  マテリアル内のタイリング(uv × 整数)はそのまま一致する。整数でないタイリングは、焼きの境界で連続しない近似になる(診断に出す)。
- 同じマテリアルを使う全メッシュで 1 枚を共有する(メモリが MI 数に比例し、メッシュ数・インスタンス数に比例しない)。

### 3.2 焼くのは実行時(GPU)。cook は「焼くためのシェーダ」と「近似になる項の印」を確定させる
- cook ツールには GPU デバイスが無い(全 *CookHost は CPU のみ)。実行時に GPU で焼く前例はインポスタ(`FoliageFeature`)にある。
- cook: 新エントリ `CsMaterialSurfaceBake` の DXIL を、他のエントリと同じく作って product に入れる(実行時に初見の DXIL を作らない)。
  あわせて、グラフが **Time / 頂点色 / ワールド座標 / 法線 / 視線** に依存するかの印を product に入れる(§5)。
- 実行時: `MaterialBindingCache` が binding を作るときに焼く CS を PSO 化し(DXIL はその直後に解放されるため)、
  `RayTracingScene::Update` がシェーディングテーブルを詰めるたびに、そのマテリアルを `RtSurfaceBakeCache`(RenderSystem 所有・
  `paramOffset` 単位 = 全シーン共有)へ要求する。= **RT のシーンが実際に使うマテリアルだけ**を焼く。1 フレームに
  `r.RtSurfaceBake.MaxPerFrame`(既定 8)個まで。焼き上がるまでの間は、今の解析の値(所在 or 灰)を使う。
- RT の読み手がいないフレーム(RT の消費者ゲート。`Docs/Design/RayTracing.md` §1.1。2026-10-13)は `Update` を呼ばない = 要求も焼きも
  無い。読み手が来たフレームから焼き始めるので、開けた直後の数フレームは解析の値で撃つ。閉じている間にブロックが書き換わった
  焼き済みの面も、開けたフレームに上限を超えた分は古い焼きのまま残る(`Stats::staleLastFrame` = Record の後も焼いた版がブロックの
  今の版より古い要求の数)。結果が残る読み手は、表に未焼き・焼き直し待ちの面が残る間(`RayTracingScene::SurfacesPending`)は
  結果を確定しない: 静的 GI ベイクは進めない(`SurfaceBakeSettled`。上限 240 フレーム)、パストレーサは蓄積に残さない
  (上限の後に焼き上がったときも `SurfaceSettleSerial` の変化でやり直す。`RayTracing.md` §1.1)。
- 長く(600 回の Record)要求されないエントリはテクスチャを解放する(レベルを離れた後の常駐を消す)。ゲートで飛ばしたフレームも
  `AdvanceWithoutRequests`(要求 0 件の Record と同じ)で数える。
- 将来、読み込み時の負荷が問題になれば、焼いた結果を cook の product に入れる(cook で GPU を使う方針を決めてから)。

### 3.3 焼き直しのきっかけ
| きっかけ | 検出 | 動作 |
|---|---|---|
| Dynamic Material Instance の値の変更 | ブロックの版(`MaterialSystem::BlockRevision`。登録・`UpdateBlock` で進む) | 書き換えが GPU へ写った(`FlushedRevision` 以下)後のフレームで焼き直す。写る前に焼くと古い値のまま版だけ進むので待つ |
| マテリアルの再 cook(ホットリロード)・ブロックの再利用 | 同じ `paramOffset` に別の焼き PSO / 版の変化 | 焼き直す(焼き直すまで前の結果は見せない) |
| Time を使うマテリアル | cook の印 `SurfaceContextReads.Time` | `r.RtSurfaceBake.TimeRefreshSeconds`(既定 0.5 s)ごとに焼き直す。時刻は描画の view の時刻。0 = 焼き直さない(最初に焼いた時刻の値) |

### 3.4 焼く値とテクスチャ
| テクスチャ | 形式 | 中身 |
|---|---|---|
| A | RGBA8(リニア) | ベースカラー.rgb + 不透明度(Masked のマスク 0/1 / 半透明の alpha)。sRGB 符号化しない = mip を単純平均で作れる(8bit リニアの暗部の段差は GI・反射の用途では見えない) |
| B | RGBA16F | 発光.rgb(シーンの放射輝度の単位。生成シェーダの emissive と同じ)+ 未使用 |
| C | RGBA8 | 粗さ・金属・マテリアル AO |

- 解像度は `r.RtSurfaceBake.Resolution`(既定 128、2 の冪へ切り上げ、1×1 までの mip 付き)。mip は 2×2 平均の CS
  (`Passes/RtSurfaceBakeDownsample`)で 1 段ずつ、3 枚を同じ dispatch で作る(SPD は作業バッファを graph に import するので、
  1 つの graph で何枚も縮める用途に使えない)。GI・反射のヒット点は粗い mip を引く(既存の lod 規約のまま)。
- 1 マテリアル 128² = 約 340 KB(mip 込み)。Venice(MI 279 個)で約 95 MB。**VRAM 予算の仕組みへの計上は未実装**(S4 で Venice の
  実数を見て決める)。
- **未対応**: 焼くときにテクスチャのストリーミングで細かい mip がまだ来ていなければ、粗い mip で焼いたまま焼き直さない
  (焼く解像度に要る mip は 128² 相当なので多くは常駐の mip tail で足りるが、確認していない)。
- UV セットの選択: グラフが UV1 だけを読むなら UV1、それ以外は UV0(両方を読むグラフは UV0 で焼き、診断に出す)。

### 3.5 焼くときの SurfaceContext(中立の値)
- `uv0 = uv1 = テクセルの中心`、微分 = テクセルの大きさ(ミップの選択がテクセルの大きさに合う)。
- `normalWS = (0,0,1)`・`tangentWS = (1,0,0,1)`・`positionWS = 0`・`viewDirWS = (0,0,1)`・`color0 = 1`・`time = 焼いた時刻`。
- 法線マップの出力は捨てる(§1)。

### 3.6 ヒット点の読み手(1 か所)
- `RayTracing.slang` の `RtEvaluateBaseColor` を `RtEvaluateSurface`(ベースカラー・発光・粗さ・金属・不透明度)へ広げ、
  エントリに焼いたテクスチャがあればそれを、無ければ今の解析の値を返す。GI のプローブ(`RtSurfaceLighting`)・RT 反射・
  パストレーサ・デバッグ表示(RTAlbedo)は全部これを通る。
- `RtShadeEntry` を 64B → 80B に広げ、焼いたテクスチャ A / B / C の SRV とフラグを足す(C++ `ShadeEntry` と一致させる)。
- **発光を GI に入れる**: `RtShadeSurfaceDiffuse` の結果に発光を足す(動的 GI 計画 M1 の「発光材」を、焼いた値で実現する)。
- パストレーサは粗さ・金属・発光も焼いた値を読む(今は生成マテリアルが粗さ 0.7 / 金属 0 固定・発光なし)。

### 3.7 RT 反射の計画 D4(所在を 6 件へ)との関係
- D4 は「解析で表せる式」を広げる計画。生成マテリアルは**焼いた値を正**とし、解析の所在は「焼き上がる前」と
  「既定マテリアル(GpuMaterial)」のためだけに残す。D4 の発光・粗さ・金属の所在拡張は、生成マテリアルについては不要になる
  (D4 / 動的 GI 計画 M1-3 の記述をこの設計を参照する形に直す)。
- マスクのレイテスト(`kShadeFlagAlphaTested`)は、焼いた A.a があればそれを使う(解析できないマスクも正しく抜ける)。
  A.a は alphaTestPasses の 0/1 なので、mip 0 を双線形で読んで 0.5 で切る(しきい値は焼く時点で式に入っている)。
  焼けた Masked を含むインスタンスは TLAS で ForceOpaque を外す。

#### 実装(S3)
- `ShadeEntry` / `RtShadeEntry` = 80B(+64 bakedBaseSrv / +68 bakedEmissiveSrv / +72 bakedRoughMetalSrv / +76 予約)。
  `materialFlags` bit10 = 焼いた面あり(`kShadeFlagBaked`)、bit11 = UV1 で引く(グラフが UV1 だけを読むとき)。
- 読み手は `ZnShaders.Scene.RayTracing` の `RtEvaluateBaseColor`(焼いた面があれば優先)/ `RtEvaluateEmissive` /
  `RtEvaluateRoughMetal` / `RtCandidatePassesAlphaTest`。GI と RT 反射は `RtSurfaceLighting`(出射 = albedo × 照明 + 発光)、
  パストレーサは `FetchSurface`(粗さ・金属・発光を焼いた値で上書き。発光はヒットごとに throughput × 発光を足す。
  発光面への光源サンプリングは無い)。デバッグ表示 RTAlbedo は `RtEvaluateBaseColor` を通る。

## 4. データの流れ

```
cook(C#)                                  実行時
 MaterialBake                              MaterialBindingCache(binding 作成 / DMI 世代)
  ├ CsMaterialSurfaceBake の DXIL ──┐        └→ binding.rtSurfaceBakePipeline(PSO 化)+ rtSurfaceContextReads
  └ 印: SurfaceContextReads        │        RayTracingScene::Update(RT の読み手がいるフレーム)
       (Time / VertexColor /       │          └→ RtSurfaceBakeCache::Request(paramOffset 単位。焼けていれば SRV)
        WorldPosition / Normal /   │          └→ RtSurfaceBakeCache::Record: 1 フレーム N 個 A/B/C を焼く → mip
        View / Uv0 / Uv1)          └→ product        └→ (S3)ShadeEntry に SRV → RtEvaluateSurface(GI / 反射 / PT / デバッグ)
```

## 5. 近似になる項(黙って落とさない)
cook の解析で、グラフが次に依存すれば product に印を立て、cook の警告に「RT の焼きでは中立の値で評価される」と出す。
実行時の一覧(`r.RtSurfaceBake.Report`。焼いたマテリアルごとの印と解像度・時刻)は**未実装**。

| 依存 | 焼きでの扱い | Venice での例 |
|---|---|---|
| Time | 焼いた時刻の値(§3.3 の焼き直し) | 灯りの明滅・水の流れ |
| 頂点色 | 1。乗算の項として掛かる形(RayTracing.md §2.1 の解析が `vertexColor` を立てたもの = glTF の取り込みの COLOR_0)は、ヒット点で頂点カラーを掛ける(ベースカラー)/ 焼いた A.a ではなく所在の式で判定する(マスク)。2026-11-01 | Venice の葉・旗(BaseColor.A × 頂点カラー.A) |
| ワールド座標 / 法線 / 視線 | 中立の値 | 雨だれの汚れ(昼は 0)・ガラスのフレネル(Zen に視線ノードが無い = F-020) |
| 整数でないタイリング | 焼きの境界で不連続 | 水(Global Tiling X 1.5) |

## 6. 仕事量と上限
- 1 マテリアル = 128² テクセル = 16,384 回の `evalSurface`。テクスチャの読みが多いマテリアルでも 1 回の dispatch は短い。
  `r.RtSurfaceBake.MaxPerFrame`(既定 8)で 1 フレームの焼きを制限する(まだ焼いていないもの → 書き換え → Time の周期の順)。
  Venice の 279 個は約 35 フレーム。`r.RtSurfaceBake 0` で焼かない(RT は解析の値)。
- 予算超過・焼けなかったもの(DXIL が無い = 旧 product)は警告して、解析の値のまま動く。

## 7. テスト
- **焼きの正しさ**(RendererTests・GPU): 既知のグラフ(テクスチャ × 係数・lerp・pow・Time)を焼き、テクセルの値を CPU の期待値と比べる。
- **読み手の切り替え**: 焼いたマテリアルのヒットで、`RtEvaluateSurface` が焼いた値を返すこと(焼く前は解析の値)。
  RTAlbedo 表示と BaseColor 表示が、UV だけで決まるマテリアルで一致すること(許容誤差つき)。
- **発光が GI に入る**: 発光する面だけで照らした部屋で、プローブの放射照度が 0 でないこと(動的 GI のテストシーンを流用)。
- **DMI の焼き直し**: 値を変えると、焼いた値が変わること。
- わざと壊すと落ちること(焼いた値を使わない・発光を足さない)を確かめる。
- Venice(実機): RTAlbedo とベースカラーの一致、GI を焼いた c04 の日陰の明るさが UE に近づくこと(`UeSceneComparison_Findings.md`)。

## 8. WPO(レイトレの形)
- BLAS は今も将来も既定では**元の形**(WPO を反映しない)。UE も既定は元の形で、メッシュごとの opt-in で BLAS を作り直す。
- 反映が必要になったら、メッシュごとの opt-in(BLAS の refit。スキンと同じ経路)を別の設計で足す。この設計の範囲外。

## 9. 段 B: パストレーサでのマテリアルの評価(後続)
- リファレンス用。生成シェーダのコードをレイトレ側にも出し、ヒット点でマテリアルの番号で分岐して評価する。
- 焼いた値(段 A)との差を、同じ視点で測れるようにする(UE 比較のツールを流用)。段 A の完了後に別の設計書で扱う。

## 10. 段取り
| 段 | 内容 | 終わりの条件 |
|---|---|---|
| S1 | cook: `MaterialSurfaceBake.slang`(ZnShaders/Shading)のテンプレートと `CsMaterialSurfaceBake` のエントリ・product への DXIL と印 | 全マテリアルの再 cook が通る。印のテスト |
| S2 | 実行時: `RtSurfaceBakeCache`(要求・焼き・mip・DMI の焼き直し・Time の再焼き・1 フレームの上限) | 焼きの正しさのテスト(`RtSurfaceBakeCacheTest`) |
| S3 | 読み手: `RtShadeEntry` 80B・`RtEvaluate*`・GI へ発光・パストレーサ | 読み手・発光のテスト(`RayTracingRenderTest.Baked*` / `RtSurfaceBakeGi`)。既存の RT/GI テストが通る |
| S4 | Venice で確かめる・D4 / 動的 GI 計画 M1-3 の記述を更新 | Findings に結果 |

### 実装状況(2026-10-09)
- S1〜S3 済み。テスト: `MaterialCookerTests.Cook_BakesSurfaceBakeShader_AndRecordsContextReads`(C#)、`RtSurfaceBakeCacheTest`(焼き・mip・
  書き換え後の焼き直し・Time の周期・上限)、`RayTracingRenderTest.BakedSurface*`(RTAlbedo とマスクが焼いた値へ切り替わる)、
  `RtSurfaceBakeGi`(光源の無い部屋で、焼いた発光だけで天井が照らされる)。それぞれ実装を壊すと落ちることを確かめた。
- S4 のうち Venice での確認は済み(`UeSceneComparison_Findings.md` の S4): RTAlbedo は実際の色になったが、c04 の GI は 1 割しか下がらず
  明るすぎの主因は別(GI のエネルギーの大きさを切り分ける)。
- 未: D4 / 動的 GI 計画 M1-3 の記述の更新、VRAM 予算への計上、`r.RtSurfaceBake.Report`、ストリーミングで細かい mip が届いた後の焼き直し、
  パストレーサの発光面への光源サンプリング(小さく明るい発光面はノイズが多い)。
