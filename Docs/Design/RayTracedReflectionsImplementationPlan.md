# Zen RT リフレクション — 実装計画(R0〜R4 の作業分解)

`RayTracedReflectionsPlan.md`(方針)を、現在の実装に合わせて**着手できる単位**へ分解したもの。2026-10-05 のコード確認と、
Codex との相互レビュー(トピック `rt-reflections-impl-plan`)に基づく**提案**であり、実装済みの仕様ではない。完了した段階の仕様は
`Reflections.md`(新規)へ書き、本書からは消す。方針書から変えた点: **段階の順序**(ハイブリッドを外部デノイザより先)、
**初期範囲**(受光面は不透明 / Masked だけ = 透明な窓ガラスは後続)、**デノイザは採用判定のステップにする**(REBLUR を前提にしない)。

読んで確かめたもの: `Passes/Ssr.slang`(冒頭・定数・レコード)、`Lighting/SsrPass.{h,cpp}`(入口)、`Pipeline/Nodes/{Ssr,Velocity,Taa,PostProcess,Collect}Node.cpp`、
`RenderPipelinePlan.cpp`(依存辺と位相検査)、`ZnShaders/Scene/RayTracing.slang`、`Features/RayTracingScene.cpp`(収集〜TLAS インスタンス)、
`ZnShaders/Shading/{SceneLighting,ForwardLighting}.slang`(環境光の合成)、`Passes/PathTracer.slang`(マテリアル読み)、`Docs/Design/RayTracing.md`、
`DynamicGlobalIlluminationImplementationPlan.md`、`Verify.ps1`。それ以外は「未確認」と明記している。

## 実装状況(2026-10-07)

順序はユーザーの了承で入れ替えた: R0-3 の土台(モード・ノード・product)→ **モード 3(RT だけ)** を先に通し、新しいレコード形式と
SSR の作り直し(モード 2・4)は後で入れる。

| 済 | 内容 | 実体 |
|---|---|---|
| ✓ | `r.Reflections.Mode`(0 / 1 / 3。2026-12-03 に未実装の 2・4 を CVar の説明と受け付ける値から外した。実装する時に足す)・`r.Reflections.MaxDistance`(200 m)・`r.Reflections.MaxRoughness`(0.6) | `Pipeline/Nodes/ReflectionsNode.cpp`、`Lighting/ReflectionsPass.cpp` |
| ✓ | `ReflectionsNode`(BeforeLighting 45)・`ReflectionsProduct`。Lighting は `ReflectionsProduct` を `SsrProduct` より優先。モード 1〜4 では `SsrNode` が退く。実行できない要求(RT 非対応)は**従来 SSR へ落とし 1 回警告**(計画の「2 へ落とす」は 2 の実装後)。定義していない値(2・4 を含む)は 0 として扱う。TLAS 未準備のフレームも従来へ | 同上・`SsrNode.cpp`・`LightingNode.cpp`・`RenderPipelineRecipe.cpp` |
| ✓ | モード 3: 1 画素 1 本・VNDF(SSR と同じ方向・pdf)・`RtTraceClosest`。ヒット面は共有の照明(下)。空は SkyLight のソースキューブ(無ければ信頼度 0)。履歴は `ViewState::reflectionsHistory`(モードごとに混ぜない) | `Passes/Reflections.slang` |
| ✓ | resolve / テンポラルは SSR のものをそのまま使う(`SsrPass::AddResolveAndTemporal` に切り出し。SSR の挙動は不変) | `Lighting/SsrPass.cpp` |
| ✓ | 共有の正典: ヒット面の照明 `ZnShaders.Scene.RtSurfaceLighting`(ProbeBake の `ShadeHit` を移設 = GI のベイクと同じ式)、レイ生成 `ZnShaders.Shading.ReflectionRay`(SSR から移設) | 既存の SSR・GI・RT のテスト 41 件が不変で通過 |
| ✓ | **既存の不具合の修正**: 空も反射プローブも無いと環境 BRDF の LUT が渡らず、鏡面の環境光ごと 0 = SSR / RT の反射の層が黙って捨てられていた。反射の層があるときは LUT を渡す | `LightingNode.cpp` |
| ✓ | テスト: 鏡の床 + 画面外の赤い壁で、RT だけが壁を映す(従来 SSR・プローブだけは 0)。色履歴の無い最初のフレームでも映る | `RendererTests/ReflectionsTest.cpp` |

