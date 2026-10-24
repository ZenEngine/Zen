# 地形 地表合成(Surface Composite)— 段階 A 設計

地形の見た目を「毎ピクセル 4 層ブレンド」から「ノード単位の合成テクスチャ(疎でない仮想テクスチャ)」へ移す設計。
方針は [[visual-first]]: **見た目を先に固定**し、疎ページ化・フィードバック・ストリーミング(段階 B)は後から
**結果を変えずに**差し込む。真実は本書。地形本体の契約は `Terrain.md`、基準画像は `Docs/Baselines/Terrain/`。

---

## 0. 目的と非目的

**目的(段階 A)**
- 地表の見た目を決める処理を 1 か所(合成 CS)に集約し、層数・デカール・被覆(濡れ/雪/苔)・アンチタイリングを
  そこへ足せるようにする。リゾルブは「合成結果を読むだけ」にする。
- 合成は**純関数**(入力 = ノードの ID マップ/高さ/層テーブル/被覆パラメータ、出力 = テクセル)にし、CPU 参照実装と
  GPU 読み戻しの一致テストで固定する(TerrainMorph.h と同じ流儀)。
- 第一ゲート: **今の 4 層ブレンドと同じ絵**(基準画像 15 枚と FLIP 差分が閾値内)。配管のバグを先に潰す。

**非目的(段階 B 以降)**
- 疎ページ、GPU フィードバック、ページテーブル、ストリーミング、圧縮(BC)キャッシュ。
- 層のアート(テクスチャ実物)・派生マスク(傾斜/曲率/流水)。派生マスクは合成の**入力**として口だけ切る。

---

## 1. 現状(2026-09-06)

- 層 = `TerrainLayerRecord{albedo, normal, arm, tilingMeters, heightBlendSharpness}` ≤4。ノード別 MaterialID(R8 257²)。
- `TerrainResolve.slang` が毎ピクセルで 4 近傍 ID → 層サンプル(ワールド XZ タイリング・明示勾配)→ 高さブレンド →
  法線マップ合成(T=+X/B=+Z)。層数固定・ノード原点の param block。
- 問題: 層数が 4 固定、合成コストが毎ピクセル×層数、遠景の焼き込み不可、デカール/被覆の置き場が無い。

---

## 2. データモデル

### 2.1 合成テクセル(TerrainSurfaceTexel)= 出力フォーマット

| 面 | フォーマット | 内容 |
|---|---|---|
| Albedo | R8G8B8A8_Unorm(sRGB 扱いはリゾルブ側で線形化しない=**線形値をそのまま**格納) | rgb = 線形アルベド、a = **高さブレンド後の代表高さ**(将来の接合/デカール用) |
| Normal | R8G8_Unorm | 接空間法線 xy(z 再構成。接空間 = ワールド XZ タイリングと同じ T=+X/B=+Z) |
| Surface | R8G8B8A8_Unorm | r = AO、g = roughness、b = metallic、a = **優勢層 index(0..255)**(ディテール/物理マテリアル/足音の引き) |

3 面 = 10 B/texel。BC 圧縮は段階 B(合成→圧縮の追加パス。読み手は不変)。

### 2.2 ノード合成テクスチャ(TerrainSurfaceNode)

- **cut 中のノードごと**に 1 セット(`TerrainActiveNode` と同じ寿命 = 頂点バッファ pool と同じ貸与モデル)。
  ルートも含めた全 LOD 段のノードが対象。LOD が粗いほど同じ解像度で広い面積 = **LOD が mip を兼ねる**。
- 解像度 `kSurfaceTexelsPerNode = 512`(既定。CVar `r.Terrain.Surface.Resolution` 256/512/1024)。
  LOD0(128 m)で 25 cm/texel。**近景の細部は合成テクセルに入れない**(§4.3 ディテール項)。
- **ガター 1 テクセル**: 512 内側 + 周囲 1 = 514² を確保し、隣ノードの ID/高さで外周を合成する(高さ法線の
  隣ノード読みと同じ規則)。バイリニアがノード境界で隣を正しく読める。
