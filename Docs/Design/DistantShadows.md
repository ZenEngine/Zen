# 遠景影(Distant Shadows)— 地形ハイトフィールドの遠景カスケードで太陽の影を数 km まで届かせる

## 目的

今の太陽の影は CSM 4 段(SDSM で可視レンジにフィット)で、太陽のライトの Shadow Distance(既定 60m)の先は**影なし**にフォールバックする
(`SceneLighting.slang` `ComputeSunShadow`: 直線距離のフェード → カスケード範囲外 → 1.0)。屋外の景色では画面の大半がこの領域で、
地形・森・遠くの建物が平坦に見える。太陽を動かすデモ(タイムラプス)では、長い影が地形を横切る絵が作れない。

HZD(Decima)と同じ構成で埋める: **近景は今の CSM、その先は「地形の高さ場だけを描いた遠景カスケード」**を足す
(`HorizonZeroDawn_GraphicsGap.md` §2: 1.5km ハイトフィールド距離カスケード 1536)。地形は数 km 先でも影を**落とし**、
全部の受光面(地形・木・建物)が**受ける**。遠くの木や建物が落とす影は諦める(近景カスケードの外では落とさない)。

## 現状(確認済)

- CSM: 4 段固定(`shadowMatrices[4]` / `uint4 shadowMapIndices`、GPU フィットバッファ 256B×4)。`ComputeSunShadow` の流れは
  ①**直線距離** `|worldPos - camera|` で `shadowDistance` の末尾 10% をフェード(範囲外 = 1.0 を先に返す)→ ②**ビュー深度**で
  カスケード選択(`SelectShadowCascade`)→ ③スライス末尾 20% の帯で IGN ディザにより次の段へ確率昇格(最終段からの昇格は無い)→
  ④昇格先が被覆しなければ選択段へ戻す。ガード段は SDSM の guardFar > rangeFar のときだけ。設計書は未整備(memory `runtime-csm-shadows`)。
- 地形(`Terrain.md`): quadtree 5 段(LOD0 128m / 0.5m … LOD4 2km / 8m)。**全ノードの高さテクスチャ(257² R16_UNORM)が常駐**
  (`TerrainRenderResource`。2km 地形で ~45MB)。描画はメインカメラの cut をノード単位で meshlet インスタンス化(`TerrainFeature`、
  cut は 1 つだけ・頂点 VB は active ノードだけが持つ)。GPU からは `Terrain/WorldData.slang` でワールド座標 → ノード → 高さを読める。
- RT: 地形は RT シーンに**入っていない**(`RayTracingScene` は override インスタンスを除外。`Terrain.md` §5)。本機能でも変わらない。
- 雲影 `CloudShadowMap` は `SceneLighting.slang` で幾何影に乗算される(確認済)。
- SkyLight の再キャプチャは**太陽方向をキーに含む**ので、太陽が毎フレーム動くと毎フレーム焼き直す(確認済。コストは未計測)。

## 設計

### 方式: 地形ハイトフィールドの遠景カスケード(Far Terrain Shadow)

近景 CSM の外側に、太陽方向の正射影で**地形の高さ場だけ**を描いた深度マップを 1 枚足す。meshlet インスタンスは経由しない。

- **描くもの・描き方**: 新しいパス `FarTerrainShadowPass`(`Renderer/Private/Shadow/`)。**キャスタ収集範囲**(下記。受光範囲より
  太陽側へ広い)と交わる地形ノードのうち **LOD3(1km / 4m)以上の粗いノード**を選び、ノードごとに共有の格子 index buffer
  (257² 相当を 2:1 間引いた 129² でよい)を描く。VS は `TerrainWorldData` と同じ規約でノードの R16 高さテクスチャを直接読み
  (`heightOffset/heightScale`)、ライト空間へ変換する。ジオモーフ・辺吸着・頂点 VB は要らない(影のキャスタなので表示形状と数 m
  ずれても許容。許容誤差は検証節で固定)。`TerrainFeature` の cut・active・VB は**触らない**(`Terrain.md` §3 の単一 cut 契約は不変)。
  全ノード常駐なので追加の常駐は無い。
  - **地形端と穴**: 存在しない面を作らない。`TerrainVertexGen.slang` と同じ規則を使う = ノードの有効 quad 数(セクタ数が粗いノードの
    幅で割り切れない端)の外は頂点を退化、MaterialID 255(穴)の quad も退化。この退化判定を `ZnShaders/Terrain/` の共有関数に
    切り出して両シェーダから呼ぶ(二重実装にしない)。粗いノードの MaterialID テクスチャ(R8 257²)は cook 済みで常駐。