**仮の扱い(後で直す)**:
- 空へのミスは「遠方の交点(方向 × 1e5 m)」で表す(D2 の状態付きレコードはモード 2・4 と同時)。
- ヒット面は拡散だけ(粗さ・金属度・発光は読まない = R1-1)。金属の物体は反射の中で拡散面に見える。
- ヒット面のベースカラーは mip 2 固定(レイ微分なし)。
- 半透明はレイから除外していない(R1-3)。

未着手: R0-1(基準の再取得)、R0-2(RT 必須の失敗化)、モード 2・4、R1-1、R1-3、R3、R4。

## 0. 現状の事実

| 事実 | 根拠 |
|---|---|
| SSR は `BeforeLighting, 10`。出力(rgb = プリフィルタ済み放射輝度、a = 信頼度)を deferred の `EvaluateAmbientIbl` が最上層として `lerp` し、その後 split-sum を 1 回掛ける | `SsrNode.cpp:18`、`SceneLighting.slang:840, 926-`、`DeferredLighting.slang:200-205` |
| forward(半透明)は反射入力に 0 を渡す。水は同じ `EvaluateAmbientIbl` へ独自の SSR を渡す | `ForwardLighting.slang:124-125`、`WaterMaterial.slang:779` |
| SSR の構成 = 分類(レイ一覧)→ トレース(Hi-Z。交点ごとに {色, 信頼度} / {交点 world, pdf} の 2 枚)→ resolve(近傍を `D/pdf` で重み付けした比推定)→ temporal(反射面の再投影 + 近傍クランプ)。色は**前フレームの HDR**(TAA 後・Bloom 前) | `Ssr.slang:1-18, 186`、`PostProcessNode.cpp:76-81` |
| 色履歴が無い(初回 / リサイズ)と SSR は全処理を抜ける | `SsrPass.cpp:83-89` |
| レコードは「信頼度 > 0 だが pdf 0(色が取れない)」を持てる。空への miss・未追跡・未解決を分けるタグは無い | `Ssr.slang:186, 290`(resolve 側の扱い `:546-560` は Codex 確認) |
| Velocity は `BeforeTransparents, 0`(ライティングの後)。`SceneDepthProduct`(生産者 = Lighting)を Requires し、`PathTracerStateProduct`(`AfterLighting`)を Optional で読む。作るのは TAA / 外部アップスケーラ / 水 / Velocity デバッグ表示のときだけ。**収集側は temporal AA の条件だけ**で Velocity リストを積む(生成条件と同じではない = AA Off では水・デバッグ用に作っても動的メッシュのリストは空) | `VelocityNode.cpp:16-18, 42-53`、`LightingNode.cpp:46`、`PathTracerNode.cpp:32`、`CollectNode.cpp:287-290` |
| パイプラインの計画は Optional にも依存辺を張り、位相を逆走する辺を拒否する | `RenderPipelinePlan.cpp:361-373, 399-406` |
| ライト入力は `BeforeLighting, 30`、RT(プローブ)は `BeforeLighting, 40`、Lighting は 50 | `LightInputsNode.cpp:20`、`RayTracingNode.cpp:33`、`LightingNode.cpp:42` |
| RT はインライン RayQuery だけ。トレースは正典 `RtTraceClosest` / `RtTraceOcclusion`。ヒットで読めるのは**ベースカラーとマスク**。粗さ・金属度は既定レイアウト(`GpuMaterial`)のときだけで、生成マテリアルは PathTracer でも粗さ 0.7・金属度 0 固定。発光は無い | `RayTracing.slang:27-41, 54-70, 168-187`、`PathTracer.slang:207-216` |
| `RtShadeEntry` は 64B を使い切っている。product の `rtSources` は 3 件 | `RayTracing.slang:14-18, 25`、`RayTracing.md §2.1` |
| TLAS のインスタンスは 1 メッシュインスタンス 1 つ・サブメッシュごとにシェーディングエントリ。`ForceOpaque` の判定は Masked の有無だけ。インスタンスマスクは設定していない。半透明は不透明として当たる(所在が読めれば色付き、読めなければ灰) | `RayTracingScene.cpp:262-299`、`RayTracing.md §7` |
| 頂点差し替えのインスタンス(地形ノード・海)は TLAS に無い = レイは抜ける(miss と区別できない) | `RayTracingScene.cpp:101-104` |
| スキンメッシュは更新可能な BLAS を毎フレーム refit する | `RayTracingScene.cpp:144-169`、`RayTracing.md §3` |
| RHI は任意のバイトコードで compute PSO を作れるが、ルートシグネチャはグローバル 1 つ固定(SRV / UAV のテーブルは無い) | `RhiTypes.h:1515`、`DeviceD3D12.h:603, 634`(`RhiTypes.h:1190`・`DeviceD3D12.cpp:2767` は Codex 確認) |
| RT 非対応機では RT のテストが `GTEST_SKIP`。`Verify.ps1` が失敗にするのは「デバイスが作れない」だけ(テスト exe へ `--require-gpu` を渡す) | `Verify.ps1:139`(`RayTracingRenderTest.cpp:83` とともに Codex 確認。本書の作成中に環境変数から引数へ置き換わった) |
| 色履歴の capture は `SsrPass` の内部状態に依存する: `AddPasses` が Import して `_frameColorHistory` / `_colorHistoryImported` を立て、`AddSceneColorCapture` はそのメンバの cur へ書く(引数の `HistoryTexture&` は使わない)。PostProcess は `SsrNode` の pass を取りに行く | `SsrPass.h:78-80`、`SsrPass.cpp:83-84`、`PostProcessNode.cpp:65, 78-81`(`SsrPass.cpp:342, 356` は Codex 確認) |
| 反射プローブは最大 128 件(超過登録は拒否)。全件経路は全レコードの影響判定をし、重み > 0 だけキューブを読む | Codex 確認 `ReflectionProbeFeature.h:94`、`ReflectionProbeFeature.cpp:146` |
| 水は不透明側の SceneColor をコピーして読む(不透明の色が変われば水の最終画像も変わる)。Hi-Z の走査は正典 `ZnShaders.Shading.HiZTrace` を SSR と共有 | `Ssr.slang:29`(`WaterNode.cpp:229`、`WaterMaterial.slang:334` は Codex 確認) |

