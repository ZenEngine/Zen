# UE のシーンを Zen で再現して見比べる(最初の対象: Venice)

作成: 2026-10-08 / 状態: P0・P1 済み、P2 ほぼ済み(マップ全体を Zen へ取り込み・4 視点で幾何と法線の一致を確認)。所見は `UeSceneComparison_Findings.md`

## 1. 目的と、目的でないもの

**目的**: UE で作られた実戦規模のシーンを Zen に持ち込み、同じ視点・同じ条件で撮って並べる。差から次の 2 つを見つけて直す。

- **機能不足**: Zen に無い / 足りない描画機能(例: Zen に無い影の方式、マテリアルの層)。
- **不具合**: Zen にある機能が正しく描けていないもの(例: 法線の向き、ガンマ、ミップ、ライトの減衰、ちらつき)。

**目的でないもの**

- UE と画素一致させること。差は「分類して説明できる」状態をゴールにする(§6)。
- UE の機能を同じ方式で作り直すこと。Zen での解き方は各機能の設計書で決める。
- 性能比較(最後の段で任意。§8 P5)。

## 2. 約束(法務・リポジトリ)

- アセットは購入品で Zen への持ち込みは可(ユーザー確認済み)。**変換したアセットも書き出しもリポジトリに入れない**(git 管理外の作業フォルダ。Bistro と同じ扱い)。
- **UE のソース(C++・シェーダ・プラグインのコード)は読まない**。使うのは UE の公開 Python API と MCP の `describe_toolset` が返す情報、
  そして**撮った絵と数値**だけ。比べた結果から Zen の実装を考える。
- UE の MCP 経由で LLM に渡るデータは UE EULA §6(e) の Licensed Technology。**claude.ai の「Claude の改善に協力する」がオフ**であることを使う前に確認する。
- コード・スクリプトに環境の固定パスを書かない(UE のインストール先・プロジェクトの場所・書き出し先は引数で渡す)。

## 3. 対象シーンの棚卸し(2026-10-08 時点・ファイルから読める範囲)

`Content/Venice`(約 12GB・`.uasset` 約 2,200)。親マップ `Demo/Maps/L_Venice_01_01_P` + サブレベル:

| サブレベル | 中身(名前表に出るクラス) |
|---|---|
| `L_Environment_01_01`(35MB) | 本体。Packed Level Actor・Level Instance・Foliage・PCG・Decal・Niagara・Point/Spot/Rect ライト |
| `L_Environment_01_02_PCG` | PCG の生成結果(PCGManagedISM・Spline) |
| `L_Environment_01_03_DemoLevel` | BlockingVolume 主体(見た目には効かない見込み) |
| `L_Environment_01_04_Indoor` | 屋内。HISM・Foliage・Decal |
| `L_Lighting_01_01_Day` / `_02_Overcast` / `_03_Sunset` | Directional・SkyLight・SkyAtmosphere・VolumetricCloud・ExponentialHeightFog(Volumetric Fog)・PostProcessVolume |
| `L_Sound_*` | 音のみ(対象外) |

プロジェクトの描画設定(`Config/DefaultEngine.ini`): Lumen GI + Lumen 反射・Virtual Shadow Map・ハードウェア RT・
Substrate・メッシュ距離場。Runtime Virtual Texture を参照するアセットはフォルダ内に 42 個あるが、**このマップの親マテリアルは RVT を使っていない**(下)。

### 3.1 P1 の棚卸し結果(2026-10-08・`Engine/Tools/UeSceneExport/ue_inventory.py`)

エディタの既定で読み込まれる構成(親 + Environment 4 本 + 昼 + 音)。曇り・夕方は単独で読んだ。

