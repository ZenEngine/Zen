# モダン Terrain 調査(GDC / SIGGRAPH / HPG / JCGT / CEDEC 公開資料)

作成: 2026-08-30。目的 = Zen に Landscape(Terrain)を導入するための技術サーベイと、本エンジン向けの推奨構成。
GPL ソースは参照していない(引用はすべて講演資料・論文・公式ドキュメント)。

---

## 0. 要約(結論先出し)

2018〜2025 の AAA コンセンサスは次の 1 本に収束している:

> **heightmap + 固定サイズタイルの quadtree + GPU 駆動 LOD 選択/カリング + indirect 1 draw + マテリアル ID splat → Procedural Virtual Texture キャッシュ**

- 公開例の最完全形は Far Cry 5 (GDC 2018)。Halo Infinite (GDC 2022) は FC4/FC5/HZD を明示的に参照して同構成、Ghost of Tsushima・MSFS・RE ENGINE(MH Wilds, CEDEC 2025)も heightmap+quadtree 系。
- Nanite Landscape(UE 5.3+)は「データ二重化(RVT/水/物理用に非 Nanite 保持)・編集後再ビルド・境界スカート依存」の代償が大きく、国内大作で地形を Nanite 化した公開例は無い。
- CBT(Dupuy HPG 2020 / Benyoub&Dupuy HPG 2024)は惑星規模・三角形単位適応の第二世代候補だが、RT BLAS・物理・編集との整合はまだ研究段階。
- **Zen への推奨**: 既存 meshlet/VisBuffer/HZB/材質 bucket をそのまま流用する「固定トポロジ heightmap meshlet パッチ + GPU quadtree LOD」。CBT/Nanite 型は将来差し込み可能な形にパッチ生成を compute に閉じておく。

---

## 1. ジオメトリ / LOD / GPU 駆動

### 1.1 Far Cry 5 — "Terrain Rendering in Far Cry 5" (Jeremy Moore, GDC 2018)
https://gdcvault.com/play/1025480/ / PDF: https://media.gdcvault.com/gdc2018/presentations/TerrainRenderingFarCry5.pdf
- 世界 10km×10km、64m セクタ 160×160、オーサリング 0.5m。ルート 2km タイル常駐、下に 6 段 quadtree。ディスク ~10,000 ノード、常駐 ~500。
- ノード payload(アトラス化): height 129×129 R16_UNORM / normal 132×132 BC3(smoothness 同梱) / albedo 132×132 BC1(1bit α = 穴) / color-mod BC1 / splat / 法線コーン。
- GPU quadtree = 160×160 R16_UINT ミップ付きテクスチャ(6 mip = 6 LOD)+ Node Description Buffer(min/max 高さ、アトラス座標、0xffff=未ロード)。
- LOD 選択 1 dispatch(LDS で 6 段走査)。**子が全部ロード済みの時だけ細分**(到着順非依存)。
- ノード → 8×8 パッチ、パッチ = 16×16 頂点、1 wavefront = 1 パッチ。frustum / HZB occlusion / 法線コーン backface を compute で。
- クラック: 4 方向 × 4bit の LOD 差をパッチ記述子にパックし、**VS で端頂点を粗いグリッド点へ吸着**。穴は VS で NaN。
- 提出 = Visible Patch List + IndirectArgs で 1 draw。GPU パイプライン合計 ~0.1ms(async)、地形全体 1.5–2ms/frame。

### 1.2 Frostbite
- "Terrain Rendering in Frostbite using Procedural Shader Splatting" (Andersson, SIGGRAPH 2007) https://www.realtimerendering.com/advances/s2007/Andersson-TerrainRendering(Siggraph07).pdf
  - quadtree cull+LOD、葉 = 33×33 固定頂点、VS で heightfield フェッチ。固定格子は破壊のため必須。隣接 LOD 差 ≤1、辺ごとに index buffer 選択(9 通り)。
- "Terrain in Battlefield 3" (Widmark, GDC 2012) https://www.gamedevs.org/uploads/battlefield-3-terrain.pdf
  - quadtree ノードに payload(height/mask/color/decoration)を持たせ、視距離 0.06m〜30km。heightfield 133×133×2B、パッチ 16×16。
  - **Procedural Virtual Texture**: 合成結果を 256×256+2 タイル、物理 4k×2k、indirection = clipmap 64×64×6 (RGBA8)。PS3: GBuffer 2.5–3ms、VT 合成 0.2–0.5ms、常駐 32MB。
  - ゲーム内リアルタイム編集を一級要件に。

