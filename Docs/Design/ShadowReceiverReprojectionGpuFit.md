# 受光面の再投影カリングを GPU フィット SDSM で動かす

状態: 実装済み(2026-10-10)。**2026-10-13 に既定を 2 にした**(深度に無い受光面の印 = §7 を足し、0 と 2 の同値を RenderCheck と
Venice の全視点・カメラの移動で確かめた = §8)。

## 1. 目的
影のカスケードのカリング「受光面の再投影」(`r.Shadow.Meshlet.Occlusion 2`。GDC 2026 Anvil p.48・REAC 2025 Capcom p.53〜60:
今フレームのシーン深度 = 見えている受光面をカスケードのライト空間へ投影し、その footprint の受光面の最遠より奥のキャスターを描かない)を、
既定の GPU フィット SDSM(`r.Shadow.SDSM 1` + `r.Shadow.SDSM.Gpu 1`)でも使えるようにする。

## 2. 変更前の状態(2026-10-10 にコードで確認。この変更で §3 のとおり直した)
- GPU フィットではカスケードの行列が GPU のフィットバッファ(`ShadowCascadeFit.slang`。カスケードごとに 256B、+0 に viewProj の列 4 本)にしか無い。
- `CascadedShadowRenderer::RenderCascades` の GPU フィットの分岐は「履歴二相 / 受光面再投影とも非対応(行列が CPU に無い)」として、
  `AddReceiverHzbPasses` を呼ばず `BuildCascadeCullView(..., fitBuffer, nullptr)`。
- `AddReceiverHzbPasses` は CPU で `reproj = cascadeViewProj × invMainViewProj` を合成して定数で渡す(`ShadowReceiverHzb.slang` の `CsReceiverScatter`)。
- カリングの遮蔽判定 `IsOccludedByHzb`(`MeshletCull.slang`)は `gMeshletCull.prevViewProj`(受光面再投影では今フレームのカスケード行列)で
  球を投影する(`ComputeHzbProbeOrtho`)。フラスタム平面と lodScale は既にフィットバッファから読む(`cascadeFitSrv`)。
- 実測(Venice c01・CPU フィット):受光面再投影で影の三角形 3,097 万 → 1,168 万(−62%)、ShadowCascade 8.85 → 3.66 ms、
  GPU 全体 18.35 → 13.3〜13.8 ms。画像は遮蔽なしと差がぶれの範囲(水面の揺らぎだけ)。

## 3. 方針
1. **散布**(`CsReceiverScatter`): フィットモード(定数 `cascadeFitSrv != 0xFFFFFFFF`)では、`reprojMatrix[0]` に `invMainViewProj` を入れ、
   シェーダで world = (invMainViewProj × ndc) / w → カスケード clip = 列0·x + 列1·y + 列2·z + 列3(フィットバッファ。影のラスタ
   `MeshletShadowRaster.slang` の `TransformToLightClip` と同じ読み方)。ortho なので clip.w = 1。それ以外の処理(範囲外・InterlockedMax)は同じ。
   定数は既存のパディング 1 つを `cascadeFitSrv` にする(サイズ不変)。カスケード数はフィットの 4 固定。
2. **遮蔽判定**(`IsOccludedByHzb`): `occlusionOrtho && cascadeFitSrv 有効` のとき、プローブの行列をフィットバッファの列 4 本から作る
   (`transpose(float4x4(col0, col1, col2, col3))` = `mul(M, p)` が列の線形結合と一致)。それ以外は従来どおり `prevViewProj`。
3. **C++**: GPU フィットの分岐で `occlusionReproject` なら `AddReceiverHzbPasses(graph, meshlet, 4, /*cpuViewProj*/ nullptr, fitBuffer)` を
   積み(フィットバッファを SrvCompute で読む宣言 = フィット CS → 散布の依存を RG が張る)、`BuildCascadeCullView(..., fitBuffer, &receivers)`。
   async のスコープも同じ(散布・SPD・カリングを compute キューへ)。マルチビュー融合はそのまま使える(受光面再投影は単相)。