| 項目 | 値 |
|---|---|
| アクタ | 17,706(`L_Environment_01_01` が 16,759。StaticMeshActor 15,318・GroupActor 1,047・DecalActor 280) |
| Level Instance | 312 個、**すべて Packed**(中身は ISM として取れる。入れ子の展開は不要) |
| メッシュ | 441 種(**Nanite 420**)・インスタンス 44,287・LOD0 の三角形はシーン全体で約 8,200 万 |
| コンポーネント | StaticMesh 21,415 / ISM 4,860 / HISM 307 |
| マテリアル | MI 283 → **親マテリアルは 14 個だけ**(下表) |
| テクスチャ | 471 |
| ライト | 昼: Directional(20,000 lux・5500K・角度 0.54°・Movable)+ SkyLight(シーンのキャプチャ・1.3)+ ローカル光 3 個(Spot / Rect / Point・cd・Stationary)。IES・ライト関数は無し |
| 環境 | 昼: SkyAtmosphere・VolumetricCloud(エンジン既定の雲マテリアル)・ExponentialHeightFog(Volumetric Fog あり)・PostProcessVolume(露出 EV 10.8〜15・Bloom 0.2・Film の slope/toe・ビネット 0.45・MB 0.1) |
| 曇り | Directional 1,000 lux・角度 4°・大気と雲は無し・フォグ濃い・雨の BP・彩度とミッドトーンを 0.95・色収差 0.05 |
| 夕方 | Directional 1,000 lux・3000K・**発光する板のライト 37 個**(Lumen GI 頼みの照明)・霧の Niagara 5 |
| Decal | 280(汚れ・水たまり・アーチの汚し) |
| Niagara | 鳥 8・霧 4(昼) |
| カメラ | Level Sequence はゴンドラのアニメ 1 本だけ = **比較用の視点は手で選ぶ** |

親マテリアル(MI の数・主な中身。中身は依存アセットから読んだもので、グラフは読んでいない):

| 親 | MI | 種類 | 中身の手がかり |
|---|---|---|---|
| `m_BaseMaterial_01_01` | 207 | Opaque | Albedo / Normal / Masks。明るさ・コントラスト・彩度の調整、粗さを拡散色から作るスイッチ、**MPC で雨の濡れ**(`MF_RainWetness`) |
| `m_BaseMaterial_01_06_RMA` | 29 | Opaque | 上 + RMA パック・法線の重ね(`BlendAngleCorrectedNormals`)・`MPC_Lights` |
| `m_BaseMaterial_01_05_Masked` | 10 | Masked・両面 | 上 + 布の風(WPO)・`DitherTemporalAA` |
| `m_Fog_01_01` / `m_LevelEnd_01_01` | 17 / 4 | 半透明・Unlit | 霧の板(BP が動的 MI を作る) |
| `m_RiverWater_01_01` | 3 | Opaque(142 ノード) | 水面。波の法線・泡・雨の波紋・空のテクスチャの映り込み |
| `m_Window_01_01_Interiors` | 2 | Opaque | **室内の擬似表示(インテリアキューブマップ)**・ブラインド |
| `m_Glass_01_01_transparent` | 3 | 半透明 | ガラス |
| `m_BaseMaterial_01_02_Emissive` | 2 | Opaque | 発光 |
| `m_Foliage_01_02` / `_02_02` | 1 / 1 | Masked・**Two Sided Foliage** | 葉の透過(`_ss` テクスチャ) |
| ほか | 3 | — | エンジン既定(`M_GreyBall`・`WorldGridMaterial`・`m_Window_01_01`) |

棚卸しの出力(`inventory.json`)は作業フォルダに置き、リポジトリには入れない。

## 4. 全体の形

```
UE(AIProject)                         書き出しパッケージ(git 管理外)          Zen
 ├ Python エクスポータ ──────────────▶ manifest.json(版付き)                  ├ 取り込み op(パッケージ → レベル)
 │  (UE の中で評価済みの結果を書く)     meshes/*.glb  textures/*.png|exr        │   既存の glTF / テクスチャ取り込みを使う
 │                                      materials.json  lights.json             ├ マテリアル対応表(MM_ → Zen マスター)
 │                                      environment.json  cameras.json          └ 撮影(RenderCheck のランナー)
 └ 撮影(HighResShot・同じカメラ)  ──▶ ue/<camera>/<view>.png  ─────────────▶ 比較レポート(並べる・差分画像・メモ)
```

**`.uasset` を直接読むインポーターは作らない。** 形式が非公開で版ごとに変わり、正しく読むには UE のソースを読むことになる(§2 に反する)。
しかも PCG・Level Instance・マテリアルのグラフは UE に評価させないと結果が出ない。

### 4.1 UE 側: エクスポータ

- UE の公開 Python API で書く。置き場所は `Engine/Tools/UeSceneExport/`(Python。UE の Python 環境で動く)。
  バッチは `UnrealEditor-Cmd.exe <uproject> -run=pythonscript -script=...`、対話の確認は MCP。
- **配置は全部展開して平らにする**: Level Instance・Packed Level Actor・ISM / HISM・Foliage・PCG の生成結果を、
  「ワールド変換 + メッシュ + スロットごとのマテリアル」の一覧にする。入れ子の構造は持ち込まない(比較が目的なので)。