### 1.3 Ghost of Tsushima
- "Samurai Landscapes" (Pohlmann, GDC 2021) https://gdcvault.com/play/1027352/ — テクスチャ/配置ルールを関数型 DSL で書き GPU バイトコード解釈。
- "Zen of Streaming" (Bentley, GDC 2021) PDF: https://media.gdcvault.com/GDC+2021/ghost_streaming_gdc2021.pdf — 200m タイル ~1300 個、Terrain 6.8GB、64×64 quad grid + quadtree + neighbor fixup、8km で float 精度注意、物理用に CPU コピー。
- "Procedural Grass" (Wohllaib, GDC 2021) https://gdcvault.com/play/1027033/ — タイル compute で草ブレード生成(地形高さ/法線を GPU サンプル)。

### 1.4 Halo Infinite — "Building Zeta Halo" (Diegert/Nellfors, GDC 2022)
https://media.gdcvault.com/GDC+2022/Speaker+Slides/Building+Zeta+Halo_Nellfors_Mikael.pdf
- ~7.5km 島。FC4 AVT / FC5 / HZD 配置を**明示的に参照**: heightmap、tile、quadtree、VT、micro displacement。
- 編集時 GPU ライブ解釈、ランタイムはコンパイル済み HLSL(2 パス)。Sculpt Graph(ノード/スプライン/Terrain Volume レイヤ/Houdini 侵食)。wetness は VT に相対高さで格納。

### 1.5 Microsoft Flight Simulator — "Designing the Terrain System" (Fuentes, GDC 2022)
https://www.asobostudio.com/files/inline-images/Designing_Terrain_System_Fuentes_Lionel.pdf
- 地球 = Mercator quadtree(Bing タイル)、2PB+ をクラウドから。RecurseRequest(画面サイズ+帯域で LoD)/RecurseDraw(手元の最良データで描画、親で代用)。
- 到着順非保証 → 2×2 粒度の任意カット(15 index buffer)+ **スカート**でクラック隠し。CPU double、GPU inverted depth。

### 1.6 汎用エンジン
- **UE Landscape**: Component ≤256×256 頂点、LOD = heightmap mip、VS で 2 LOD 間連続モーフ。section 毎 draw。
- **Nanite Landscape (5.3+)** https://dev.epicgames.com/documentation/unreal-engine/using-nanite-with-landscapes-in-unreal-engine — Proxy 単位で通常メッシュ化→標準 Nanite ビルド。編集後 rebuild 警告、LiveRebuild は非推奨。非 Nanite データ併存でストリーム 2 倍。境界穴 → Nanite Skirt。導入動機は VSM(地形が最大阻害要因)。5.4 Nanite Tessellation(変位 1 値で実行時増幅)。
- **Unity CBT 実験** "Experimenting With CBT for Large-scale Terrain" (Deliot/Dupuy et al., SIGGRAPH 2021 Advances) https://advances.realtimerendering.com/s2021/Siggraph21%20Terrain%20Tessellation.pdf — 2×2km を深さ 28 + 葉 256 三角 meshlet、sum-reduction が主コスト(4 パス 5.78ms → 最適化 1.6×)。
- **Unigine Landscape Terrain**: 適応 HW テッセレーション + Landscape Layer Map(任意サイズ・非同期)。

### 1.7 古典
- Chunked LOD (Ulrich 2002) https://tulrich.com/geekstuff/sig-notes.pdf — 独立簡略化+スカート+モーフ。
- Geometry Clipmaps (Losasso/Hoppe 2004, GPU Gems 2) https://hhoppe.com/proj/geomclipmap/ — 視点中心入れ子グリッド。複数カメラ/影と相性悪、AAA では indirection 側にのみ残存。
- CDLOD (Strugar 2010) https://aggrobird.com/files/cdlod_latest.pdf — 距離関数 quadtree + ノード内モーフでステッチ不要。
- DX11 Terrain Tessellation (Cantlay, NVIDIA 2011) — 辺ごと球投影径でテッセ係数。
- **CBT** (Dupuy, HPG 2020) https://dl.acm.org/doi/10.1145/3406186 — LEB をビットフィールド+sum-reduction で表現、split/merge が並列・atomic 不要、T-junction 構造的に無し。
- **CBT for Large-Scale Game Components** (Benyoub/Dupuy, HPG 2024) https://arxiv.org/abs/2407.02215 — halfedge に bisector、CBT をメモリプールとして使用、惑星規模 <0.2ms。KSP2 が採用公言。
- Mesh shader 連続 LOD (Englert, SIGGRAPH 2020 Talks) https://dl.acm.org/doi/10.1145/3388767.3407391 — RTIN + amplification/mesh shader、BVH ミラーを inline RT で可視判定(影の複数ビューに有利)。