- **受光範囲 = カメラ中心の固定サイズ正方形**(視錐台のスライスは使わない。4km 先のスライスを球で囲うと直径 9km 超 = 2048² で
  4.6m/texel になる)。ワールド XZ でカメラを中心に一辺 `2 × FarDistance`(太陽のライトの Far Shadow Distance。既定 **2000m** → 4km 角)。
  ライト空間の XY はこの箱を太陽方向の正射影で囲う(幅は箱の対角 ≈ 5.7km。2048² で **≈ 2.8m/texel**)。
  - **キャスタ収集範囲 ≠ 受光範囲**: 箱の外(太陽側)にある山が箱の中へ影を落とす(高度差 700m・太陽高度 10° で水平 4km 届く)。
    キャスタのノード選択は、受光範囲を太陽の水平方向へ `地形の高さ幅 / tan(太陽高度)`(上限 = 太陽のライトの Far Shadow Caster Reach、既定 8km)
    だけ延長した範囲で行う。正射影なのでライト空間 XY は受光範囲のままでよく、延長分はライト**深度**の範囲(near 側)に入る。
  - **ライト深度の範囲**: near = キャスタ(延長範囲の地形 max)より手前の余白、far = 受光面の最低高さ(地形 min)より下の余白。
    さらに**地形より高い受光面(建物・橋・木の上)**を落とさないよう、受光側に太陽のライトの Far Shadow Receiver Height(既定 300m)の余白を
    地形 max の上に取る。深度幅の**最小値**(例 100m)を保証し、平坦地 × 真上の太陽で幅ゼロにならないようにする(範囲外 = 影なし
    の既存規則 `SceneLighting.slang` のサンプルと整合)。
  - 箱の中心はライト空間のテクセル格子にスナップ(近景と同じ規則)。カメラ移動・太陽移動でチラつかないことを**期待**するが、
    太陽の回転でライト空間の基底自体が回るので、スナップだけで十分かは実機で確かめる(検証節)。
- **解像度**: 2048² D32 transient 1 枚(M1)。M2 で 2 枚(例 2km / 8km の入れ子。遠い側は 11m/texel)にできる配列 2 の形で定数を置く。
- **フィット関数**: 既存 `FitCascades` は 4 段分割が固定なので使わない。「受光箱 + キャスタ延長 + 深度余白 → ライト空間正射影 +
  スナップ」の単一関数 `FitFarShadow` を `ShadowCascadeFit` に足す(純関数・単体テスト: 中心スナップ・太陽方向を変えても texel
  境界に乗る・平坦地 × 真上の太陽で最小深度幅・受光余白・キャスタ延長の上限)。近景の `MakeLightView` / `MakeOrtho` は流用。
- **消費(ライティング)**: `ComputeSunShadow` の距離軸を次のように決める(遠景無効 = `r.Shadow.Far 0` のときは**現行どおり**)。
  - ①の直線距離フェードは、遠景有効時は**遠景の末端**(`FarDistance` の末尾 10%、箱の内側に収まる円)へ移す。近景の末端ではフェードしない
    (フェードして 1.0 を返すと、境界で一度明るくなってから遠景の影が戻る)。
  - ②③④は不変。加えて**最終段(ガード段を含む)からも昇格できる**ようにし、昇格先 = 遠景。帯は最終段のスライス末尾 20%(同じ IGN)。
    最終段の範囲外(ビュー深度 > 最終段の splitFar)は遠景を直接引く。遠景が被覆しない(箱の外・地形の無い場所)なら 1.0。
  - 画面周辺で「直線距離 > 60m だがビュー深度は最終段の内側」の画素は近景で引ける(ビュー深度選択のまま)。従来はそこを直線距離フェードが
    1.0 にしていたので、遠景有効時は**近景の影が画面周辺で伸びる**(意図した変化。基準画像で確認)。
  - 遠景の PCF は近景と同じ 9 タップ `SampleShadowPcf`(texel が大きいので半影も広い = 遠景として自然)。