- メッシュ: アセット単位で 1 回だけ書く(GLTFExporter プラグイン。足りなければ FBX)。Nanite のメッシュは元の解像度で出す
  (Zen 側はメッシュレット DAG が LOD を持つ)。
- テクスチャ: PNG / EXR。元のソースファイルがアセットに残っていればそれを優先する。sRGB / リニア・圧縮の種類・チャネルの意味も書く。
- マテリアル: MI のパラメータ(スカラー・ベクトル・テクスチャ・静的スイッチ)と親の連鎖(MI → … → `MM_`)を書く。グラフは書かない。
- ライト・環境: Directional / Point / Spot / Rect / Sky / 大気 / 雲 / 高さフォグ / PostProcessVolume の値を、**単位を明記して**書く。
- カメラ: Level Sequence のカメラのキーと、手で選んだ視点(ブックマーク)。
- **書き出せなかったものは黙って落とさない**: manifest の `unsupported[]` に(種類・アクタ名・理由)で残す。比較レポートにも出す。

### 4.2 Zen 側: 取り込み

- (P2 で決定)Zen に専用の op は作らない。`build_gltf_scene.py` が書き出しパッケージを **1 つの glTF シーン**(ノード = インスタンス・
  メッシュはマテリアルの組み合わせごと・テクスチャは参照)にまとめ、既存の `zen level import-scene` で取り込む。
  glTF は Zen の規約(右手系・Y 上・m)と同じなので、Zen 側の取り込みは変えずに済む。
- **資産の名前は UE のパッケージパスをつないだもの**(`ue_names.safe_name`。`/Game/Venice/Env/sm_X.sm_X` → `Venice_Env_sm_X`):
  テクスチャは書き出したファイル名がそのまま資産名になる。メッシュは glTF のメッシュ名に同じ規則の名前を付け(マテリアルの
  組み合わせ違いは 2 個目から `__v2`, `__v3` …)、取り込みは `zen level import-scene … --mesh-names-from-mesh` で行う
  (付けないと、Zen の取り込みの既定 = 最初に使ったノード = UE のアクタの名前になる。2026-11-28 までの `/Game/VeniceAll` はこの状態で、
  メッシュ資産 584 個のうち UE のメッシュ名と一致するのは 172 個)。UE の資産と Zen の資産を名前で突き合わせる道具
  (`compare_memory.py` など)は、この規則を `ue_names.py` から使う(規則を道具ごとに書き直さない)。
- **座標と単位の変換は `build_gltf_scene.py` の 1 か所だけ**: メッシュの頂点は UE の glTF エクスポータが変換済み。その対応
  (符号付きの軸の入れ替え P と倍率)をメッシュの境界から求め、**全メッシュで一致することを毎回検査する**(外れたら build_report に出し、
  決まらなければ失敗する)。配置の行列は同じ P で写す(鏡映のインスタンスは行列の符号として残る)。
  法線マップは UE の DirectX 流 → glTF の OpenGL 流へ G を反転して書く(Zen の glTF 取り込みが cook で戻す)。
- マテリアル: `MM_` ごとに「Zen のどのマスターマテリアルへ、どのパラメータをどのピンへ」を書いた**対応表**(データファイル。作業フォルダ側)。
  表に無い `MM_`・表で扱えないパラメータは `[warn]` で全部出し、レポートに載せる。
- ライト・環境: UE の単位(lux・cd・lm・EV100)から Zen のライト / 空 / フォグ / ポストプロセスへ。対応しない値は同じく警告。

### 4.3 撮影と比較

- **2 つのモード**で撮る。
  - **中立モード**(主に使う): 露出を EV で固定・モーションブラー / ビネット / フィルムグレイン / レンズフレア / 色収差 / ローカル露出を切る・
    同じ解像度(1920×1080)・同じ画角。差の原因をポストプロセスから切り離す。
  - **作者の設定のまま**: 最終的な見た目の比較(Zen に無い効果は差として残る)。
- **層ごとに撮る**: 最終画像に加えて、ベースカラー / 法線 / 粗さ・金属 / 直接光だけ / 間接光だけ / ポストプロセス前 /
  トーンマップ前の HDR(Zen のトーンマップには UE の Film slope / toe に当たる調整が無いので、曲線の差を切り離す)。
  UE はバッファ表示、Zen は表示モードで撮る。差がどの層で始まるかで、原因が変換・マテリアル・ライティング・ポストのどれかを切り分ける。