### 1.8 CEDEC
- **ゼルダ TotK** (任天堂, CEDEC 2024) https://gamemakers.jp/article/2024_09_04_78145/ — BotW は heightmap+格子 VS 持ち上げ。TotK は洞窟のため**メッシュ LOD + 八分木チャンク(最小 32m 立方)**、Half-Edge Collapse で LOD 間頂点対応→チャンク内モーフ、ページ固定 2MB、SSBO 頂点共有。
- **MH Wilds** (カプコン, CEDEC 2025) https://cedec.cesa.or.jp/2025/timetable/detail/s67adbbaac8a9e/ — RE ENGINE "Ground"(heightmap 地面)を動的変形・鋭利形状へ拡張、"Foliage" インスタンス制御・天候追従。同年「自動地形テスト」(ML で浮き/沈み検出)。
- **FF7 Rebirth** (CEDEC 2024) — 自社 meshlet 描画(手作り LOD 廃止)、FarLand=HLOD、Houdini でコリジョン自動生成。地形は UE Landscape 系。
- 国内大作は heightmap + GPU 駆動カリングが主流、地形 Nanite 化の公開例は無し。

### 1.10 Cyllista Game Engine(Cygames, CEDEC「ダイナミックな変更を可能にする…プロシージャル背景制作ツールと描画機能」林氏)
ローカル資料: E:\cylista.pdf。Zen と最も近い前提(内製・PC/コンソール・GPU 駆動・非破壊・実行時合成)で、FC5/BF3/HZD を参照して組んだ実例。
- **データ**: セクタ **128m、257×257(0.5m/px、頂点=テクセル)**。高さ = アセット 32bit EXR / ランタイム R16_UNORM 無圧縮。**MaterialID R8 無圧縮**(圧縮で値が変わるのは不可)。エコトープ 129²(1m) R8、色むら 132² BC1。フォリッジ密度マップ 4 枚。ストリーミング = カメラ中心 11×11 セクタ。
- **LOD**: 2km ラージセクタ内 quadtree 5 段(128/256/512/1k/2k)。LOD1〜3 はクック時生成、LOD4 常駐。LOD 判定 = 「子の全ロード/一部ロード/未ロード」で再帰、**部分ロードのためグリッドメッシュを事前 4 分割**(FC5 の「子が全ロード時のみ細分」の緩和版)。
- **非破壊編集 = ランタイム合成**: テレインレイヤー(矩形範囲をハイト+マテリアル+密度マップごとレイヤー化、スタック・マスクブレンド・コピペ移動)、メッシュスタンプ(任意メッシュ形状を転写)、パスツール(道/川 → ハイト・マテリアル加工・デカール)。全部「入力→ハイトマップ化→ベースと合成→フォリッジ再配置」を**ランタイムで毎回合成**、地形フィックス時にアーティストがベイク。スカルプト中にテレイン/フォリッジのコリジョンも更新。
- **プロシージャルペイント**: 「分布」= Height/Slope/Cavity/Flow/Roughness を CS で 2D グレースケール化 → ルール(分布+マテリアル) → ルールセット(エコトープごと)。**未ペイント部分のみ更新**、手動部分は保護、再ペイントはブラシでクリア。
- **マテリアルブレンド**: 頂点ごと 1 マテリアル ID、4 頂点 bilinear × Albedo+NRO 2 枚 × triplanar 3 × 近遠タイリング 2 = 48 サンプル → **Biplanar**(Quilez)で 32 → 軸に垂直な面は 16、同一 ID 削減で 4n → **30m 以遠は stochastic で 1 マテリアル・1 投影軸 = 4 サンプル**(FC5 と同じ近遠分け)。
- **フォリッジ**: GPU 実行時配置(HZD 参照)。密度マップ→**事前生成の固定点群パターン(2D 座標+密度閾値、セクタにタイル、間隔でスケール)**で決定論的・一様。可視セクタのみ点群生成→**GPU radix sort(キー = レイヤ index 0〜255 + アクティブセクタ index 0〜120 を統合)**→点単位カリング描画。頂点吸着(VS でハイトマップ参照、コリジョンは未対応)。レイヤ依存関係 = 依存される側を Dependency Map にラスタライズ。遠景 = 全セクタ 1/4 解像度の常駐マップ(Jenkins 日次)+ Octahedral Impostor(内製生成ツール)。他システムへは readback(コリジョンあり層はセクタロード時、ブッシュマップはハイトフィールドコリジョンに埋め込み、円クエリは少量 readback)。
- 密度マップのノイズペイント(セルノイズ+ディストーション+2 値化)。
- **Zen に直接効く点**: (1) 257² 頂点=テクセル・境界共有と無圧縮 R16/R8 の理由付け、(2) 部分ロード対応の事前 4 分割メッシュ、(3) 「レイヤー/スタンプ/パス → ランタイム合成 → 確定時ベイク」という Edit Layer の具体形、(4) 分布 CS + ルールセット + 未ペイント保護、(5) Biplanar + 近遠 stochastic のサンプル数設計、(6) 固定点群パターン + radix sort + Dependency Map によるフォリッジ配置、(7) テレインレイヤーが密度マップも運ぶ = Terrain と Foliage の編集単位統一。