Codex が確認し、こちらでは未読のもの(各ステップの最初に確かめる): メッシュレットの Velocity は動いたインスタンスだけ描き、静止画素は 0
(`MeshletVelocity.slang:62`、補完の例 `UpscalerVelocity.slang:44`)/ TLAS のビルドはグラフ資源を宣言しない SideEffect パス(`RayTracingScene.cpp:363-414`)で、
キュー間の待ちは宣言済みアクセスからしか導かれない(`RenderGraph.cpp:1255`)/ `ResMaterial.cpp:503` は `rtSources` の 3 種だけを受ける /
ライト入力は CPU で固定プリ露出を掛ける(`LightBinder.cpp:55`)/ 既存テスト `SsrPassTest.cpp:455`、`RayTracingRenderTest.cpp:422, 672`。

外部の事実(2026-10-05 に取得。採用時に原文で再確認): NRD のライセンスは NVIDIA RTX SDKs License(配布はアプリケーションへ組み込んだオブジェクトコード形式、
派生ソースには所定の表示)。NRD のシェーダは register 束縛のリソース範囲を要求する。FidelityFX SDK v1.1.4 の Reflection Denoiser は MIT(Codex 確認)。

## 1. 決めたこと

### D1. 範囲とモード
- 受光面(反射が映る面)は **deferred の不透明 / Masked だけ**。透明な窓ガラス(forward)・水面への接続は R5。方針書の「窓」は「不透明の光沢パネル」と読み替える。
- 映る側: TLAS にあるもの。地形ノード・海は映らない(既知の制約として診断に出す)。半透明は反射レイから除外する(D7)。
- `r.Reflections.Mode`: **0 = 従来**(既定。`r.SSR` とショーフラグの現行動作・画像を保つ)/ 1 = プローブだけ / 2 = SSR だけ(新経路)/ 3 = RT だけ / 4 = ハイブリッド(計画の値。**今の CVar が受けるのは実装済みの 0 / 1 / 3 だけ**)。
  RT 非対応機で 3・4 を選んだら 2 へ落とし、「要求モード / 実効モード / 理由」を統計と 1 回の警告に出す。
