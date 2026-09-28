# Horizon Zero Dawn(Decima)公開講演 vs Zen: グラフィックス差分表

作成: 2026-09-05
目的: Guerrilla Games が公開した Horizon Zero Dawn(以下 HZD)関連の技術講演を一次資料として読み、
Zen の現状(Docs/Design + Renderer/Shaders 実装)と突き合わせて「足りていないもの」を列挙する。
方針: 講演資料は概念参照のみ(コード引用はしない。既存ポリシー)。

## 0. 参照した一次資料

| 年 | 講演 | 主題 | 入手 |
|---|---|---|---|
| SIGGRAPH 2015 | The Real-time Volumetric Cloudscapes of Horizon Zero Dawn(Schneider) | Nubis 初代 | E:\Cloud(既読・`VolumetricClouds_NubisGap.md` で差分管理済) |
| GDC 2017 | GPU-Based Run-Time Procedural Placement in Horizon Zero Dawn(van Muijden) | GPU 配置 | guerrilla-games.com PDF |
| SIGGRAPH 2017 | Nubis: Authoring Real-Time Volumetric Cloudscapes with the Decima Engine(Schneider) | Nubis 2 | E:\Cloud(既読) |
| SIGGRAPH 2017 | Decima Engine: Advances in Lighting and AA(de Carpentier / Ishiyama) | 球面積光源・高さフォグ・2 フレーム TAA・チェッカーボード | guerrilla-games.com PDF |
| GDC 2018 | Between Tech and Art: The Vegetation of Horizon Zero Dawn(Sanders) | 植生(風・アルファ・シェーディング・LOD・影) | GDC Vault PDF |
| GDC 2018 | Deformable Snow Rendering in HZD: The Frozen Wilds(Örtegren) | 変形する雪 | **スライド未公開(Vault 動画のみ)**。本表では概要レベル |
| GDC 2022 | Adventures with Deferred Texturing in Horizon Forbidden West(McLaren) | 植生の VisBuffer + compute シェーディング + VRS | GDC Vault PDF(後継作。HZD 植生系の到達点として参照) |
| SIGGRAPH 2022 | Nubis, Evolved / Rendering Water in HFW(Malan) | 雲 / 水 | 雲は既読。水は `Ocean.md` M2 残と重なるため本表では簡記 |

HZD 期の講演は「雲」「配置」「植生」「ライティング/AA」の 4 本が実質すべてで、
うち雲は別文書で管理済。以下は残り 3 本 + 後継の差分。

## 1. 総括(結論)

Zen は **ライティング基盤(deferred/clustered/CSM+SDSM/プローブ/SSR/SSS/大気/froxel フォグ/雲/TAA/DOF/MB/Bloom/ACES)**
と **GPU 駆動ジオメトリ(meshlet VisBuffer + SW ラスタ + Masked バケット)** は HZD 相当かそれ以上の項目が多い。
一方、HZD の「オープンワールドの自然」を成立させている **コンテンツ側パイプライン** がほぼ丸ごと無い。

足りていないものを大きい順に並べると:

1. **植生システム一式**(風フィールド・植生シェーダ・両面法線規約・葉の透過・SDF アルファ + カバレッジ保存 mip・別体シャドウキャスタ・ビルボード LOD)。
2. **GPU 実行時プロシージャル配置**(WorldData 2D マップ群 → 密度マップ → ディザ離散化 → 配置。エコトープ概念)。
3. ~~球面積光源の GGX 近似~~(2026-09-06 代表点法 + Newton 精緻化で実装)。
4. **遠景シャドウ(ハイトフィールド由来の距離カスケード)+ カスケード間クロスフェード + 主人公専用カスケード**。
5. **変形雪 / 地表インタラクション**(Frozen Wilds)。
6. AA/解像度: 2 フレーム TAA の「入力のみ再利用」思想・シャープニング・チェッカーボードは PC 向けには優先度低。代わりに **アップスケーラ不在** が実質の穴。

## 2. 講演別 差分表

凡例: ◎ = 同等以上 / △ = 部分的 / ✕ = 無い / — = 対象外

### 2-1. Decima Engine: Advances in Lighting and AA(SIGGRAPH 2017)