### 1.9 手法比較
| 手法 | 強み | 弱み |
|---|---|---|
| Quadtree パッチ(FC5/Frostbite/Halo/GoT/RE) | データ=テクスチャで単純、ストリーミング=LOD 単位、編集/破壊/物理共有が容易、GPU 駆動化容易、コスト予測可能 | 密度がパッチ階段状、崖は別系統、境界処理必要 |
| Geometry Clipmaps | 最小メモリ、増分更新 | 複数カメラ/影/分割ビューポートと相性悪、局所細部不可 |
| CDLOD | 連続 LOD・ステッチ不要 | occlusion/優先度と統合しにくい |
| CBT/LEB | 完全 GPU 常駐、T-junction 無し、三角形単位適応、任意メッシュ | sum-reduction コスト、深さで倍増メモリ、RT/物理/編集との整合が未成熟 |
| Nanite 型 | 統一パイプライン、崖/オーバーハング同一系 | データ二重化、編集後再ビルド、境界スカート、圧縮率劣る |

---

## 2. マテリアル / テクスチャリング / Virtual Texture

### 2.1 レイヤ重み → マテリアル ID
- Frostbite 2007: 重みをシェーダ内で slope/height から手続き計算、ペイントマスクは疎テクスチャ、ノード別シェーダ順列。
- **FC5**: splat texel = **マテリアル index + 重み**。周囲 4 texel の 4 マテリアルを bilinear 係数 × height で修正合成(高さブレンド)。レイヤ数上限なし(bindless 相性◎)。ディテール UV はワールド座標+マテリアル別 tiling。境界は最大 4 マテリアル。
- GoT: GPU DSL で slope/height/flow/noise からマテリアル分布。
- UE Landscape は重みマップ継続だが RVT キャッシュ前提。

### 2.2 Virtual Texture
- Barrett SVT (GDC 2008) https://silverspaceship.com/src/svt/ / van Waveren "Software Virtual Textures" (2012)。
- **FC4 "Adaptive Virtual Texture"** (Ka Chen, GDC 2015) https://media.gdcvault.com/gdc2015/presentations/Chen_Ka_AdaptiveVirtualTexture.pdf — 仮想 512K²、indirection 2K²(11 mip)、物理 9K²、ページ 264²(4 ボーダー、8x 異方性)。64m セクター単位で距離に応じ仮想領域を動的再割当(近傍 10 texel/cm)。indirection 32bit = PageX8/PageY8/Mip8/Debug8。**手続きデカールを VT に直接焼く**。PS4 静止 CPU 0.2/GPU 0.1ms、更新 0.5–1ms、メモリ 220MB。
- FC5: 256+4 ページ、6 page/frame、async compute で BC1/BC3 圧縮 ~1ms。近景 splat 4 マテリアル、遠景アトラス直読。崖 = stochastic triplanar 8–12 サンプル。画面空間分類(8×8 タイル 31 バリアント)。
- UE RVT https://dev.epicgames.com/documentation/en-us/unreal-engine/runtime-virtual-texturing-in-unreal-engine — BaseColor/Normal/Roughness/Mask + WorldHeight RVT。道路スプライン・デカール・任意アクタを同 VT に描き込み。メッシュ側は WorldHeight との高さ差でブレンド(岩の裾)。