- 予算: 96 ノード × 514² × 10 B × 1.33(mip) ≈ **340 MB**(512)/ 85 MB(256)/ 1.36 GB(1024)。
  段階 A は全常駐で許容。段階 B の疎ページ化で解像度と常駐量を切り離す。
- mip: 合成後に SPD で 4 段(512→32)。リゾルブは SampleGrad で mip を選ぶ(遠景のタイリング縮小がここで焼き込まれる)。

### 2.3 合成入力(TerrainSurfaceInputs)= 合成 CS の定数

| 入力 | 由来 | 段階 |
|---|---|---|
| MaterialID R8 257²(自ノード + 隣 4) | 既存 | A |
| 高さ R16 257²(自 + 隣 4)→ 傾斜/法線 | 既存 | A(法線の接空間基底に使う) |
| 層テーブル(可変長。`TerrainLayerGpu` を N 個) | 既存(上限 4 → **16** へ) | A |
| 層ごとの被覆ルール(傾斜/高度の範囲・強さ) | **新規**(TerrainLayer に追加。既定 = 無効) | A(口だけ) |
| 派生マスク(傾斜/曲率/流水/日照 R8 257²) | cook(次段) | B 以降(入力スロットだけ確保) |
| デカール矩形リスト(ノード交差分) | 次段 | B 以降 |

**層数可変**: 層テーブルを raw SRV の連結にして `layerCount` を 16 まで。MaterialID は R8 のまま(256 層まで表現可)。

---

## 3. 合成パス(TerrainSurfaceCompose.slang)

- 1 dispatch = 1 ノード(1 面あたり 514² スレッド、8×8 グループ)。出力 3 面を UAV へ。
- テクセル → ノードローカル uv → **ID の 4 近傍 + 重み**(今のリゾルブと同じ式) → 各層サンプル(ワールド XZ タイリング。
  **SampleLevel で mip を明示**: 層テクスチャの mip = log2(層テクセル / 合成テクセル) を定数で渡す。暗黙微分は使わない)
  → 高さブレンド(exp 正規化)→ アルベド/roughness/metallic/AO/接空間法線を重み合成 → 優勢層 index。
- 隣ノードのテクスチャ(ID/高さ)は `TerrainVertexGen` と同じ `neighbour*Srv` 契約でガターを埋める。
- **純関数化**: シェーダ本体は `ZnShaders/Terrain/SurfaceCompose.slang`(モジュール)に置き、
  `Passes/TerrainSurfaceCompose.slang` は dispatch の皮。C++ 参照実装 `ZnRenderer/TerrainSurfaceComposeRef.h` を
  同じ式で書き、RendererTests が「GPU 出力 == 参照 ±1 LSB」を固定する(テクスチャ無し=パレット色のケースで厳密、
  テクスチャありは合成テクスチャをテストが用意した既知パターンで)。
- 再合成のトリガ(`TerrainActiveNode::surfaceDirty`): 新規ノード / 層テーブル変更 / ID マップ編集 / 解像度 CVar 変更。
  **カメラでは変わらない**(モーフと違い、合成結果は位置だけの関数)。

---

## 4. 読み側(TerrainResolve.slang)

### 4.1 段階 A の読み
- param block(共有・不変)には **地表テーブルの SRV とこのノードの行 index** だけを置く(A0 で足した surface*Srv 4 欄は A2 でこれに置換)。変化するもの(3 面 SRV・uv 変換係数)は `TerrainRenderResource` が持つ地表テーブル(ノード数 × 16B raw)に置き、cut の出入りで該当行だけ差分アップロードする。MaterialSystem は append-only のまま(UE の per-primitive uniform / O3DE の per-object SRG と同じ分け方。マテリアル領域は書き換えない)。
- `uv = ctx.uv0`(ノードローカル。頂点が持つ)を **ガター補正** `uvT = (uv * 512 + 1) / 514` で 3 面を `SampleGrad`
  (勾配 = `ctx.uv0Ddx/Ddy` を同じ係数で変換)。