| HZD の手法 | 要点 | Zen 現状 | 判定 |
|---|---|---|---|
| 球面積光源(GGX 対応) | 点光源のライトベクトルを光源円周へ曲げる。Karis 法を初期値に、N·H² を最大化する φ を Newton 1 反復で解く。roughness で半径を縮める補正、正規化は暫定 | **2026-09-06 実装**: `PointLight/SpotLight` に `sourceRadius`(m)。`DeferredCommon.slang` `SphereLightSpecularDir`(Karis 代表点: 反射ベクトルに最も近い球面上の点)+ `SphereLightEnergy`((α/α')²・α'=α+r/(2d))。拡散/減衰/影は中心点のまま。GpuPointLight 48B。**Newton 精緻化済**: 円錐縁の φ で N·H の停留条件を Karis 点から 1 反復(悪化時は初期値へ戻す)。roughness で半径を縮める補正は未 | ◎ |
| 解析的高さフォグ(単一スケールハイト・単散乱の閉形式)+ 事前計算大気 LUT(Sun/Sky LUT 化)との階層合成 | LUT から太陽光・天空光をフォグへ供給。「写実の aerial perspective と演出的な色付きフォグを 1 モデルで」 | 大気 = Hillaire 型 LUT(Transmittance/MultiScat/SkyView/AerialPerspective)。高さフォグ = froxel(`VolumetricFog.md`: 指数高さ密度・局所ボリューム・CSM/雲影/クラスタ受光・時間再投影)。**閉形式の解析フォグは無いが、froxel が上位互換**。maxDistance 以遠は AP LUT に接続済 | ◎ |
| 2 フレーム TAA | 前フレームの**出力ではなく入力**だけを再利用(ゴースト尾を根絶)。奇数フレームは水平、偶数は垂直にピクセル境界へジッタ。FXAA → 4 タップ負ローブ再標本化(局所コントラスト依存シャープ)→ 履歴 50/50 or 棄却 | Halton ジッタ + 履歴蓄積(blend 0.9)+ 分散クリップ + Catmull-Rom(`TaaResolve.slang`)。FXAA は LDR 後段に別途あり。**シャープニング無し・薄いジオメトリ向けの短履歴モード無し** | △(設計思想が違う。Zen は一般的な蓄積型) |
| チェッカーボード 2160p + tangram リゾルブ | ピクセル**角**を 50% 描画、FXAA を 45° 回転バッファで実行、YCoCg、2 フレームで 4 サンプル | 無し。PC 前提なので同手法は不要だが、**FSR/DLSS/XeSS 等の時間的アップスケーラも無い**(`r.RenderScale` はクランプ未) | —/✕(アップスケーラとして) |

### 2-2. GPU-Based Run-Time Procedural Placement(GDC 2017)

| HZD の手法 | 要点 | Zen 現状 | 判定 |
|---|---|---|---|
| WorldData(2D マップ群) | 高さ 3 層(地形/オブジェクト/水)・侵食(wear/flow/deposition)・cavity・水流/渦度・配置密度(BC7)・バリエーション・エコトープ A-H・Topo(道路/水/オブジェクト)。全て生成可・全てペイント可。~4MB/km² | 地形 = ハイトマップ + マテリアル ID のみ(`Terrain.md` M1)。侵食/流れ/cavity 等の派生マップ無し。ペイント基盤(M2 = IPC ブラシ)は未 | ✕ |
| エコトープ | 環境記述の単位。アセット種・分布・色付け・天候・エフェクト・音・野生動物を束ねる | 概念無し | ✕ |
| 配置グラフ → レイヤーへ平坦化 → 中間形式へコンパイル → 最適化・マージ | アーティストがノードで密度ロジックを書く | マテリアル/エフェクトの「グラフ→cook」経路はあるので流用可能。配置グラフ自体は無し | ✕(土台あり) |
| DENSITYMAP(単一レイヤーの密度テクスチャ生成。mip 付き WorldData 参照) | | 無し | ✕ |
| GENERATE(ディザ離散化) | 専用ツールで生成した均一分布パターン(2D 距離最大化・footprint スケール)を wavefront 単位で評価。範囲/しきい値/位置/法線/ステージング。~10µs | 無し | ✕ |
| PLACEMENT(基底・AABB 生成 → CPU へコピー) | ~7µs | 無し | ✕ |
| 衝突解決 = レイヤードディザ | 同 footprint のレイヤーは密度マップに 2 値を持ち両側しきい値。異 footprint は read-back 依存 | 無し | ✕ |
| 64 パイプライン同時実行・決定的・局所安定 | 100k+ オブジェクト・250µs 平均 | 無し | ✕ |

補足: Zen の meshlet 経路はインスタンス数の多い植生には向いている(GPU 駆動カリング・Masked バケット)。
配置システムが吐く「行列列 + アセット ID」を `MeshFeature` のインスタンスとして流し込む結線が最短経路になる。

### 2-3. Between Tech and Art: The Vegetation of HZD(GDC 2018)

| HZD の手法 | 要点 | Zen 現状 | 判定 |
|---|---|---|---|
| グローバル風フォースフィールド | compute ~150µs。カメラ周辺ローカル。物理特性はベイク。4 種スプリング設定(Trees/Plants/Grasses/Special=旗・布) | 風は雲(`wind`)と海洋スペクトルにしか存在しない。汎用風フィールド無し | ✕ |
| 木の頂点プログラム(3 階層) | 幹の曲げ(高さ)・枝(幹からの距離)・葉(枝からの距離、16³ simplex ノイズ)+ 頂点 AO・index/offset を頂点属性に持つ | マテリアルの WPO はあるがノードは基本演算のみ(`VertexNormal/VertexColor/ObjectPosition/WorldPosition` 系ノード無し)。植生用頂点データ規約無し | ✕ |
| 草の頂点プログラム | 環境動き(大/小スケール sin)・**カメラ傾け**・**地面追従(ハイトマップ参照)**・距離で動き縮退 + 頂点を地面へ押し込む LOD | 無し | ✕ |
| 深度プライム | depth-only アルファテスト → EQUAL で G-Buffer(overdraw 0%) | VisBuffer 経路が同等以上(可視ピクセルのみマテリアル評価)。レガシー raster 経路は pre-pass 無し | ◎(VisBuffer) |
| SDF アルファ + **カバレッジ保存 mip チェーン** | ヒストグラムで元カバレッジに一致する点 P を求め 0.5/P でスケール。小アセット/草は 256×128 でキャッシュに載せる | `MipGenSettings` は標準のみ。カバレッジ保存無し。SDF アルファのオーサリング無し | ✕ |
| G-Buffer: **Translucency Amount / Diffusion** | 葉の透過(背面光・視線角・albedo 最大輝度・厚み・AO・ブースト) | G-Buffer0 α = シェーディングモデルの枡はある(肌 SSS 済)。**Foliage/TwoSidedFoliage 型の透過モデル無し** | ✕ |
| 両面描画の法線規約 | 正しく反転(植物・松)/ 意図的に「間違って」反転 + 頂点法線調整 + ビュー空間 Z の abs(草・樹冠) | マテリアルに TwoSided 無し(`MaterialBlendMode` = Opaque/Masked のみ。カリングは PSO 固定) | ✕ |
| 色付けテクスチャ配列(U=アセット種、V=WorldData 由来、W=エコトープ) + Illuminate ブレンド | | 無し(配置/WorldData 依存) | ✕ |
| 反射率 4% 固定・roughness は AO/透過テクスチャで変調 | | マテリアルで表現可能 | ◎ |
| LOD: 木 5 段(~10k → ビルボード 12 tri)・植物 4 段・草 3 段。LOD4 でビルボードをフェードイン | | 離散 LOD は SkinnedMesh のみ。meshlet 経路に LOD 段はあるがビルボード/インポスタ無し | △ |
| 影: 4 カスケード(**主人公専用 1024** / 8m 2048 / 80m 2048 / **1.5km ハイトフィールド距離カスケード 1536**)+ **クロスフェード** | | CSM 4 段 + SDSM。距離カスケードは通常メッシュ。専用カスケード・ハイトフィールド遠景影・カスケード間ブレンド無し | △ |
| 植生の**別体シャドウキャスタ** | S1 = LOD3 視覚メッシュ(アルファ・アニメ有り・depth-only)/ S2 = さらに粗く非アルファ・非アニメ | シャドウは視覚メッシュと同一(Masked は discard 入り PS) | ✕ |

### 2-4. Deformable Snow(GDC 2018、Frozen Wilds)

| HZD の手法 | Zen 現状 | 判定 |
|---|---|---|
| 変形ハイトマップ(カメラ周辺の移動する RT)へ足跡/軌跡を書き、テッセレーション/頂点変位 + 法線再計算 + 雪面 SSS 風シェーディング | 地形は頂点 GPU 生成(`TerrainVertexGen`)なので変位テクスチャ 1 枚を足す土台はある。書き込み側(キャラ接地・軌跡)・法線再構築・雪マテリアルは無し | ✕ |

### 2-5. Adventures with Deferred Texturing in HFW(GDC 2022、後継)

| HFW の手法 | Zen 現状 | 判定 |
|---|---|---|
| 32bit VisBuffer(micro batch 16bit + prim + instance)→ 分類 → 128×128 ルーズタイル + wave 単位コマンド → シェーダ別 1 DispatchIndirect | 2026-09-28 にコンピュートリゾルブ化: 128×128px タイル単位で同じバケットの **2×2 quad** を詰め、バケット毎 1 DispatchIndirect(64 レーン = 16 quad が満杯)。画素でなく quad 単位なのは加工 UV の暗黙微分を保つため(RenderPipeline.md §2-1-g)。頂点は依然として画素ごとに 3 頂点変換(リングバッファ無し) | ○ |
| 頂点をリングバッファへ別 compute パイプで変換(アニメ植生対応) | スキニングは compute で事前変換(`Skinning.slang`)。WPO は meshlet 経路と両立(memory: Masked+WPO 済) | ◎ |
| async compute でシャドウ描画の隙間に植生シェーディング | RenderGraph は async compute 対応(`AsyncComputeScope`)。`r.VisBuffer.ResolveAsync` でリゾルブ全体をシャドウのラスタと重ねる(Sponza 1080p で −0.16〜0.24ms。既定 Off) | ○ |
| **VRS(2×2 等)で植生を可変レート**シェーディング | 無し | ✕ |

## 3. 実装優先度(提案)

依存関係と効果で並べる。1〜3 は互いに独立、4 以降は 1 の上に乗る。

1. **マテリアル面の穴を埋める(小・独立)**
   - TwoSided(+ 法線反転規約 2 種)・Foliage 透過シェーディングモデル(G-Buffer0 α の枡に追加)。
   - 頂点属性ノード(VertexColor / VertexNormal / ObjectPosition / WorldPosition / PerInstanceRandom)。
   - 球面積光源: `sourceRadius` を Point/Spot に追加し、`Brdf.slang` で N·H² 最大化(Karis 初期値 + Newton 1 反復)。
2. **テクスチャ cook: SDF アルファ / カバレッジ保存 mip**(`MipGenSettings` に追加。C# 側のみで完結)。
3. **影の拡張**: カスケード間クロスフェード → 遠景ハイトフィールド影(Terrain 高さから直接) → 主人公専用カスケード。
4. **植生 M1**: グローバル風フィールド(compute・カメラ周辺 3D or 2D)+ 木/草の頂点プログラム(WPO 生成側に組み込み)+ 別体シャドウキャスタ + ビルボード LOD。
5. **配置 M1**: WorldData(まず密度マップ 1 枚をペイント可能に)→ DENSITYMAP/GENERATE/PLACEMENT の 3 compute → `MeshFeature` インスタンス投入。決定的・局所安定を最初から契約に。
6. **変形雪**: 地形の変位 RT + 書き込み側(Physics 接地イベント)。
7. **アップスケーラ**(FSR 系 or 自前 temporal upscale)。TAA と統合する形で。VRS は植生実装後に検討。

## 4. 参考 URL

- https://www.guerrilla-games.com/read/decima-engine-advances-in-lighting-and-aa
- https://www.guerrilla-games.com/read/gpu-based-procedural-placement-in-horizon-zero-dawn
- https://www.gdcvault.com/play/1025530/Between-Tech-and-Art-The(PDF: media.gdcvault.com/gdc2018/presentations/gilbert_sanders_between_tech_and.pdf)
- https://gdcvault.com/play/1027553/Adventures-with-Deferred-Texturing-in
- https://advances.realtimerendering.com/s2017/
- https://advances.realtimerendering.com/s2022/SIGGRAPH2022-Advances-Water-Malan.pdf