### 2.3 反復隠し・ブレンド
- Heitz&Neyret "Histogram-Preserving Blending" (HPG 2018) https://inria.hal.science/hal-01824773/file/HPN2018.pdf — ガウス化 LUT + 3 サンプル分散保存。
- **Mikkelsen "Practical Real-Time Hex-Tiling"** (JCGT 2022) https://jcgt.org/published/0011/03/05/ — 前処理不要、重み指数シャープ化、法線にも適用可。1→3 サンプル。多くは近傍のみ hex、遠景はマクロ variation。
- 定石: height blend `w' = w·exp(k·h)`、急斜面のみ triplanar、低周波マクロ色/roughness 乗算、距離でディテール法線フェード。

### 2.4 手続きテクスチャリング
- **HZD "GPU-Based Run-Time Procedural Placement"** (van Muijden, GDC 2017) https://www.guerrilla-games.com/read/gpu-based-procedural-placement-in-horizon-zero-dawn — 密度ルールをグラフ化→GPU で評価、Bayer 閾値で配置、大→小の順で footprint 抑制、結果を CPU 読み戻しエンティティ化。地表マテリアルにも同ルール接続。
- FC5 "Procedural World Generation" (Carrier, GDC 2018) — Houdini Engine をエディタ内蔵、64m セクタ単位、崖/バイオーム/淡水/フェンス/霧密度をツール連鎖、ナイトリー分散生成。

### 2.5 変位・テッセレーション・動的層
- 出荷タイトルは HW テッセレーションを雪/泥など局所に限定(God of War、Batman AO GDC 2014、RDR2 は変位 RT + POM)。地形本体は quadtree 頂点密度 + POM。
- 変形 = カメラ追従の局所高さ RT(数百 m、R16)に書き込み、時間で埋め戻し。濡れ = G-Buffer 直前で roughness/albedo 修正 + 曲率/高さマスク。
- MH Wilds: Ground の動的変形 + 天候でマテリアル切替。

### 2.6 推奨テクスチャリング・スタック(bindless + deferred)
- 地形データ: height R16、**MaterialID R8 + Weight R8** 1m/texel、副マスク BC4×N(flow/curvature/wetness/snow)。マテリアル表 = 構造化バッファ(bindless idx、tiling、height scale、16–32B/層)。
- ディテール: BC7 albedo / BC5 normal / BC4 height+roughness。
- VT: FC4 型 adaptive PVT(64m セクタ、ページ 256+ボーダー、物理 8K²、BC1/BC5/BC4 プール、indirection 32bit)。焼き込みパスで height-blend/hex-tiling/マクロ variation/デカール、G-Buffer は VT 1 フェッチ + 近傍ディテール法線。
- ベイクするのは「分布(ID/マスク)」と「マクロ色」だけ。合成色/法線は VT で実行時キャッシュ(天候/季節/破壊で再焼き可)。

---

## 3. オーサリング / パイプライン / ストリーミング / 統合

### 3.1 エディタ
- BF3: ゲーム内リアルタイム編集を一級機能に(サイズが大きいと通常ツールが破綻)。
- Unity Terrain Tools (Unite 2019): ブラシは GPU(RenderTexture)、Brush Mask Filter チェーン、16bit PNG、Paint Holes。
- UE Edit Layers https://dev.epicgames.com/documentation/en-us/unreal-engine/landscape-edit-layers-in-unreal-engine — 非破壊スタック(既定 8 層)、height/weight alpha、Splines 専用層、Patches 層 = 手続き入力の受け皿。PCG(5.7 正式)で地形属性→散布。
- Halo Infinite: マルチユーザ地形ツール、Sculpt Graph。

### 3.2 データ形式・ストリーミング
- FC5: 64m セクタ、0.5m、2km ルート常駐。HZD/Jolt: 256m タイル 512²(0.5m)、境界行/列を隣接と共有。GoT: 200m タイル。TotK: 32m 立方・2MB ページ。
- 高さ精度: R16 整数 + scale/offset が主流。BC4 は段差が出るので可視高さは非圧縮、低 LOD/HZB 用途のみ圧縮。
- 大座標: UE5 LWC(double)/origin rebasing。数 km 超で原点 double、描画/物理はタイル相対 float。