- 法線: 合成の接空間法線を T=+X / B=+Z の基底で幾何法線に載せる(今と同じ式)。
- 第一ゲートでは**これで終わり**。今のリゾルブの層ループは削除し、絵が一致することを FLIP で確認する。
- 行の規約(実装): 行 = `TerrainSurfaceRowGpu{albedoSrv, normalSrv, paramsSrv, flags}`。cut 入りで書く・cut 出では戻さない
  (cut 外の行は読まれない。戻す書き込みは遅延アップロードで resource 破棄後に走り得る)。同一 resource を複数
  インスタンスが共有すると行は最後に書いた側のもの = 既知の制限(合成は位置だけの関数なので段階 B で (resource, node)
  単位の共有セット+参照カウントにするのが正)。行無効(flags=0)はエラー色で目立たせる(従来の毎ピクセル層ループへの
  フォールバックは残さない)。

### 4.2 一致の定義(第一ゲート)
- 基準 15 枚(`Docs/Baselines/Terrain/`)と **画像全体の FLIP 平均 < 0.02 かつ地形内部(緑優勢画素を 3px 侵食)の p99 < 0.2**。
  画像全体の最大値は使わない(TAA のジッタ位相差がシルエット 1px に 0.2〜0.4 の孤立スパイクを作る = 地形の差ではない)。
  撮影は `r.AutoExposure 0`(manual)で行う: ヒストグラム自動露出は時間適応し、直前のカメラ/シーン状態で lit の明るさが
  数 % 変わる(A2 の cam1 で実際に踏んだ)。同一コードの再撮影のノイズ床 = 平均 ≤ 0.0011・地形内部 p99 ≤ 0.024。
  差分の主因は「毎ピクセル合成 → 25 cm テクセル補間」で、テクスチャ無し(パレット色)の基準地形ではほぼゼロ。
  差が出る場合はガター/uv 変換/mip の配管バグ。

### 4.3 ディテール項(段階 A2・見た目を決める本体)
- 近景で 25 cm テクセルが見えないよう、優勢層 index(Surface.a)で層のディテール法線/粗さを毎ピクセルで足す
  (合成 = マクロ、層 = ミクロ)。距離でフェードして 50 m 以遠は合成のみ。
- アンチタイリング(層 UV の確率的回転)はここに入れる。合成側(マクロ)は 2 種のタイリング周波数の混合で繰り返しを崩す。
- A2 は基準画像を**意図的に変える**ので、完了時に基準を更新して凍結し直す。

---

## 5. 段階 B への継ぎ目(今決めて実装は後)

- ノード = 仮想テクスチャの**タイル**。タイル座標 = (lod, gridX, gridZ)、タイル解像度 = `kSurfaceTexelsPerNode`。
  段階 B のページテーブルはこの座標系をそのまま使う(合成 CS・読み側の uv 変換は不変)。
- 疎化 = 「cut 中の全ノードを常駐」→「可視/必要タイルのみ」。フィードバックは VisBuffer の resolve から
  (ノード id + mip)を書き出す形で足す。合成関数は変えない。
- 圧縮 = 合成 → BC7/BC5 圧縮パスを挟むだけ(読み側はフォーマットが変わるだけ)。
- ストリーミング = 合成入力(ID/高さ/マスク)の常駐管理。合成は「入力が揃ったノードだけ」走る。

---

## 6. 実装順とゲート