4. 履歴二相(mode 1)は GPU フィットでは引き続き非対応(前フレームの行列の対を CPU で持つ作りのため)。今回の対象外。
5. **キャスターの位置は今フレームの変換で判定する**(Codex 設計レビュー 1 巡目の [重大]。CPU フィットの mode 2 にもあった不具合)。
   遮蔽判定は履歴二相のために前フレームの変換(`TransformPointPrev` と前フレームのスケール)で球を作っていたが、受光面の再投影の HZB は
   **今フレーム**の受光面なので、動くキャスターが「受光面の奥」から「受光面の手前」へ動いたフレームに旧位置で判定して影が消える(単相なので救済も無い)。
   カリングの定数に `occlusionCurrentFrame`(パディング 1 つ)を足し、立っているときはインスタンス段・クラスタ段とも今フレームの中心・半径を使う。
   フィットバッファの行列を使うのも `occlusionCurrentFrame` のときだけにする(履歴二相の前フレーム行列と取り違えない)。

## 4. 正しさ
- 散布とカリングが同じフレーム・同じフィットバッファの行列を使う(どちらも同じグラフでフィット CS の後に読む)ので、CPU フィット版と同じ判定になる。
- フィット CS は同じフレームのシーン深度から行列を作る。受光面の散布も同じシーン深度 = 行列と受光面がずれない。
- 深度に無い受光面(半透明・水面・粒・髪)は、散布の前に同じ格子へ印す(§7。2026-10-13)。印す前は、それらにだけ影を落とす
  キャスターが消えていた(水面は底が深度にあれば底の判定で残ることが多いが、保証は無かった)。

## 5. 検証
- テスト 1(フィットの読み方): 光を傾けた非対称な配置(受光面は画面の半分だけ・キャスターは中心から外す)で、
  「CPU 定数の受光面再投影」と「フィットバッファ(手作り。カスケード 1 の区画 = +256 に正しい行列、カスケード 0 の区画には別の行列)」の
  生存クラスタ数と可視リストが一致し、期待値(受光面の手前のキャスターだけ残る)とも一致すること。散布側・プローブ側の読み方を
  それぞれ壊す(転置・区画の取り違え)と落ちることを確認する。
- テスト 2(動くキャスター): 前フレームは受光面の奥・今フレームは受光面の手前へ動いたキャスターが、受光面の再投影で残ること
  (前フレームの位置で判定すると消える = 修正前は落ちる)。
- 実フィット CS と async の経路は Venice の実行(三角形数が CPU フィット版とほぼ一致)と RenderChecks で確かめる(単体テストでは手作りバッファ)。
- Venice c01: GPU フィットで Occlusion 0 / 2 の三角形数・時間・画像。CPU フィット版と三角形数がほぼ一致すること。
- 既定を 2 にするかは、別のカメラ・動かしたときの見た目を確かめてから(ユーザー判断)。

## 6. 結果(2026-10-10)
- テスト(`MeshletVisBufferTest`):
  - `ShadowReceiverReprojectionReadsGpuFitCascade`: 傾けた光と軸に沿った光の 2 通りで、GPU フィットの経路(単一ビュー・一括カリング)が CPU の行列の経路と
    残るキャスターの集合まで一致。軸に沿った光では B と D だけが残る。
  - `ShadowReceiverReprojectionUsesCurrentCasterPosition`: 前フレームの位置では消え、今フレームの位置(単一ビュー・一括カリング)では残る。
  - わざと壊して落ちることを確認: プローブの転置 / プローブの区画 / 散布の区画 / 散布の x と y の取り違え / 前フレームの位置。
  - 検出できないもの: 本番のビュー組み立て(`CascadedShadowRenderer::BuildCascadeCullView`。非公開)で `occlusionCurrentFrame` を立て忘れること。