- 既定を 0 から変えるのは R4 の報告でユーザーの承認を得てから。既存 RenderCheck シナリオの共通 `cvars` へ `r.Reflections.Mode=0` を足す。
- 補助: `r.Reflections.MaxDistance`(m)、`r.Reflections.MaxRoughness`、`r.Reflections.DebugView`。品質を決めるあいだは**フル解像度・1 画素 1 本**(2×2 共有は R4 の最適化)。

### D2. 信号の契約(新経路。モード 2〜4 で共通)
| 信号 | 契約 |
|---|---|
| レイの放射輝度 | ヒット面から反射面へ向かう**出射放射輝度**。SceneColor と同じ空間(固定プリ露出込みの線形 HDR)。反射面の Fresnel / BRDF は掛けない。カメラ露出・局所露出・トーンマップ後の値を入れない |
| レイの状態 | `NotTraced` / `Unresolved`(SSR が外した・色が取れない)/ `SurfaceHit` / `Sky`(距離上限まで何も無い → 空を評価した有効サンプル)。経路(SSR / RT)は別フィールド |
| 方向・pdf・距離 | 正規化した world 方向、VNDF の pdf、反射面からヒットまでの world 距離。空と未追跡に偽の交点を作らない(状態で分ける) |
| resolve 後(Lighting が読む) | 現行と同じ**プリフィルタ済み放射輝度 + 信頼度**。F0 を焼き込まない。プローブと `lerp` した後に split-sum を 1 回(`SceneLighting.slang:840, 926-`) |
| ヒット点の GI | SH の契約どおり(cosine 畳み込み + 1/π 込み。追加の 1/π を掛けない)。発光に albedo を掛けない |

現行の 2 枚のレコードは状態を表せないので、レコードの形式を上の契約に合わせて作り直す(`Ssr.slang` の resolve は「有限交点から方向を復元する」形 = 空を扱えない)。
SSR の色(前フレームの、カメラへ向かう放射輝度)は反射方向の出射輝度の近似。金属・光沢面で差が出るので R2 で差を測る。

### D3. ノードと product
- 新ノード `ReflectionsNode`(id `Reflections`): `BeforeLighting, 45`(ライト入力 30・TLAS / プローブ 40 の後、Lighting 50 の前)。モード 0 では何も積まない。
  モード 1〜4 では `SsrNode` が積まない(同じフレームに両方は走らない)。
- `ReflectionsProduct` = resolve 後のテクスチャ(D2)。Lighting は `Optional<ReflectionsProduct>` を `SsrProduct` より優先して同じ引数(ssr)へ渡す。合成の式は変えない。
- 色履歴(前フレーム HDR)は `ViewState` の既存の実体を使い続ける。ただし capture は「直前の `AddPasses` が立てた内部状態」に依存している(§0)ので、
  条件を変えるだけでは新経路から書けない。**Import はフレームに 1 回、SSR を使う経路の担当(モード 0 = `SsrPass`、モード 2・4 = `ReflectionsPass`)が行い、
  得た cur の RG ハンドルを `ReflectionsProduct`(モード 0 は `SsrProduct` の隣)に載せて PostProcess へ渡す**。capture はそのハンドルを引数で受け取る形へ直す
  (パスの「直前の呼び出し」に依存させない)。色履歴が無い初回 / リサイズのフレームは SSR のトレースだけが休み、**capture は行い、RT は動く**。
  この整理はモード 0 の `SsrPass` にも及ぶので、R0-3 の最初に「モード 0 の画像一致」を単独で確かめる。
- SSR のコードの共有: `HzbPass` と `ZnShaders.Shading.HiZTrace` はそのまま使い、レイの生成・分類・ヒットの記録への変換を共有の関数へ出す。
  `SsrPass::AddPasses` 全体は流用しない(履歴と resolve まで結合している)。水の独自 SSR は新しいレコードへ合わせない。