- Zen の撮影は RenderCheck のランナー(`Invoke-RenderCheck.ps1 -ScenarioPath`)を使う。Venice のシナリオは作業フォルダ側に置き、
  `Verify.ps1` の既定には入れない(アセットが無い機械では走らない)。
- 比較レポート: カメラ × 層ごとに UE / Zen / 差分画像を並べ、差のメモと分類(§6)を付ける。UE 側の撮影の罠は
  メモリの「UE 比較の罠」(PIE の解像度・ReflectionCapture・ProfileGPU)を参照。

### 4.4 メモリの比較(2026-11-28)

UE の memreport と Zen の GPU メモリのダンプ(`gpu.memdump`。形式は `GpuMemoryView.md` §4)を突き合わせる。

```
Engine\Thirdparty\uv\uv.exe run --script Engine/Tools/UeSceneExport/compare_memory.py ^
    --ue <xxx.memreport> --zen <Project>/Saved/GpuMemory/<名前>.json --assets-root <Project>/Assets --out <report.md>
```

- 入力: UE は `memreport -full`(テクスチャの一覧・統計・RT の一覧の節を読む。無ければ節の名前を出して失敗)。Zen は版 2 以上のダンプ。
  `--assets-root` は、ダンプの `assetId` を資産のパスへ引くために `.znasset` のヘッダを走査する(エディタの索引のキャッシュは使わない)。
- 出力は 3 節。**条件**(出力解像度・内部解像度・VRAM の予算・レイトレの有無・プール上限・収束。違いは警告)/ **合計**(突き合ったもの・
  相手が無いもの・曖昧・資産を引けないものを件数とバイト数で。ストリーミングの要求と常駐)/ **テクスチャ 1 枚ずつ**(差の絶対値の大きい順)。
- 突き合わせの鍵: UE の資産パスを書き出しのファイル名の規則(`ue_names.safe_name`)で直したもの ↔ Zen の資産のファイル名から拡張子と
  接尾辞(`_gl`)を除いたもの。完全一致だけ。残りは末尾の名前で突き合わせ、「名前だけ一致」と印を付ける。同じ鍵に複数が当たるものは曖昧として外す。
  突き合わせ率(Zen の資産を引けたテクスチャのうち)が `--min-match-rate`(既定 0.5)未満なら失敗(資産のルート違いを黙って通さない)。
- 数字の物差し: UE の一覧の KB も Zen のタイル(64 KB)も GPU 上の大きさで、512² 以上では一致する。Zen は mip tail が 1 タイル以上
  なので、小さく落ちたテクスチャは Zen が大きく出る(下限の違い)。Zen の見積もりは視錐台・遮蔽を見ないので、memreport の
  `Visible Mips` の行より広い範囲を要求する。
- 比べないもの: カメラ位置(座標系と単位が違う。値を並べるだけ)、一時リソース(UE の一時ヒープはバッファも収めるが、Zen の
  RenderGraph はテクスチャだけをエイリアスする = 同じ行に並べると誤る)、機能ごとの小計(UE の一時リソースに名前の内訳が無い)、
  メッシュ 1 つずつ(UE の一覧の数字は VRAM の量ではなく、高精細メッシュの実体は共有のページプールにある。名前は §4.2 の規則で対応する)。
- テスト: `test_compare_memory.py`(同じ場所。uv で手で回す。`Verify.ps1` には載せない = 他の UE 比較の道具と同じ扱い)。

## 5. Venice が必要とするもの × Zen の現状(P1 で確かめた版・2026-10-08)

Zen 側は実装(.cpp / .slang / 呼び出し側)を読んで確かめた。主要な「無い」(ワールド座標ノード・Rect ライト・カラーグレーディング)と
GI の既定値は grep でも再確認した。根拠のファイルは各機能の設計書・実装を参照(ここでは要点だけ)。

### 5.1 比較の前に足りないと分かっているもの(機能不足の候補)