- Venice c01(1080p・RTX 3070・Profile・GPU フィット SDSM・2 巡):

  | | 影の三角形(4 カスケード) | ShadowCascade | GPU 全体(Graphics) |
  |---|---|---|---|
  | Occlusion 0 | 3,097 万 | 9.25 / 9.22 ms | 19.33 / 18.82 ms |
  | Occlusion 2 | 1,168 万(−62%) | 3.79 / 3.81 ms | 14.43 / 13.49 ms |

  三角形数は CPU フィット + Occlusion 2 と一致。画像は Occlusion 0 同士のぶれ(平均差 2.64)と同じ程度(2.55)で、差は水面の揺らぎだけ。

## 7. 深度に無い受光面の印(2026-10-13)

### 7.1 問題
受光面の格子は**シーン深度**(G-Buffer の深度)から作る。シーン深度に無いのに CSM を読む受光面(コードで確認):
| 受光面 | CSM を読む所 | 深度に入る時期 |
|---|---|---|
| 半透明メッシュ | `ForwardLighting.slang`(`ForwardSurfaceRadiance`) | 入らない(深度を書かない) |
| 水面(海・川・水のマテリアル) | `WaterMaterial.slang`(`ShadeWater`) | 水パス(影の後)で書く |
| 粒(エフェクト) | `ForwardLighting.slang`(`ForwardDiffuseIrradiance`。スプライト / 粒ごとの照明) | 入らない |
| 髪(ストランド) | `HairLighting.slang`(`EvaluateDirectionalLight`) | Hair ノード(影の後) |
| 体積霧 | `VolumetricFog.slang` | 面を持たない |
これらにだけ影を落とすキャスター(例: 画面の外の上空の物が、海面やガラスに落とす影)は「footprint に受光面が無い」で消え、影が欠ける。

### 7.2 方針(公開資料の VSM と同じ考え: 受光面の画素から要求を印し、半透明の受光面は別の経路で印す)
散布(`CsReceiverScatter`)と**同じ格子・同じ規約**(最遠 z の `InterlockedMax`)で、散布の前に印す。印は「その点に受光面がある」だけを
足すので、余分に印しても影は欠けない(カリングが減るだけ)。
1. **半透明・水面 = 面そのものをラスタ**(正確): `MeshFeature` が半透明・水のサブメッシュを新しい draw list `DrawListTags::ShadowReceiver`
   へ洗い済み packet(PSO 無効・push 定数と b1 = 主ビューは本番と同じ)で出す。`sortKey` = 頂点の経路(`ShadowReceiverPacketKind`):
   - `Mesh`: 頂点バッファの位置 × gModel(`ShadowReceiverHzb.slang` の `VsReceiverMarkMesh`)。半透明・海(変位は頂点生成 CS が頂点バッファへ
     書き済み)・水のマテリアル。
   - `WaterDisplaced`: 水の VS が頂点を変位させる川(`MeshMaterialBinding::waterVertexDisplacement`。RiverFeature が立てる)。水パスと
     **同じ変位の関数**(`RiverForward.slang` の `RiverWaterVertex`)で位置を出す `VsRiverReceiverMark`。
   - **WPO を持つマテリアル**(cook 産の頂点ステージ `VsMaterial`。半透明・水): `MaterialBindingCache` が binding を作るときに、その生成 VS と
     `PsReceiverMarkMaterial`(入力 `MeshVsOut`)を組んだマテリアルごとの印の PSO(`MaterialVertexPath::ShadowReceiverMark`。
     `MeshMaterialBinding::shadowReceiverMarkPipeline`)を作り、packet がそれを運ぶ = 印も変位後の面になる(DXIL は PSO 化の後に
     解放されるので binding 構築時に作る。Masked の影 PSO と同じ規約)。
   PS(`PsReceiverMark` / `PsReceiverMarkMaterial`)はシーン深度に read-only で GreaterEqual テスト(不透明に隠れた画素は印さない。
   `[earlydepthstencil]`)し、画素のワールド位置を全カスケードへ投影して印す。cull しない(表裏とも受光面になりうる。余分は保守側)。