- すべて **Graphics キュー**。TLAS・GI プール・ライトバッファは bindless の直読みで、RenderGraph はキュー間の依存を導けない(§0)。async 化は範囲外。
- 履歴は view ごと(`ViewState`)。モード・デノイザ設定の変更は履歴の世代を進める。同じ物理テクスチャを 1 つのグラフへ 2 回 Import しない。
- 必要なシェーダ variant はビルド対象として列挙する(実行時に初見の PSO を作らない)。

### D4. ヒット面のマテリアル(DGI 実装計画 M1-3 と一体)
- `rtSources` を **6 件**(ベースカラー / マスク / しきい値 / 発光 / 粗さ / 金属度)へ**一度に**広げる(product の版上げ = 全マテリアル再 cook を 1 回で済ませる)。
  所有は DGI 実装計画の M1-3。cook の解析(`RtSurfaceAnalysis`)→ product → `ResMaterial`(形の検証)→ `MaterialBindingCache` → `RtShadeEntry`(64B → 拡張)→ 評価関数まで 1 ステップ。
  受けない形は既存どおり cook の警告 + 縮退値(粗さ 0.7 / 金属度 0 / 発光 0)。
- 法線は頂点法線の補間で始める(法線マップは読まない = 既知の差)。
- PathTracer も同じ 6 件を読む(R4 の参照画像の前提)。

### D5. ヒット面の照明(DGI 実装計画 D5・D6 と共有)
- ライト: DGI D6 の `RtSurfaceLighting`(1 灯の入射 + 遮蔽)を使う。既定は「太陽 1 + ローカルライトから一様に 1 灯(× 灯数)」、全灯ループは参照用。画面クラスタは使わない。
- 拡散の間接光: DGI D5 の問い合わせ(範囲内で有効プローブ無し = 0、範囲外 = 空 SH)をヒット位置・ヒット法線で呼ぶ。
- 鏡面の間接光: ヒット位置で反射プローブを**全件経路**で評価し、ヒット面の粗さ・F0 で split-sum(金属が拡散材にならないための最小限)。
  「金属の中にさらに映る物体」は出ない(1 反射)。プローブは最大 128 件で、全件経路の仕事量は件数に比例する(R4-2 で 0 / 1 / 32 / 128 件を測る)。
  先頭 N 件での打ち切りはしない(サイズ降順・後勝ちの合成で小さいプローブが消える)。足りなければ順序を保ったワールド空間の候補リストを R5 で検討する。
- 出射 = 発光 + 拡散色 ×(直接 + 間接拡散)+ 直接光の鏡面(視線 = 反射レイの逆向き)+ 間接鏡面。
- **所有と順序**: DGI の M0-4 相当(RT 必須の失敗化。D8)・M1-1・M1-3・M1-5 を先に(または本計画の R1-1 として)入れる。M1-2・M1-4(ベイク固有)は待たない。
  どちらの計画で実装しても、共有物(`RtSurfaceLighting`・6 件の `rtSources`・D5 の問い合わせ)は 1 つ。

### D6. デノイズは段階で決める(REBLUR を前提にしない)
1. **R2**: 新しいレコードを既存と同型の resolve(近傍の `D/pdf` 比推定)+ temporal(反射面の再投影 + 近傍クランプ)へ流す。これは**比較の出発点**で、品質の合格ではない。
2. **R3-1**: 動きの品質を測る(D9 の指標)。不足が「反射像の視差」なら、レコードのヒット距離から反射像の仮想位置を再投影する項を temporal に足す
   (物体の速度が要るなら Velocity の前倒し = D7 の後半)。
3. **R3-2(採用判定)**: それでも足りないときだけ外部デノイザ。候補と前提:
   - FidelityFX SDK v1.1.4 の Reflection Denoiser(MIT)= AGENTS.md §7 の `@thirdparty` + `.tps` で Slang へ移せる。
   - NRD REBLUR = (a) 派生ソースをこのリポジトリに置けるか(ライセンス。**ユーザー判断**)、(b) 束縛(公式 DXIL は register 束縛。RHI に専用経路を足すか、
     ソースを Zen の束縛へ移すか)、(c) 公式版と同じ入力列の再生比較、の 3 つが先に要る。全 Slang 化は初期必須にしない。
   判定は R3-1 の実測(どの指標がどれだけ足りないか)を添えてユーザーに確認する。