### 3.3 物理(Jolt HeightFieldShape)
https://jrouwe.github.io/JoltPhysics/class_height_field_shape_settings.html / https://github.com/jrouwe/JoltPhysics/discussions/523
- サンプル数 2 の冪、BlockSize、bitsPerSample 1〜16 でブロック圧縮、**cNoCollisionValue で穴**、(N-1)² の material index/quad、SetMaterials で後差替え。
- 描画と物理を同一解像度・同一タイル、境界共有。タイル = 1 Body を Add/Remove でストリーミング。小タイルなら MeshShape の方が有利な場合あり。

### 3.4 植生
- HZD 配置(上記)、GoT 草(タイル compute)、BF3 は quadtree payload、RE ENGINE Foliage。
- 共通: 地形高さ/法線/タイプマップを GPU でサンプルし、既存インスタンス描画経路へ流す。

### 3.5 水/海岸線
- Sea of Thieves (SIGGRAPH 2018 Talks) / AC IV (GDC 2014) / HFW (GDC 2022)。
- 共通形: cook 時に海岸線 SDF/shore distance を地形側で生成し、波減衰・泡・flow map・深度ブレンドを駆動。

### 3.6 道路/スプライン
- UE Landscape Splines = Edit Layer として高さ/重みを非破壊焼き込み + スプライン変形メッシュ。FC5 は Houdini で道路/川/フェンス生成。

---

## 4. 次世代動向(Nanite / CBT / mesh shader / RT)

- Nanite Materials (Wihlidal, GDC 2024) https://media.gdcvault.com/gdc2024/Slides/GDC+slide+presentations/Nanite+GPU+Driven+Materials.pdf — VisBuffer 64bit atomic、materialId→深度転写→DEPTH_EQUAL、64×64 タイル分類、空 bin 圧縮で ~1ms 削減。地形の多層マテリアルは bin 上で PS 内ブレンド。
- RT: DXR procedural primitive は inline RayQuery 不可 → **inline RT 前提なら三角形 BLAS 一択**。クラスタ LOD と BLAS の同期問題(cluster-group 単位 BLAS、フレーム分散ビルド、保持期間で安定化)。UE は Fallback Mesh + screen trace、5.5〜ネイティブ Nanite RT。
  - 帰結: 地形は**ラスタ LOD と独立に粗い固定 LOD チャンク BLAS**を持ち更新しないのが安定。近傍のみ高解像度 BLAS を差し替え。
- VSM/HZB: 地形は VSM のワースト(巨大・多ページ交差)。CSM+SDSM ならこの問題は小さい。パッチ AABB(xz + min/max 高さ)で main view と同じ 2 パス HZB カリングをカスケードにも適用。
- AMD Work Graphs mesh nodes (2024): work graph から mesh node を直接起動して地形/植生生成。

---

## 5. Zen への推奨構成

> **実装の真実は `Terrain.md`**(2026-08-30 M1 実装済み)。§5.1 の「手続き頂点(頂点バッファなし)」は、meshlet 頂点 16B パックと cook 済み resolve DXIL の凍結契約を保つため「GPU 生成 16B 頂点バッファ + `MeshInstance::vertexBufferOverrideSrv` 差し替え」に置換した。

前提: source→cooked(AssetSystemV2)、C#/Avalonia エディタ + IPC 埋め込み C++ ビューポート、Jolt、meshlet(64v/124t)VisBuffer + 材質 bucket count buffer + HZB + DXR inline + CSM/SDSM。