| 手順 | 内容 | ゲート | 状態 |
|---|---|---|---|
| A0 | 層テーブル上限 16・`TerrainLayer` に被覆ルール欄(既定無効)・param block 48B 化 | 既存テスト全緑・基準画像不変 | **実装済 2026-09-06**(TerrainLayerRecord Field 6..10 追加 = wire version 更新 → 地形は再 cook。TerrainLayerGpu 48B・TerrainNodeParamsGpu 48B(surface* は無効値)。TerrainCook/RenderIntegration/C# Terrain ビルド+テスト緑、TerrainResolve 単体コンパイル OK。全体 Verify は Foliage/Impostor WIP のシェーダ待ち) |
| A1 | `TerrainSurfacePool`(514² × 3 面 + mip の貸与)・`surfaceDirty`・合成 CS(パレット色のみ) | GPU 出力 == CPU 参照(RendererTests) | **実装済 2026-09-06**(`ZnShaders/Terrain/SurfaceCompose.slang` = 純関数モジュール(層ブレンドをリゾルブと共有)・`Passes/TerrainSurfaceCompose.slang`・`Private/Features/TerrainSurfacePool`・`TerrainActiveNode::surface*`・`ZnRenderer/TerrainSurfaceComposeRef.h`・`RendererTests/TerrainSurfaceComposeTest`。mip は A3。シェーダビルド OK・TU 単体コンパイル OK。**ゲート通過**: 4 ノード × 514² = 1,056,784 テクセルで GPU == CPU 参照 最大 1 LSB・優勢層一致・ガター = 隣の内側・カメラ移動で再合成なし) |
| A2 | リゾルブを合成読みへ切替(層ループ削除) | 基準 15 枚 FLIP 閾値内 → **凍結** | **実装済・ゲート通過・凍結 2026-09-06**(`TerrainNodeParamsGpu` 後半 = surfaceTableSrv/surfaceIndex/uvScale/uvOffset・`TerrainSurfaceRowGpu` 16B × ノード数の地表テーブルを `TerrainRenderResource` が所有し `TerrainFeature::WriteSurfaceRow` が cut 入り時に書く(cut 出では戻さない: 遅延アップロードが resource 破棄後に走る順序があるため。cut 外の行は読まれない)・`TerrainResolve.slang` は行 → 3 面 SampleGrad・行無効はエラー色。RendererTests 17 本緑。**A2 前後の同一プロトコル比較**(auto 露出): lit cam2〜5 = 地形内部 FLIP 平均 0.009〜0.017・露出比 1.000、normal 5 枚 = 平均 0.006〜0.020、wire 全一致。cam1 だけ空を含む画面全体が一様 +4.6% = auto exposure の収束状態差(地形シェーダは空に影響しない)→ 露出を manual(`r.AutoExposure 0`)にしてプロトコルを決定的にし、A2 の絵で基準を再凍結(旧基準は `history/2026-09-06_pre_a2/`)。再撮影の再現性: lit 平均 ≤ 0.0011・地形内部 p99 ≤ 0.024(= ノイズ床)。比較 = `flip_compare.py`) |
| A3 | 層テクスチャあり(SampleLevel の mip 明示・ガター)・SPD mip | テストテクスチャで参照一致 + 目視 |
| A4 | ディテール項 + アンチタイリング(§4.3) | 目視で決めて基準更新 |
| A5 | 被覆ルール(傾斜/高度)・デカール入力口 | 目視で決めて基準更新 |

---

## 7. リスクと対処

- **メモリ**: 512 で 340 MB は開発機では可、統合機では重い。A1 で CVar 化し、段階 B で疎化するまでは 256 既定も選べる。
- **ノード境界の継ぎ目**: ガター 1 テクセル + 隣ノード入力で理論上ゼロ。テストで「隣ノード同士の境界列が一致」を固定
  (TerrainMorph の共有辺テストと同型)。
- **mip 選択のズレ**: 合成側 SampleLevel(定数 mip)と読み側 SampleGrad の二段。層テクスチャの mip は
  「層テクセル密度 / 合成テクセル密度」で決めるので、tiling を変えたら再合成(dirty)。
- **LOD 切替時の見た目の跳び**: 粗ノードは同じ 512² で 2 倍面積 = 密度半分。モーフ(形)は連続だが色は段で変わる。
  読み側で親ノードの合成をブレンドする手もあるが、段階 A では **mip があるので実用上見えない**と見込む。
  見えたら A2 の凍結前に「子ノード合成時に親から 1 段ダウンサンプル比較」で確認。