2. **粒・髪 = 境界箱**(保守的): CPU は面を持たないので、主ビューの視錐台と交わる世界の境界箱(粒 = `EffectDesc` の境界箱 × localToWorld、
   髪 = グルームの境界球を包む箱)を `CsReceiverMarkBounds` で印す。平行投影なので箱の中の点は 8 隅を投影した矩形に落ち、z は 8 隅の
   最大以下 = 矩形の全テクセルへ箱の最遠 z を印せば欠けない。粒の境界箱は作者が決めた値なので、粒がはみ出せば印も漏れる。
3. **体積霧は印さない**(`overnight_decisions.md`。印すと霧の届く範囲の全部が受光面になりカリングの効果が消える)。霧の光芒のうち、
   見えている面に影を落とさないキャスターが作る影の筋は消えうる(§8 で 0 と 2 の差を測る)。
- **受光面を影の参照の届く距離だけ広げる**(`r.Shadow.Meshlet.Occlusion.ReceiverReachTexels`。既定 5 影テクセル): 影の参照は受光点そのもの
  ではなく、法線オフセット(1.5 影テクセル)だけずらした点のまわりを PCF のタップ(半径 2)+ 比較の双線形(1)で読む = 受光点から横へ
  約 4.5 影テクセル届く。受光点のテクセルだけを印すと、受光点の隣の影テクセルに落ちるキャスターを「受光面の無い所」として消し、影の縁が
  0 と変わる(Venice の明るい手動露出の撮影で、広げないと c01 で 9 画素・c03 で 7 画素(最大 16/255)が 0 と違い、広げると全視点で 0 画素。§8)。変換(`CsReceiverConvert`)で格子を
  ceil(届く距離 × 格子の一辺 / 影の実解像度)の半径の近傍の最大に置き換える(`CascadedShadowRenderer::ReceiverDilationRadius`。影 2048 → 格子 512 →
  半径 2。影は実解像度で作るので 2 冪でない解像度も実解像度で割る = 1025 なら 3。Codex 実装レビュー 3 巡目)。z は広げない
  (法線オフセットは光に向いた面では光の側へずれる = 受光点の z が保守側)。光に背を向けた面(N·L < 0)のずれは光から遠ざかる側だが、
  直射の項は 0 なので影は見た目に効かない(半透明の wrap Lambert だけ例外。未測定)。
- 印があるときは、クリアと印をグラフィックスキューに置く(印のラスタはグラフィックス専用)。散布・変換・SPD・カリングは従来どおり
  async(`r.Shadow.Meshlet.Async`)のまま = compute キューの待ちが「印のパスの後」に 1 回増える。印が無ければ従来と同じ。
- GPU フィット SDSM: 印の PS / CS はフィットバッファのカスケード行列(列 4 本)で投影する(散布と同じ読み方。フィット CS → 印の依存は
  フィットバッファの Read 宣言で張る)。CPU フィットは定数の `reprojMatrix[c]` にカスケードの viewProj を入れる。
- 切り分け: `r.Shadow.Meshlet.Occlusion.ForwardReceivers 0` で印を止める(影が欠ける側に倒れる = 負例の撮影に使う)。
- **反射プローブのキャプチャ**は主ビューのカスケード影を借りる(`EnvironmentNode`。キャプチャの視点は主ビューに隠れた面も見る)。
  キャプチャを始めるフレーム(`ReflectionProbeFeature::WillBeginCapture` = FIFO を進めない照会)は、そのビューの受光面カリングを止める
  (`CollectNode`。0 と同じ影を焼く。Codex 実装レビュー 1 巡目の指摘)。