- **バイアス**: 法線オフセット = texelWorldSize × scale(近景と同じ式。2.8m texel × 1.5 = 4.2m)。地形は滑らかなので近景より小さい
  倍率(0.5〜1.0)で済む見込みだが、**キャスタ(LOD3/4 の格子)と受光面(表示地形 = 細かい LOD)の形状差**は texel バイアスでは
  吸収できない。許容誤差は検証節の基準画像(稜線・谷・太陽高度 10°)で固定し、倍率は CVar `r.Shadow.Far.NormalBias` で調整。
- **定数**: 既存の 4 段配列は**触らない**(レイアウト固定・GPU フィットバッファと対)。`LightingConstants` の末尾に
  `float4x4 farShadowMatrices[2]` / `uint4 farShadowMapIndices`(index×2 + count + pad)/ `float4 farShadowParams`(range, fadeStart,
  normalBias, texelWorldSize)を**追加**(生成ミラー static_assert)。無効 = 0xFFFFFFFF。
- **雲影**: 遠景影 × 雲影(乗算。近景と同じ場所)。
- **RT / パストレーサ**: 対象外。地形は RT シーンに無いので RT 経路では遠景でも地形の影は出ない(本機能では解消しない)。
- **地形の無いレベル**: パスを積まず定数は無効。`ComputeSunShadow` は `r.Shadow.Far 1` でも遠景の被覆が無いので 1.0 = 従来と同じ
  (ただし①の移動で近景末端のフェードが無くなる分は変わる。従来どおりにしたいレベルは `r.Shadow.Far 0`)。

### 検討して採らなかった方式

- **meshlet インスタンスで遠景用 cut を描く**: `TerrainFeature` に第 2 の cut・active・VB・モーフの所有が要り、インスタンスを
  「遠景影にだけ描く」印(今は無い)も要る。高さ場を直接描けば全部不要。
- **ハイトマップのレイマーチ(画素ごとに太陽方向へ辿る)**: 距離無制限・ソフトな半影・空の遮蔽にも使える。`WorldData.slang` で
  ワールド座標 → 高さは引けるので実現は可能だが、階層(min/max)探索の追加・保守・性能検証を伴う。本案は既存のラスタ経路と
  PCF を優先する設計上の選択。遠景カスケードが足りなくなったとき(10km 級)の次の手として残す。
- **近景 CSM の段数を増やす / 距離を伸ばす**: 段数は定数レイアウトと GPU フィットの契約を崩す。距離だけ伸ばすのは可能だが、SDSM の
  タイトフィットは遠景に意味を持たず、近景の解像度が落ちる。

## 段階

- **M1**: 遠景カスケード 1 枚(地形のみ、FarDistance 2km、2048²)。消費側の距離軸の変更、最終段からの昇格、末端フェード、バイアス。
  CVar `r.Shadow.Far`(1)/ `r.Shadow.Far.NormalBias`。範囲(Far Shadow Distance など)は太陽のライトが持つ。`r.Shadow.Visualize` に遠景の色を追加。
- **M2**: 2 枚の入れ子(2km / 8km)。大きな静的メッシュの opt-in(`castFarShadow`。こちらは meshlet インスタンスに印が要る = 別設計)。
- **タイムラプスの前に**: SkyLight 再キャプチャが太陽の動きで毎フレーム走るコストを測り、必要なら角度しきい値で間引く(別タスク)。

## 検証