### D7. 半透明の除外と Velocity
- 反射の主レイとその遮蔽レイは Translucent / Additive のサブメッシュを**候補の段階で棄却**する(インスタンス単位のマスクでは、窓枠とガラスが同じメッシュのときに窓枠も消える)。
  シェーディングエントリに「半透明」のフラグを足し、半透明サブメッシュを含むインスタンスは `ForceOpaque` を外す。トレース関数にレイの用途を渡し、
  **GI ベイク / PathTracer の既存の挙動は変えない**。
- Velocity の前倒しは **R3-1 で必要と分かったときにだけ**行う独立のステップ。やることは位相の変更だけではない:
  `SceneDepthProduct`(Lighting が生産)→ G-Buffer の深度へ、`PathTracerStateProduct`(後段)への Optional 依存を描画前に決まる設定へ、
  収集条件(`CollectNode.cpp:287`)と生成条件を「TAA / アップスケーラ / 水 / Velocity デバッグ表示 / 反射が要る」の 1 つの判定へ揃える、静止画素へカメラ再投影を補った「密な MV」を作る、
  水の RT1 書き足しが残ること。

### D8. RT 必須テストの失敗化
- RT が要るテストは、RT 非対応機で黙って SKIP にしない。切り替えは**新しい環境変数を作らない**(AGENTS.md §7)。
  形: テスト exe のコマンドライン引数 `--require-rt`(DGI 実装計画 D9 と同じもの。`Verify.ps1` が既定で渡し、`-AllowGpuSkip` で外す)。
  既存の `--require-gpu`(`PlatformMisc::FindCommandLineOption`。2026-10-05 に環境変数から置き換え済み)と同じ形で入れる。
- 「RT 対応なのに PSO / TLAS の生成に失敗」は非対応の縮退に混ぜない(失敗として出す)。

### D9. 検証の置き場所と指標
- 数値の合否は RendererTests(合成シーン・`CapturePipelineFrames`)。RenderCheck は本番経路(`gpu-validation` にモード 4 の撮影、新シナリオは `differs` / `similar`)。
- 動きの指標(R3): 静止シーンのカメラ移動での残像(反射像の位置ずれ)、画面外の動く物体の追従フレーム数、遮蔽解除直後の誤差、静止時の時間方向の標準偏差、
  「映るべき物体の ROI の輝度が保たれている」(デノイズで物体を消して誤差だけ下げていないこと)。
- しきい値は「正しい実装の実測」と「壊した実装の実測」の両方を書いて間に置く。故障注入はどの assertion が落ちたかを表に残す。
- 故障注入が検出できる場面を選ぶ: RT を止める系は「空・プローブの代替色が期待色を再現しない」シーン、再投影の符号反転は**カメラ移動の列**(静止画では出ない)、
  履歴の棄却を外す系は近傍クランプで差が消えないシーンか、履歴の採否の診断値も assert する。
- 参照: 多サンプルの RT Only(同じヒット照明)と、D4 の後の PathTracer。PathTracer が扱えない要素は参照から外して明記する。

## 2. ステップ

各ステップは「ビルドが通り、関係するテストが通り、数値を記録した」で完了。新規の `.cpp` / `.h` / `.slang` は Sharpmake 再生成。
描画を変えたステップは `.\Verify.ps1 -SkipTests -RenderChecks` も回す(モード 0 の既存画像が変わらないこと)。「壊す」= 1 回確かめて戻す。