### 7.3 残る制限
- SDSM(カスケードの深度フィット)は従来どおり不透明の深度だけを見る(Occlusion の設定と無関係の既存の制限。不透明が無い奥行きの
  水面・半透明はカスケードの範囲から外れうる)。
- 粒の境界箱が実際の粒を包まないと、はみ出した粒に落ちる影が欠けうる。

### 7.4 検証
- `MeshletVisBufferTest.ShadowReceiverReprojectionMarksForwardReceivers`: 半透明のクアッド(深度に無い)の手前のキャスター A は印が無いと
  消え、印すと残る / 半透明の奥の B は印しても消える / 不透明の受光面の手前の C は常に残る。経路 3 つ(packet のラスタ・CPU の行列 /
  同じ packet・GPU フィットのカスケード 1 / 境界箱)が同じ期待。packet は本番と同じ `MeshFeature::CollectDrawPackets` で作る。
  加えて (4) async compute(印 = グラフィックス → 散布以降 = compute・一括カリング)、(6) 受光面を広げる距離(不透明の受光面の縁の 1.6 影テクセル外の
  小さいキャスター E は広げないと消え、5 影テクセル広げると残る)、(5) WPO のマテリアル(テストの VS がワールド +Z へ
  0.25 ずらす。小さいキャスター D は変位後の面なら残り、変位前の面で印すと消える = 前提として確かめる)。
  わざと壊して落ちることを確認: 印の PS と箱の CS を空にする(3 経路とも {C} になる)/ フィットの区画を 0 に取り違える / 箱の z を 1 にする
  (B が残る)/ パスが packet の印の PSO を無視する(D が消える)/ 変換の半径を 0 にする(E が消える)。
- `CascadedShadowReceiverGrid.DilationRadiusUsesActualShadowResolution`: 半径の換算(2048 → 2・1025 → 3・1536 → 2・64 → 5・届く距離 0 → 0)。
  切り上げた解像度で割る改変で落ちることを確認。
- RenderCheck `shadow-occlusion-equivalence`(`RenderCheck.md` §6e): 0 と 2 の撮影の一致と、印を止めた撮影の負例。

## 8. 既定化の検証(2026-10-13)

### 8.1 RenderCheck `shadow-occlusion-equivalence`(Debug。`RenderCheck.md` §6e)
11 検査すべて PASS(受光面を広げた後の 2 回目も同じ)。exact 8 件はすべて差分 0: Sponza(GPU フィット / `MinHzbTexels 1` / CPU フィット)、
PL_ShadowReceivers(GPU フィット / `MinHzbTexels 1` / CPU フィット / async compute)、ガラスだけ。負例: 印を止めると 2.53%(海とガラス)・
1.12%(ガラスだけ)が変わる。Sponza の影の感度 48.7%。

### 8.2 Venice の全視点(cameras_zen.json。Profile・1080p・`r.Streaming.PoolSizeMB 512`・LOD の T は既定)
決定性のある撮影: 固定刻み・AA / 雲 / 霧 / SSR / 主ビューの遮蔽 Off・**手動露出 +5 EV**(自動露出は同じ構成でも ±1 LSB が数百〜数万画素ぶれる・
既定の露出 0 は暗すぎて差が量子化で消える)・600 フレーム目。差 = RGB の最大差(1920×1080 = 207 万画素)。

| 視点 | 0 と 2 | 0 と 2(広げない) | 0 と 0(撮り直し = ぶれの基準) | 0 と影なし(感度) |
|---|---|---|---|---|
| c01_canal_ew | 0 | 9 画素(最大 1) | 0 | 92.7 万画素(最大 214) |
| c02_canal_ns | 0 | 0 | 3,491 画素(最大 18。杭の上の影の縁だけ = 撮るたびに揺れる。0 と 2 の差ではない) | 133.7 万画素 |
| c03_overview | 0 | 7 画素(最大 16) | 0 | 90.0 万画素 |
| c04_north | 0 | 0 | 0 | 137.1 万画素 |