- RendererTests `FarShadowTest`(**Full = GBV 付き**。既存のシャドウ深度系テストは DebugLayer なので、遠景パスの頂点読み →
  深度描画 → ライティング消費まで**この 1 本で一気通貫**に GBV を通す):
  - 地形 1 枚(中央に山)、太陽高度 20°、カメラから 500m の平地。**同じ画素**を `r.Shadow.Far 1 / 0` で描いて影係数(デバッグ出力 or
    Lit の比)を比べ、山の影側の画素だけが暗くなる(法線・材質の差で誤判定しないよう、比較は ON/OFF の差分で行う)。
  - **箱外のキャスタ**: 受光箱の外(太陽側 3km)に高い山、箱内に平地。太陽高度 10° で平地に山の影が落ちる(キャスタ収集範囲を
    受光箱に縮めると落ちる = 失敗する)。
  - **地形端と穴**: 太陽を低く(高度 15°)し、穴(MaterialID 255)/ 地形端の**光線の下流側**(太陽から見て穴の向こう)に受光面を置く。
    正常なら日向(光は穴を通る)。対照として退化処理を外した実装では、生成された偽の面が光源と受光面の間に入り影になる = 失敗する
    (穴の「上」に受光面を置くと偽の面が受光面より光源から遠く、検出できない)。受光面は深度範囲の内側に置く。
  - 最終段 → 遠景の昇格: 既知のビュー深度と画素座標から IGN の値と帯のしきい値を CPU で再現し、昇格先(近景 / 遠景)が一致する。
    期待値は「近景の影係数 / 遠景の影係数」のどちらかに**許容差 1e-3 で一致**(遮蔽状態が既知の 2 面を用意: 近景だけ遮蔽・遠景だけ遮蔽)。
    帯の内側 3 点(しきい値の前後)・外側 2 点・昇格先が被覆しない画素(戻し)を含む。帯の幅を変えると落ちる。
  - 末端フェード: 遮蔽が一定(係数 0)の受光面を帯の開始・中央・終了・その先に置き、採用する式(線形: 開始 0.0 / 中央 0.5 / 終了 1.0 /
    先 1.0)の期待値に許容差 1e-2 で一致。幅や曲線を変えると落ちる。
  - 地形の無いシーン: `r.Shadow.Far 0` と `1` で **Lit の絵がバイト一致**(フレーム番号・TAA 無効・手動露出・ジッタ無しの固定条件)。
    受光面は**カメラから 40m 以内**だけで構成する(現行の直線距離フェードは `shadowDistance × 0.9` = 54m から始まるので、60m 以内では
    足りない)。
  - 近景の影が画面周辺で伸びる変化は、基準画像の差分として記録する(RenderCheck)。
- `ShadowCascadeFitTest`: 新しい箱フィット関数(中心スナップ・太陽方向を変えても texel 境界に乗る・高さ幅を含む)。
- RenderCheck: Sandbox の地形レベルに「遠景を含むカメラ・太陽高度 10°」のシナリオを追加。稜線の自己影(アクネ・ピーターパン)の
  許容を基準画像で固定し、差分画像を添えてユーザー承認。
- 性能: 1080p Profile で `MeshletPerfBenchmark` のパス別内訳。遠景パス(LOD3/4 の数ノード × 129² 頂点)+ PCF 9 タップの追加で
  目安 **0.2ms 以下**。
- タイムラプス: 太陽を 1 周させてチラつき(スナップ)と再キャプチャのコストを見る。

## 決定(AAA の公開事例に合わせた。2026-10-06)