### 5.1 ジオメトリ: 固定トポロジ heightmap meshlet パッチ + GPU quadtree LOD
- 理由: (1) 既存 meshlet cull/VisBuffer/bucket/HZB が無改造で流用できる。(2) 編集時に毎フレーム変わる地形は「heightmap テクスチャ更新だけ」で済む方式が事前クラスタ化(Nanite)より圧倒的に有利。CBT も即応だが三角形位相が毎フレーム変わり RT/物理/ピッキング安定性で劣る。(3) inline RT = 三角形 BLAS 必須なのでチャンク別固定 LOD BLAS が素直。(4) CSM+SDSM は地形の大面積が致命傷にならない。
- 再利用: meshlet cull CS(AABB = xz 範囲 + per-patch min/max 高さ)、VisBuffer ラスタ、材質 bucket/count buffer、HZB、CSM/SDSM フィット、RenderTextureSystem ストリーミング、DrawListTag。
- 新規:
  - (a) quadtree LOD 選択 CS: カメラ距離→ノード分割、隣接 LOD 差 ≤1、「子が全部ロード済みの時だけ細分」、出力 = PatchList + indirect count。
  - (b) 地形専用 mesh 経路: 頂点は**手続き生成**(patch id + lane → xz、高さ = heightmap SRV)、端頂点は隣接 LOD へ吸着(FC5 式、4bit×4 方向)。既存 meshlet がバッファ頂点なら「meshlet 種別」1bit で分岐。
  - (c) VisBuffer 解決の terrain material: bucket は "terrain" 1 個(必要なら 2〜4)。パッチ内 lane からバリセントリックを解析的に復元。
  - (d) RT: チャンク単位 BLAS(LOD 固定、dirty→フレーム分散再ビルド)、TLAS には可視チャンクのみ。
  - (e) 動的変形: heightmap 部分更新 + min/max 再計算 + BLAS 遅延再ビルド。
- 崖/洞窟/オーバーハングは通常の meshlet メッシュ(FC5 手続き崖・TotK 方式)。heightmap の穴は α/NaN + Jolt cNoCollisionValue。

### 5.2 GPU データレイアウト(案)
- `TerrainChunk` SoA(1 チャンク = 例 256×256 サンプル / 64m〜128m): `float2 originXZ; float2 sizeXZ; uint heightTex; uint splatTex; float minH, maxH; uint blasIndex; uint flags;`
- `HeightTex`: R16_UNORM チャンク別 + mip(mip = LOD 段のサンプル源、SPD で min/max mip 生成→HZB 同形)。法線は解決パスで差分導出(頂点法線なし)。
- `PatchList`: `chunkId:16 | lod:4 | px:6 | py:6` + `neighborLodDelta[4]` パック。count buffer は既存 bucket 形式。
- meshlet 定義: 静的 1 種(8×8 頂点 = 64v、7×7×2 = 98t、スカート込み ≤124t)。`patchIndex` を cluster id として VisBuffer に書く。
- 解決用: `TerrainLayer[]`(albedo/normal/ARM bindless idx、tiling、height-blend、16–32B)、MaterialID R8 + Weight R8、副マスク BC4。
- `ChunkBlas[]`(固定 LOD、dirty ビット)。
- 将来 CBT: chunk を「ベース三角形」とみなし bisector プールを別 buffer に持ち、出力を同じ PatchList/meshlet 形式に整形して流す。

### 5.3 テクスチャリング
- §2.6 のスタック。VT は MVP では省略可(splat 4 マテリアル直接合成)→ 後段で adaptive PVT 追加。オブジェクト裾ブレンド・道路・デカールは VT 導入時に同 VT へ。

### 5.4 データモデル / パイプライン
- Source `TerrainAsset`: 原点(double)+ セクタグリッド(64m)+ セクタ別 R16 高さ(0.5m → 129²、境界共有)+ MaterialID/Weight + 副マスク + hole mask + **Edit Layer stack**(疎なセクタ差分、height/weight alpha)+ スプライン/パッチ層。名前キー(ZTFS)、ピクセルは bulk。
- Cooked(relocatable product、セクタ単位): 合成済み高さ + mip、法線/マスク、Jolt HeightFieldShape(同解像度、hole、materialIndex/quad)、海岸線 SDF、配置 density map。cook は GPU で層合成→CPU 読み戻し。
- エディタ⇔ランタイム: ブラシはランタイム GPU 実行。エディタは「ブラシ Operation」を IPC 送信、ランタイムが層テクスチャを更新しダーティ矩形を返す。undo = ダーティ矩形スナップショット ring。保存時はダーティセクタのみ source 書戻し。Houdini/Gaea = heightmap/mask の import-as-layer(ディレクトリ出力契約)。
- ストリーミング: セクタ quadtree、視点距離で LOD/常駐(HZB/meshlet cull と同じ view 中心)。Jolt はセクタ = 1 Body。±8km を初期スコープ(原点 rebase 不要)。