| Venice での需要 | Zen の現状 | 比較への影響 |
|---|---|---|
| **Rect ライト**(昼 1 灯) | 無い(Directional / Point / Spot のみ) | 1 灯だけ。代用(Spot)して差を記録 |
| **発光体からの間接光**(夕方の発光板 37 個) | 動的 GI の光源は太陽・空・Point・Spot だけ。発光は入らない | 夕方は大きくずれる見込み。昼を先にやる理由の 1 つ |
| **動的 GI**(Lumen) | 本体はあるが既定オフ(`r.GI.Dynamic 0`)・DXR 必須・既定は明示ベイク | 比較では GI を明示的に焼く / 有効にする手順を固定する |
| **カラーグレーディング**(曇り: 彩度・ミッドトーン 0.95)、**ビネット**(0.45〜0.5)、**色収差**(曇り 0.05) | どれも無い(DOF の vignetteStrength は口径食で別物) | 中立モードでは切るので比較は可能。作者の設定のままのモードで差になる |
| **Film の slope / toe** | トーンマップは GT / ACES 2.0 / UCS の選択式。曲線の調整欄は無い | 中立モードでもトーンマップの差が残る。**トーンマップ前の HDR で比べる層**を足す |
| **ワールド座標を使うマテリアル**(`ObjectLocalBounds`・`BoundingBoxBased_0-1_UVW`・`ObjectPivotPoint`・インテリアキューブマップ) | ワールド / オブジェクト座標のノードが無い。Custom ノードからも取れない | `m_BaseMaterial_01_05_Masked`(10)・`m_Window_01_01_Interiors`(2)が再現できない |
| **マテリアル関数**(`MF_RainWetness` ほか、全ての親が使う) | マテリアル関数が無い(再利用は MI・MPC・Custom のみ) | 親 14 個は手で平らに組み直す。数が少ないので比較は止まらない |
| **法線の重ね**(`BlendAngleCorrectedNormals`) | 専用ノードは無く数学ノードで組む | 組めるが手間。関数が無いことと同じ問題 |
| **光源サイズのソフトシャドウ**(太陽 0.54°・曇り 4°) | 影は固定 9 タップ PCF。光源の角度は鏡面ハイライトにだけ効く | 影の縁の差として出る。曇りで大きい |
| **ローカルライトの影** | Spot は先頭 4 灯・Point は 1 灯まで | Venice はローカル光が 3 灯なので当面は問題にならない |
| **遠景の影**(VSM) | 遠景の影は地形だけ。建物は CSM の範囲外で影が消える | 遠くの建物の影で差が出る |
| **Two Sided Foliage**(ツタ 2 種) | Foliage のシェーディングモデルあり | 対応表で写せる見込み |
| **Decal 280 個**(汚れ・水たまり・アーチ) | albedo / 法線 / ORM のテクスチャを書く形だけ。マテリアルグラフのデカールは無い | デカールのマテリアルを 3 枚のテクスチャへ焼くか、差として記録。P1 ではまだ中身を見ていない |
| **水面**(`m_RiverWater_01_01`、142 ノード) | SingleLayerWater のブレンドモードと水の出力ピンあり。ノードの再現は別作業 | P4 に回す。それまでは単色の水で置き換える |

### 5.2 Venice が使っていない / 比較に効かないもの

- **Runtime Virtual Texture**: フォルダには参照があるが、このマップの親マテリアルは使っていない。Zen にも無いが、今回の比較の対象外。
- **メッシュ距離場**: UE 内部で Lumen などが使う。Zen には無いが、単独の差として撮る対象ではない。
- **IES・ライト関数**: Venice は使っていない(Zen にも無い)。
- **Substrate**: プロジェクトでは有効だが、親マテリアルは全部 Default Lit / Two Sided Foliage / Unlit。層の重ねは使っていない。

### 5.3 そのまま比べられるもの(Zen にある)

大気(SkyAtmosphere 相当)・体積雲・高さフォグ + Volumetric Fog(froxel。高さフォグは froxel の密度項)・局所フォグ・
自動露出・Bloom・モーションブラー・TAA・PostProcessVolume(Bloom / DOF / 露出 / ローカル露出 / MB)・SSR と RT 反射(モード 1 / 3)・
ReflectionProbe・CSM・頂点カラー / UV1・Masked / 両面 / 半透明・静的スイッチ・MPC・インスタンス描画。
表示モード(`viewport.viewmode`: 2=BaseColor 3=WorldNormal 4=Roughness 5=Metallic 30=LightingOnly 32=DirectOnly 33=IndirectOnly ほか)は §4.3 の層ごとの撮影に使える。

### 5.4 取り込みの経路(P2 の前提)