| 項目 | 決定 | 根拠(公開事例) |
|---|---|---|
| `FarDistance` | **既定 1500m**(受光箱 3km 角、2048² で辺基準 1.5m / 対角基準 2.1m/texel)。M2 で外側に 6km の 2 枚目 | HZD: 1.5km のハイトフィールドカスケード 1536(≈1m/texel。`HorizonZeroDawn_GraphicsGap.md`)。UE の Far Shadow Cascade は既定 3km 級(公開ドキュメントの記憶。版で違う可能性あり・未確認)。M1 は HZD の密度に寄せ、M2 の 2 枚目で UE 級の距離に届かせる |
| キャスタ | **M1 は地形だけ**。M2 で静的メッシュに `castFarShadow`(opt-in) | HZD は地形(ハイトフィールド)だけ。UE はプリミティブ単位の「Far Shadow」opt-in(名前も同じにする) |
| 基準画像のカメラ | 新しいレベル **`PL_DistantShadows`**(`Samples/Sandbox/Assets/AnalyticTest/`)。合成ハイトマップ 2km 角(16×16 セクタ、稜線 400m + 谷)、太陽高度 10°。カメラ 2 つ: 谷底から稜線を見上げる斜め遠景(cam1)・稜線上から谷を見下ろす(cam2)。`Docs/Baselines/Terrain/` と同じ手順(manifest + capture.ps1 + FLIP) | 既存の地形レベル(`T_Saddle` 256m 角・`T_RiverValley`)は数百 m で、km 級の影が映らない。合成なので決定的で、RendererTests の地形とも同じ生成式を使える |

- `PL_DistantShadows` のハイトマップは Python(uv)で生成した `.r16` を `zen terrain.import-heightmap` で取り込む(スクリプトはリポジトリに置く。環境パスを書かない)。
- 影の見た目の許容(稜線の自己影・ピーターパン)は、この 2 カメラの基準画像で固定する。

## 実装状況

- **M1 実装(2026-10-06)**。既定 ON(`r.Shadow.Far 1`)、FarDistance 1500、`r.Shadow.Far.NormalBias` 1.0、
  ReceiverHeight 300、CasterReach 8000。
- **2026-12-03**: 影の範囲を CVar から `DirectionalLightComponent` へ移した(場面の値。レベルに保存する)。
  `r.Shadow.Distance` → `_shadowDistance`、`r.Shadow.FarDistance` → `_farShadowDistance`、`r.Shadow.Far.ReceiverHeight` →
  `_farShadowReceiverHeight`、`r.Shadow.Far.CasterReach` → `_farShadowCasterReach`(既定値は同じ)。CVar に残るのは有効/無効(`r.Shadow.Far`)・
  補正(`r.Shadow.Far.NormalBias`)と、品質用の倍率 `r.Shadow.DistanceScale`(近景の距離に掛ける。既定 1)。
  - 描画: `Renderer/Private/Shadow/FarTerrainShadowRenderer.*`(`ShadowNode` が `ShadowMapsProduct::farShadow` として積む。地形が無い /
    太陽が地平線下なら無効)。シェーダ `Passes/FarTerrainShadow.slang`(VS が R16 高さ・R8 MaterialID を直読み。穴・端の退化は
    `ZnShaders/Terrain/NodeMask.slang` = `TerrainVertexGen.slang` と共有)。LOD は「サンプル間隔 × 間引き ≥ 2 texel」(`kFarShadowMinQuadTexels`)を満たす最も細かい段、
    ノード選択はキャスタ箱(受光箱 + 太陽側延長)との交差。頂点は 128² quad × 6。
  - フィット: `ShadowCascadeFit.h` の `FitFarShadow`(受光箱 8 隅 → 半径 + 2 texel 余白 → texel 量子化、キャスタ延長 = 高さ幅 / tan(高度)、
    深度最小幅 100m、中心スナップ)。`RendererTests FarShadowFit.*`。
  - 消費: `SceneLighting.slang` の `LightingPassConstants` 末尾に `farShadowMatrices[2] / farShadowMapIndices / farShadowParams`、
    `SampleFarShadow`(水平距離で末端フェード 0.9R→R)、`ComputeSunShadow`(遠景有効時は近景末端の直線距離フェード無し・最終段から
    遠景へ IGN ディザ昇格・分割レンジ外は遠景を直接)。`r.Shadow.Visualize` は遠景の被覆画素をマゼンタ(`kFarShadowTint`)。
  - 検証: `RendererTests FarShadowTest.*`(Full 検証 = GBV 付き、6 本: 稜線の影が CSM 外へ / 箔外キャスタ / 穴 / 近景⇄遠景の受け渡し /
    末端フェードの帯の位置 / 地形無しで ON・OFF バイト一致)。**末端フェードの曲線(線形)は 8bit 出力では検証していない**(トーンマップが
    非線形。帯の開始・終了・中点が段差でないことだけ)。
  - RenderCheck: `Scenarios/distant-shadows.json`(`PL_DistantShadows` = `Engine/Tools/RenderCheck/DistantShadows/make_level.py` が
    合成 2km 地形 + 太陽 10° を作って cook。Sandbox のアセットは git 管理外なので検証機ごとに生成)。
  - 副産物: VisBuffer リゾルブ(async compute)が地形の合成地表を bindless 直読みする依存が未宣言だった(GBV で発覚)→
    `TerrainFeature::SurfaceWrites` を `AddResolvePasses(extraReads)` で宣言。`MeshletCull.slang` の `nonuniform` 併合落ち(同一 index の
    複数キャスト)→ 関数冒頭 1 回に。`ZenShaderBuild` の依存スキャナが `__exported import` を辿っていなかった → 修正 + テスト。
  - 受光側の結線: `ApplyFarShadowLightingParams`(`PipelineCommon`)を遅延ライティング・水(`WaterNode`)・半透明(`TranslucentPass`)の
    3 か所が呼ぶ(プローブキャプチャとフォグは渡していない)。`SampleFarShadow` は深度範囲外も「被覆なし」(近景へ戻す)。
    地形の高さ範囲は LOD0 の全ノードから取る(粗い段は点サンプルの間引きで極値を落とす)。