- 受光面を広げる(§7.2)前は c01 / c03 に数画素の差が残り、広げると 4 視点とも 0。c02 の杭は同じ構成の撮り直しでも揺れる(別の回では
  0 と 2 の組にも同じ場所の差が出た)= このモードと無関係の非決定性(原因は未特定。メッシュのストリーミングか植生の生成順の疑い)。

### 8.3 カメラの移動(c01 → c02 → c04 の折れ線を 2 フレームごとに camera.set・20 フレームごとに撮影 × 12)
- ストリーミングあり(pool 512)では撮り直しどうしでもテクスチャの mip の違いが大きく(1 枚で最大 84 万画素)、影の比較にならない。
- ストリーミングを止め(`r.Streaming.Enabled 0` + `r.MeshStreaming.ForceAllResident 1`)、3000 フレーム待ってから動かした 4 回(0・2・0・2):
  差 > 8 の画素の合計(12 枚)は 0 と 2 = 62 / 31、同じ構成の撮り直し = 51(0 どうし)/ 20(2 どうし)。最大差も同程度(33 / 28 / 20)。
  残る差は植生(花の鉢)の点状のちらつきで、構成に関係なく揺れる = 移動中も 0 と 2 の差はぶれの範囲。

### 8.4 体積霧(受光面として印さない。§7.2-3)
`PL_ShadowReceiversFog`(霧 density 0.03)で、見えている受光面に影を落とさないキャスターの霧の筋を見る最悪の配置(上を見上げる =
海が画面に無い・`r.Shadow.SDSM 0`): 0 と 2 で 13.0% の画素が変わり、最大差 6/255(差 > 2 は 1.4%)。霧の中の影の筋が消える。
同じレベルを水平に見る(影の落ちる海が見えている)配置では差 0。

### 8.5 c01 の性能(Profile・1080p・RTX 3070・`r.Streaming.PoolSizeMB 512`・cook V3・ABBA 4 往復 × 4 構成・各 16 区間の中央値)
GPU 壁時計 = `[GpuFrame]`(ウォームアップ 2 区間を捨てる)。影の三角形 = `stats.Meshlet 100` の別の 1 回(時間の run には入れない)。

| 構成 | GPU 壁時計 | パスの和(Graphics) | 影の三角形(4 カスケード) |
|---|---|---|---|
| Occlusion 0 | 16.07 ms | 15.94 ms | 2,777 万 |
| **Occlusion 2(既定)** | **12.74 ms(−3.33)** | 11.75 ms | **1,147 万(−59%)** |
| 2・印なし(ForwardReceivers 0) | 12.70 ms | 11.69 ms | 1,147 万 |
| 2・広げない(ReceiverReachTexels 0) | 12.57 ms | 11.58 ms | 1,106 万 |

- 印の代償は 0.04 ms(`ShadowReceiverMarkForward` 0.014 ms。c01 の運河の水面は底が深度にあるので、印で増えるキャスターはほぼ無い)。
  受光面を広げる代償は 0.17 ms(変換 0.03 → 0.10 ms + 三角形 +3.7%)。
- 但し書き: 計測中、デスクトップ等が GPU を 6〜24% 使っていた(夜間なので閉じていない)。Occlusion 0 の 1 run だけ 13.6 ms の外れ値
  (他の 3 run は 16.07。中央値には効かない。同じ外れ値は前日の計測にもあった)。出力 `E:/Temp/UeSceneComparison/all/perf_zen_x/shadow_occ_default`。

## 9. 受光面をその画素が引くカスケードだけに印す(2026-11-03・実装済み・**既定 1**(2026-11-03 ユーザー承認)`r.Shadow.Meshlet.Occlusion.ReceiverSlices`)
- 問題: 受光面の散布(`CsReceiverScatter`)は、深度の画素を「投影して入る全カスケード」へ印していた。カスケードは入れ子なので、近い受光面は
  外側のカスケードにも印され、外側のカスケードで内側が受け持つ受光面に落ちる影のキャスターまで残る(外側では使われない)。