- 座標: Zen は**右手系・Y 上・m**(カメラ前方 -Z・reverse-Z)。glTF は変換なしで通し、FBX は Y 上右手系へ変換する。
  UE(左手系・Z 上・cm)からの変換は §4.2 のとおり取り込み 1 か所で行う。
- glTF の取り込みは COLOR_0 と TEXCOORD_0/1 まで(それ以降は警告して捨てる)。
- レベルの一括作成は `level.import-scene`、個別は `level.entity.create` + `level.set`。
- 未確認: マテリアルスロット数の実際の上限、Foliage の上限数と性能。

## 6. 差の分類(見つけたものは全部どれかに入れる)

| 分類 | 意味 | 行き先 |
|---|---|---|
| **変換ミス** | エクスポータ / 取り込み / 対応表の誤り | その場で直す。座標・単位はテストを足す |
| **不具合** | Zen の機能が誤っている | 小さな再現シーンでテストを書いてから直す(Venice が無くても再現できる形にする) |
| **機能不足** | Zen に無い / 足りない | 一覧に積む。優先度はユーザーと決め、着手するときに設計書を書く |
| **方式の差** | 意図して違う解き方(例 GI の方式) | 理由を記録して受け入れる。ただし「明らかに悪い」なら機能不足へ |
| **未分類** | 原因が分からない | 層ごとの撮影を足して切り分ける。放置しない |

所見の一覧は `Docs/Design/UeSceneComparison_Findings.md`(P2 で作る)。1 件ごとに「カメラ・層・UE / Zen の画像の場所・分類・根拠・対応」を書く。
画像そのものは購入アセットの絵なのでリポジトリに入れない(作業フォルダの場所だけを書く)。

## 7. 決めること(ユーザー確認)

1. メッシュの形式: **glTF を推奨**(Zen の glTF 取り込みは実装済み。UE の GLTFExporter を有効にする)。FBX は予備。
2. 作業フォルダの場所(書き出しパッケージ・Zen のサンドボックスプロジェクト・撮影結果)。
3. 最初の範囲: **`L_Environment_01_01` の一区画 + 昼のライティング**を推奨。

## 8. 段取り

| 段 | やること | 終わりの条件 |
|---|---|---|
| **P0 準備** ✅(学習設定の確認だけ残り) | AIProject で EditorToolset(+ PCGToolset)・PythonScriptPlugin・GLTFExporter を有効化。学習設定の確認。作業フォルダを決める | MCP からレベルとアクタを読める |
| **P1 棚卸し** ✅ | コマンドレット(`ue_inventory.py`)でサブレベルごとのアクタ数・メッシュ数・展開後のインスタンス数、`MM_` ごとの MI の数、ライト・環境の値を JSON に出す。§5 の表を Zen の実装を読んで確かめる | 機能ごとの対応表(確かめた版)と、比較の対象・対象外の線引き |
| **P2 最小の通し** | エクスポータ(メッシュ・テクスチャ・展開済み配置・カメラ)→ 取り込み op → 1 区画を Zen で表示。まず**ベースカラー / 法線の層**を比べて変換を詰める | 1 区画で幾何・テクスチャ・法線の層の差が「説明できる」状態。座標変換のテスト |
| **P3 マテリアルとライティング** | `MM_` の対応表・ライト・空・フォグ・露出。中立モードの昼で全層を比べ、所見の一覧を作る | 昼の中立モードで全カメラの所見が分類済み |
| **P4 広げる** | シーン全体・PCG・屋内・Decal・夕方・曇り、作者の設定のままのモード | 全カメラ × 3 ライティングの所見が分類済み |
| **P5 回す** | 不具合を直す(テスト付き)→ 撮り直す。機能不足は優先度順に設計へ。任意で性能比較(UE の ProfileGPU / Zen の `rendergraph.dump`) | — |

P0・P1 のメモ: AIProject の `.uproject` に EditorToolset・AllToolsets・PCGToolset が入った(Python と glTF Exporter は元から有効)。
コマンドレットはアセットマネージャー設定のエラー(GameFeatureData の規則が無い)で終了コード 1 を返す。棚卸しの出力は正常。
AllToolsets が GameFeatures 系を有効にしたためと推定(未確認)。作業フォルダは git 管理外に置き、場所はスクリプトに書かず引数で渡す。
**学習設定(claude.ai の「Claude の改善に協力する」がオフ)はユーザーの確認待ち。**

P2 までで「変換が正しい」ことを固めてから比較に入る。変換が怪しいままだと、差を Zen の不具合と取り違える。