- **性能(2026-10-07、Debug ビルド・RTX 3070・PL_DistantShadows cam2・`stats.GPU.Filter=FarTerrain`)**: `FarTerrainShadow`
  **0.371ms → 約 0.1ms**(目標 0.2ms を達成。1 フレームの読みで 0.035〜0.095ms とぶれる)。原因は 1 画素級の三角形: 格子 1 quad が
  1.9 テクセルだった(LOD は「quad ≥ 1 テクセル」で選んでいた)。`kFarShadowMinQuadTexels = 2` で「quad ≥ 2 テクセル」にすると
  1 段粗い LOD(8m quad = 3.8 テクセル)になる。穴の判定(頂点ごとに MaterialID 4 読み)を外しても 0.369ms で変わらず = 頂点の読みは
  原因ではなかった。見た目の差は cam1 で画面の 0.004%(最大差 12/255)。
  **代わりに失うもの(仮の判断・要確認)**: 粗い LOD の MaterialID はサンプルの間引きなので、格子 1 quad(この構成で 8m)より狭い穴は
  遠景の影で塞がる(以前の 4m から倍)。直すなら cook で粗い段の MaterialID を「子のどれかが穴なら穴」で縮小する(別タスク)。
- **検証の追加(2026-10-07)**: `FarShadowTest.LastCascadePromotesToFarInBandAndFallsBackOutsideFarDepthRange` — 屋根(メッシュ)の影は
  近景にしか無い = 近景を引けば影・遠景を引けば日向、を使い、行(= ビュー深度)ごとの日向の割合を見る。地面の受光面は帯の中で
  段階的(15〜85% の行が 3 行以上)、遠景の深度範囲より上の受光面(太陽 85°・+700m)は帯でも近景へ戻る(段階的な行 ≤ 1、影が分割の端まで続く)。
  `SampleFarShadow` の「深度範囲外は被覆なし」を外すとこのテストは落ちる(確認済み)。§検証の「IGN の値を CPU で再現して画素ごとに一致」
  ではなく行ごとの割合で見ている(IGN の再現は帯の位置・幅の固定値に依存して壊れやすいため)。
- **未実施**: タイムラプス(太陽を回したときのスナップのチラつき・SkyLight 再キャプチャのコスト)、基準画像(Golden)の承認、M2。