- 方針: ライティングが画素ごとに引くカスケードは、スライス k(`SelectShadowCascade` = ビュー深度 `near / depth` ≦ フィットバッファの far 分割距離 +68 の
  最初の段)と、境目の帯(スライス末尾 20%)のディザ昇格・被覆漏れの逃がし先の k + 1 だけ(`SceneLighting.slang` の `ComputeSunShadow`)。
  1 にすると散布はその 2 つだけへ印す。分割の外(SDSM の可視レンジ外)は従来どおり全カスケードへ(保守側)。GPU フィット SDSM のときだけ効く
  (分割距離はフィットバッファにある。CPU フィット・クリップマップでは何もしない)。
  - 定数は受光面の定数の 16B 境界の 4 番目の欄(旧 `pad2`)= `sliceNearPlane`(> 0 で有効。値は主カメラの near)。
  - 深度に無い受光面の印(§7。半透明・水面の forward の印)は従来どおり全カスケードへ。体積霧は §8.4 のとおり印さない。
- 検証(`MeshletCookQuality.md` §78.4):
  - RenderCheck `shadow-occlusion-equivalence` に `sponzaOcc2Slices` / `receiversOcc2Slices` を足した(判定なしと完全一致)。わざと壊して確かめた:
    スライスを 1 つずらす(k を外して k + 1・k + 2)と Sponza で 0.854%・最大差 87 で落ちる。**k + 1 を外しても落ちない**(帯の画素だけに影を落とす
    キャスターが、この 2 つのシーンでは k + 1 の自分のスライスの受光面でも印されるため = 推測)。帯の k + 1 は理屈の上で要る(ディザ昇格)ので残している。
  - Venice c01〜c03・Sponza(自動露出なし)・distant-shadows をカメラを動かして 49 フレームずつ撮り、受光面の判定を切った画と比べた: 差はオフと同じ
    (Venice 最大 1・Sponza 最大 3〜4 = 撮影の決定性の揺れ・distant-shadows は 2 フレームで同じ 1 画素)。カスケードの境目の継ぎ目は出ない。
  - Venice の残るクラスタ(4 カスケード。オフ → オン): c01 70,153 → 49,970(−29%。カスケード 0〜2 で −35〜−53%)・c02 52,395 → 42,764(−18%)・
    c03 102,778 → 91,489(−11%)。GPU(ABBA × 3)**c01 −0.79・c02 −0.34・c03 −0.35 ms**。
- 検査用の負例 `ReceiverSlices 2` = スライス k だけ(定数 `sliceNearPlane` の符号が負)。RenderCheck の `PL_ShadowCascadeBand`(`RenderCheck.md` §6e)で、
  k + 1 を外すと帯の影が欠ける(67 画素・最大差 48)ことを毎回確かめる。上の「k + 1 を外しても落ちない」は Sponza・PL_ShadowReceivers の話で、
  原因は帯の狭さ(影の距離 60m では 1〜3m)対 受光面の判定の粗さ(受光面の HZB = 影の解像度の 1/8・広げ 5 テクセル)= 帯の影のキャスターの足跡が
  次のスライスの受光面に届いて残る。影の距離を 300m にして帯を広げたシーンで負例が効く。
- 既定化の全テストで見つかった不具合: スライスでは散布のカスケード `c` が画素ごとに違う = 散布格子の UAV の index が wave 内で一様でない。
  GPU-based validation(`FarShadowTest.HandoffAcrossCsmBoundaryHasNoGap`)が ERROR(非一様の index)で落とした。`CsReceiverScatter` は
  `nonuniform(...)` を付けた `ScatterReceiverClipPerPixelCascade` を使う(印のパスの `ScatterReceiverClip` は `c` が一様のまま)。
- 2026-11-03 にユーザー承認で既定 1(MeshletCookQuality.md §79.1)。