### 5.5 マイルストーン
1. **MVP**: 単層 R16 セクタ地形 + quadtree LOD CS + 手続き頂点 meshlet 経路 + VisBuffer terrain bucket(splat 4 マテリアル直接合成)+ Jolt heightfield 同解像度 + import(PNG16/EXR)+ cook。
2. **編集**: GPU スカルプト/ペイント over IPC、undo、hole、MaterialID/Weight ペイント、疎保存。
3. **非破壊**: Edit Layer stack、スプライン層(道路焼き込み)、Houdini 往復 import。
4. **ストリーミング/RT**: セクタ常駐/LOD mip、HLOD 代理、物理チャンク、海岸線 SDF、チャンク BLAS。
5. **VT + 品質**: adaptive PVT、hex-tiling、オブジェクト裾ブレンド、デカール焼き込み。
6. **プロシージャル/動的**: density map グラフ + GPU 配置(→Foliage)、草、変形 RT/濡れ/雪(MH Wilds Ground 相当)。

---

## 6. 参考 URL 一覧(主要)
- FC5 Terrain: https://gdcvault.com/play/1025480/ / FC5 Procedural World: https://www.gdcvault.com/play/1025557/
- FC4 AVT: https://gdcvault.com/play/1021761/
- Frostbite 2007: https://www.realtimerendering.com/advances/s2007/Andersson-TerrainRendering(Siggraph07).pdf / BF3: https://www.gamedevs.org/uploads/battlefield-3-terrain.pdf
- GoT Samurai Landscapes: https://gdcvault.com/play/1027352/ / Streaming: https://media.gdcvault.com/GDC+2021/ghost_streaming_gdc2021.pdf / Grass: https://gdcvault.com/play/1027033/
- HZD Placement: https://www.guerrilla-games.com/read/gpu-based-procedural-placement-in-horizon-zero-dawn
- Halo Infinite Zeta Halo: https://media.gdcvault.com/GDC+2022/Speaker+Slides/Building+Zeta+Halo_Nellfors_Mikael.pdf
- MSFS Terrain: https://www.asobostudio.com/files/inline-images/Designing_Terrain_System_Fuentes_Lionel.pdf
- UE Nanite Landscape: https://dev.epicgames.com/documentation/unreal-engine/using-nanite-with-landscapes-in-unreal-engine / RVT: https://dev.epicgames.com/documentation/en-us/unreal-engine/runtime-virtual-texturing-in-unreal-engine / Edit Layers: https://dev.epicgames.com/documentation/en-us/unreal-engine/landscape-edit-layers-in-unreal-engine
- Nanite Deep Dive: https://advances.realtimerendering.com/s2021/Karis_Nanite_SIGGRAPH_Advances_2021_final.pdf / Nanite Materials GDC 2024: https://media.gdcvault.com/gdc2024/Slides/GDC+slide+presentations/Nanite+GPU+Driven+Materials.pdf
- CBT 2020: https://dl.acm.org/doi/10.1145/3406186 / CBT 2024: https://arxiv.org/abs/2407.02215 / Unity CBT Terrain: https://advances.realtimerendering.com/s2021/Siggraph21%20Terrain%20Tessellation.pdf
- Mesh shader terrain: https://dl.acm.org/doi/10.1145/3388767.3407391
- CDLOD: https://aggrobird.com/files/cdlod_latest.pdf / Geometry Clipmaps: https://hhoppe.com/proj/geomclipmap/ / Chunked LOD: https://tulrich.com/geekstuff/sig-notes.pdf
- Hex-tiling: https://jcgt.org/published/0011/03/05/ / Histogram-preserving: https://inria.hal.science/hal-01824773/file/HPN2018.pdf
- Jolt HeightField: https://jrouwe.github.io/JoltPhysics/class_height_field_shape_settings.html / https://github.com/jrouwe/JoltPhysics/discussions/523
- CEDEC 2025 MH Wilds: https://cedec.cesa.or.jp/2025/timetable/detail/s67adbbaac8a9e/ / 自動地形テスト: https://cedec.cesa.or.jp/2025/timetable/detail/s67a1d97d20aea/
- CEDEC 2024 TotK: https://gamemakers.jp/article/2024_09_04_78145/ / FF7R: https://cedec.cesa.or.jp/2024/session/detail/s660146be981eb/
- Batman AO Snow: https://gdcvault.com/play/1020177/ / Sea of Thieves: https://history.siggraph.org/wp-content/uploads/2022/09/2018-Talks-Ang_The-Technical-Art-of-Sea-of-Thieves.pdf