| # | 作業 | 主なファイル | 完了条件 |
|---|---|---|---|
| R0-1 | 基準の再取得: 現行 SSR の画像と GPU 時間(Profile・1920×1080・固定露出・局所露出なし。実機とドライバを併記)。検証シーン(鏡と画面外の色壁 / 粗さの段階 / 金属 / 発光 / Masked の柵 / 窓枠 + ガラス / スキン)と ROI 集計 | `RendererTests/Private/TestReflectionScenes.h`・`ReflectionsTest.cpp`(新規) | モード 0 の画像・数値・時間の表。過去の計測値を流用しない |
| R0-2 | RT 必須の失敗化(D8) | `Verify.ps1`、テストの共通ヘルパ、`UnattendedMode.md` | RT 非対応を装うと RT 必須テストが失敗する。RT 無しの縮退を確かめるテストは別に通る |
| R0-3 | `r.Reflections.*`、`ReflectionsNode`・`ReflectionsProduct`、Lighting の読み替え、capture 条件(D1・D3)。モード 1(プローブだけ)と 2(SSR だけ = 新レコード形式 + 既存と同型の resolve / temporal) | `Pipeline/Nodes/ReflectionsNode.{h,cpp}`、`Lighting/ReflectionsPass.{h,cpp}`、`Passes/Reflections.slang`、`ZnShaders/Shading/ReflectionSignal.slang`(仮)、`LightingNode.cpp`、`PostProcessNode.cpp`、`RenderPipelineRecipe.cpp` | (a) capture の引き渡しを直した直後に、モード 0 が既存画像と一致。(b) **resolve 単体の比較**: 同じ保存済みのヒット・色・pdf・信頼度を旧 / 新の resolve へ入れて一致(有限ヒットは発射元と距離から交点を復元し、現行と同じく受光画素から方向を再計算する。方向をそのまま使うのは `Sky` だけ。「信頼度 > 0・pdf 0」の扱いも現行に合わせる)。(c) **全経路の比較**: 旧側も 2×2 共有を切り、乱数位相・粗さの上限・距離・履歴入力を揃えたうえで、RGB と信頼度を別々に測る(共有の有無の画質差は別の測定)。モード 1 で SSR 層が消える。色履歴の無い 1 フレーム目も capture される。水・forward は「モード 0 で回帰なし」と「同じ入力 SceneColor に対する水パスの出力一致」(不透明の色が変われば水の最終画像は変わる) |
| R1-1 | ヒット面のマテリアル 6 件と共有照明(D4・D5。DGI M1-1 / M1-3 / M1-5 と同じ作業) | Compiler → Product → `ResMaterial` → `MaterialBindingCache` → `RayTracing.slang`、`ZnShaders/Scene/RtSurfaceLighting.slang`、`PathTracer.slang` | `RtSurfaceAnalysisTests` / `MaterialProductGoldenTests` / `MaterialProductBlobTest` / `DynamicMaterialInstanceTest` を 6 件へ拡張(受ける形・受けない形の警告・旧版の拒否・不正な所在の拒否)= ここまでは所在の検査で、シェーダの演算は見ない。**2 段に分ける**: (1) 共有関数への挙動を変えない移設 = 前後で PathTracer と従来ベイクの数値が一致(旧対応範囲だけ)。(2) マテリアル機能の追加 = `RayTracingRenderTest` に GPU の読み戻しを足す: **albedo 0・発光 > 0** の面が発光値で読める、**同じ色で金属度 0 / 1** の面が別の値になる(生成マテリアルの PathTracer の画像はここで変わるのが正しい)。壊す: 発光に albedo を掛ける → 前者、金属度を固定に戻す → 後者の assertion が落ちる |
| R1-2 | モード 3(RT だけ): 1 画素 1 本 + 多サンプル蓄積の参照。空・距離上限・状態(D2) | `Passes/Reflections.slang`、`ReflectionsPass.cpp` | 画面外の色壁が鏡に映る(色と位置)。直接光の影、プローブ GI で照らされた面、発光面、金属の球がそれぞれ期待の寄与を持つ(同じ出射方向の直接観察と比較)。色履歴の無い 1 フレーム目でも映る。均一な環境 × 複数の F0 で解析値と一致(F0 の二重適用を検出)。壊す: RT を無効にする → 色壁の ROI が落ちる |
| R1-3 | 半透明の棄却(D7)・Masked・スキン・非一様スケール・自己交差のオフセット | `RayTracingScene.cpp`、`RayTracing.slang` | 同じメッシュの窓枠 + ガラスで窓枠だけ映る。Masked の柵の穴が抜ける。動くスキンが 1 フレーム遅れなく映る。GI ベイク / PathTracer の既存テストが不変。壊す: 棄却を外す / `ForceOpaque` を戻す / refit を止める → それぞれ落ちる。`gpu-validation` にモード 3 を足して ERROR 0(同じ wave に別の VB / IB / テクスチャが入る配置) |
| R2 | モード 4(ハイブリッド): 同じ VNDF 方向で SSR → `Unresolved`(外れ・低信頼度・色なし)を RT の一覧へ。同じ resolve / temporal(D6-1) | 同上 | 画面内から外へ動く物体の反射が消えない。SSR / RT の切り替え位置に色・明るさの段差が無い(境界 ROI)。レイの経路ごとの本数を読み戻して検査(画像だけで判定しない)。奇数解像度・レイ 0 本・最大本数。SSR の色と RT の再シェーディングの差(金属・光沢)を記録し、SSR を使う条件を決める。壊す: RT の一覧への投入を外す → 未解決の ROI が落ちる |
| R3-1 | 動きの品質の測定と temporal の拡張(D6-2)。必要なら Velocity の前倒し(D7) | `Reflections.slang`、(必要時)`VelocityNode.cpp`・`CollectNode.cpp` | D9 の指標の表(モード 2 / 3 / 4)。カメラカット・リサイズ・2 view・モード変更で履歴が混ざらない。壊す: 履歴の棄却を外す / 再投影の符号を反転 → 落ちる。Velocity を動かした場合: AA Off で動的物体の MV が出る、パストレーサ分岐・水の書き足し・既存の TAA / モーションブラーの画像が不変 |
| R3-2 | デノイザの採用判定(D6-3) | — | R3-1 の実測と候補ごとの前提(ライセンス・束縛・作業量)をユーザーへ報告し、判断を受ける。採用する場合はその統合を別ステップとして本書へ追記する |
| R4-1 | エネルギーと循環 | `ReflectionsTest.cpp` | RT 反射 → SceneColor → 翌フレームの SSR 色履歴、の循環だけを見る試験: **GI と反射プローブを 0 に固定**し(残っていると消灯後も毎フレーム光を供給し、循環の不具合と区別できない)、既知の外部入力と反射係数から期待する漸化式(定常値と消灯後の減衰率)を定義して比べる。通常のヒット照明の試験(R1-2)とは分ける。壊す: 増幅を**temporal の近傍クランプより後**へ注入 → 落ちる(クランプの前だと消されて観測できない) |
| R4-2 | 最適化(1 つずつ): 分類の閾値、粗さの上限、2×2 共有、距離、反射用 LOD | `DISABLED_ReflectionsPerformance` | モード 0 / 2 / 3 / 4 を交互に測る。分類・SSR・RT トレース・ヒット照明・resolve / temporal・合成・BLAS / TLAS 更新を分け、主レイと影レイを別に数える。median / p95・VRAM・初回と定常。「GI が既に払っている RT シーン更新」と「反射で増える分」を分ける。反射プローブ 0 / 1 / 32 / 128 件 × 重なり無し / 全重なりでのヒット照明の時間。合格 ms は決めない |
| R4-3 | 寿命と文書 | `Reflections.md`(新規)、`RayTracing.md`、`RenderPipeline.md`、`RenderCheck.md` | シーン破棄・マテリアル再ロード・BLAS の詰め直しをまたぐ GPU 検証。新シナリオ。未対応一覧(地形・海・半透明・法線マップ・多重反射)。既定モードを変えるかの確認 |

## 3. 範囲外(R5 以降)
透明ガラス・水面を受光面にすること、地形 / 海の BLAS、屈折、多重反射、法線マップのヒット評価、ヒット照明のキャッシュ化、ReSTIR、async compute への配置
(TLAS / GI の依存を RenderGraph で表現できてから)、多数光源のワールド空間検索(DGI の M4 と共有)。

## 4. ユーザーに決めてほしいこと
1. 段階の順序(D6): ハイブリッドを先に作り、外部デノイザは R3-2 で実測を見てから決める(方針書は REBLUR を R2 に置いていた)。
2. NRD の派生ソース(Slang 移植)をこのリポジトリに置いてよいか(D6-3。R3-2 までに)。
3. DGI 実装計画との所有(D4・D5): 共有部(6 件の `rtSources`・`RtSurfaceLighting`・D5 の問い合わせ)をどちらの作業として先に入れるか(提案: 先に着手する方が入れ、もう一方は使うだけ)。
4. 初期範囲から透明な窓ガラスを外すこと(D1)。
