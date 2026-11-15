# UE シーン比較の所見(Venice)

計画と分類の定義は `UeSceneComparison.md`(§6)。1 件ごとに「どこで・何が・分類・根拠・対応」を書く。
画像は購入アセットの絵なのでリポジトリに入れない(作業フォルダの `review/` に置き、ここには名前だけ書く)。

| ID | 分類 | 状態 | 概要 |
|---|---|---|---|
| F-001 | 不具合 | 修正済み | テクスチャストリーミングが 4K の多いシーンで assert して落ちる |
| F-002 | 不具合 | 修正済み | `level import-scene` が失敗の理由を捨てる(`ImportSceneAsync` が null を返す) |
| F-003 | 変換ミス | 対処済み | UE の glTF エクスポータが一部の primitive に NORMAL を出さない |
| F-004 | 変換ミス | 受け入れ | 窓のメッシュ 12 個で、UE の境界と書き出した形状が 1〜2 cm ずれる |
| F-005 | 変換ミス | 対処済み(236 / 279 MI) | 色を乗せるマスク(`AlbedoColor` / `AlbedoColorMask`)を写していない |
| F-006 | 変換ミス | P3 | ベースカラーの無いマテリアル 29 個(ガラス・水・霧・発光・ポスターなど) |
| F-007 | 観察 | 記録 | この PC では VRAM 予算が約 2.1 GB しかなく、内部解像度が自動で 0.52 倍まで下がる |
| F-008 | 変換ミス | 対処済み | 半透明(霧の板・ガラス)を不透明の白い板として写していた |
| F-009 | 変換ミス | 対処(c01〜c03 で目視) | 水面: 平らな法線の鏡になっていた。UE の式(流れる法線 2 層・WPO の波・泡・空のキューブ)を写した |
| F-010 | 変換ミス | 対処済み | ブレンドモードを列挙の文字列(`<BlendMode.BLEND_MASKED: 1>`)で書いていて、Masked・半透明の判定が一度も当たらなかった |
| F-011 | 不具合(診断) | 未対応 | CLI の想定外の例外が型とメッセージだけを返す。`Access to the path is denied.` がどのパスか追えなかった |
| F-012 | 不具合(診断) | 未対応 | `assets import` が、取り込み先フォルダが無いだけで「no importer, source error, or folder not writable」とだけ返す |
| F-013 | 不具合 | 修正済み | Engine 以外のモジュールのコンポーネント(ポストプロセスの効果 5・ナビ 4・SpringArm)を含むレベルを CLI で cook すると「未知の型」で失敗する |
| F-014 | 機能不足(検証) | 未対応 | Zen に HDR(浮動小数)のスクリーンショットが無い。トーンマップ前の光を 8bit の表示モードでしか取れない |
| F-015 | 機能不足 | 未対応 | 光源に色温度の項目が無い(UE・HDRP では標準)。比較では換算した RGB を色に入れている |
| F-016 | 不具合(検出が遅い) | 修正済み | `material create` がグラフの型の誤り(Float3 × Float4)を受け付けて保存し、cook で初めてエラーになる |
| F-017 | 不具合の疑い | 警告の誤り・守りを追加(実数は未計測) | マップ全体でメッシュレットの予約数 4,720,072 が DispatchMesh の上限 2^22 を超え「超過分は描かれない」と警告 |
| F-018 | 観察(ログ) | 修正済み(Debug へ) | `LogRenderSceneBinder` の Info がエンティティごとに 1 行(44,287 行)。ログが読めない量になる |
| F-019 | 観察 | 原因ではなかった | GI プローブが シーン全体で 49,920 個・最小間隔 17 m。路地の多い街には粗い |
| F-020 | 機能不足 | 対応済み | マテリアルにカメラの向き(視線ベクトル)のノードが無い。UE のガラスはフレネルで不透明度を変えている |
| F-021 | 機能不足 | 対応済み(RtSurfaceBake S1〜S3) | レイトレ(GI のプローブ・RT 反射・パストレーサ)は「テクスチャ 1 枚 × パラメータ 1 つ」を超えるマテリアルを一律に灰色 0.5 で扱っていた。焼いた面で実際の色になったが、GI の明るさは 1 割しか下がらず、明るすぎの主因ではなかった(下の S4) |
| F-022 | 不具合 | 修正済み | レイトレが半透明(ガラス)を不透明な面として当て、ポスターが灰色・窓が GI の光を遮っていた |
| F-023 | 機能不足 | ノード・レシピ済み・室内の向きを平面で確認 | 窓の室内表現(キューブマップで奥行きを見せる)に要るノードが無い。窓が白い板になる |
| F-024 | 不具合(検証基盤) | 修正済み | デバッグ表示が左上に「DBG n」を必ず印字し、比較の撮影に焼き込まれていた |
| F-025 | 変換ミス(書き出しの不足) | 対処(マテリアル・配置済み。目視の比較は未) | デカール(約 280 個: 汚れ・水たまり・アーチの影)を書き出していない。床の染み・濡れが無い |

## F-001 テクスチャストリーミングが 4K の多いシーンで assert して落ちる(不具合・修正済み)

- 再現: Venice の区画(4K テクスチャ約 400 枚)を `zen runtime run` で開くと、撮影前に終了コード 0xC0000409。
  ログ: `[Assert] allocation.offset != OffsetAllocator::Allocation::NO_SPACE`(`TextureStreamer.cpp` の `AllocateRange`)。
- 原因: `OffsetAllocator` は要求を浮動小数風のビン(有効桁 4 bit)へ**切り上げて**探す。`AllocateRange` は新しいヒープを
  `max(64, count)` タイルで作ってすぐ `allocate(count)` していたので、64 を超える半端な数(例 216 → 224)は作ったばかりの
  空のヒープにも入らなかった。4K の mip1(256 タイル)を既存ヒープの端数で一部埋めた残りが新しいヒープへ回る経路で起きる。
  既存のテストは mip0 がちょうど 64 タイル(1024² RGBA8)でこの経路を通っていなかった。
- 修正: 新しいヒープの大きさをビンの値へ切り上げる(`TextureStreamer::TileHeapSizeFor`。無駄は最大 12.5%)。
- テスト(`RendererTests/TextureStreamerTest.cpp`): `TextureStreamerTileHeap.FreshHeapAlwaysFitsItsRequest`(1〜8192 タイルの全部)と
  `TextureStreamerTest.StreamsLargeMipWhoseRestSpillsIntoAnOddSizedHeap`(4096² を最後まで読み込む)。
  元の式に戻すと前者は `count=65` で、後者は同じ assert で落ちることを確かめた。
- ついでに: `TextureStreamer.cpp` の「offsetAllocator.hpp は include ガードが無い」というコメントと `RenderGraphPool.h` 経由の
  回避策を外した(`#pragma once` は 2026-10-01 のコミットで付いていた)。

## F-002 `level import-scene` が失敗の理由を捨てる(不具合・修正済み)

- 再現: Profile 構成の cook ツールに `Zen-Gltf2Asset.exe` が無い状態(この PC ではセキュリティソフトが隔離)で `level import-scene` を
  実行すると、2 秒で「importer/tool error or no scene manifest」とだけ返る。
- 原因: `AssetImportService.ImportSceneAsync` がファイル無し・インポータ無し・外部ツールの失敗・マニフェスト無しの 4 経路とも
  null を返し、`RunExternalAsync` が持っていた理由を捨てていた。
- 修正: 4 経路とも理由付きの `AssetImportException` にした。CLI は `OperationException` に包み、エディタの Import Into Level はログに出す。
  exe の名前だけが渡った(cook ツールを解決できなかった)ときは、どの構成のどこを探したかと切り替え方を出す。
- テスト(`ZenEditor.Tests/SceneImportFailureTests.cs`): 5 経路(ソース無し・拡張子・exe 無し・終了コード + stderr・読めないマニフェスト)。

## F-003 UE の glTF エクスポータが一部の primitive に NORMAL を出さない(変換ミス・対処済み)

- 現象: Zen の取り込みが「NORMAL の有無が primitive で混在」を警告(`sm_Elevation_07_02_Wall_02` ほか)。
- 対処: `build_gltf_scene.py` が欠けた primitive に面積重みの頂点法線を計算して足す(マップ全体で 12 個)。
  UE 側の元の法線とは一致しない可能性があるので、法線の層の比較でこれらのメッシュに差が出たらここを疑う。

## F-004 窓のメッシュの境界のずれ(変換ミス・受け入れ)

- 軸の対応は (x, y, z)_UE → (x, z, y)_glTF・倍率 0.01 で、64 メッシュの誤差は 1e-6 m 以下。窓 12 個だけ 1〜2 cm ずれる。
- 元の解像度(`export_source_model`)で書き出した形状と、UE が持つ境界との差と見ている(未確認)。比較への影響は小さい。

## F-005 / F-006(P3 で扱う)

- 最初の並び(区画 1・c04)で、雨戸が UE では緑・Zen では灰青。`m_BaseMaterial_01_01` の MI 207 個中 225 件が
  `AlbedoColorMaskTexture` を持ち、色のマスクで `AlbedoColor` を乗せている。変換ツールはまだベースカラーのテクスチャしか写していない。
- ポスターが Zen では白い(ベースカラーのテクスチャを拾えていない)。

## F-007 VRAM 予算と内部解像度の自動引き下げ(観察)

- 人が開いている UE エディタがある状態で、Zen の VRAM 予算は約 2.1 GB。Venice の区画を開くと予算を超え、
  `r.RenderScale.VramLimit` が内部解像度を 0.85 → 0.52 倍まで下げた。比較の撮影では `r.RenderScale.VramLimit 0` で止める。
- 予算の値が妥当か(GPU の実容量に対して小さすぎないか)は未確認。

## 比較の最初の結果(2026-10-08・マップ全体・4 視点・中立モード前)

視点: c01 運河(東西)・c02 運河(南北・バルコニー越し)・c03 俯瞰・c04 壁面。UE は SceneCapture、Zen は表示モード 2 / 3。
数値は `compare_layers.py`(空 = 両方のベースカラーが 0 の画素は除く)。

| 視点 | 法線 p95 | 法線 30° 超の割合 | ベースカラー p95(sRGB) | 読み |
|---|---|---|---|---|
| c04 壁面 | 5.8° | 0.3% | 0.22 | 幾何・法線マップ(G の反転を含む)・テクスチャはほぼ一致。差は色マスク(F-005) |
| c01 運河 | 32° | 5.8% | 0.92 | 水面(F-009)と霧の板・ガラス(F-008) |
| c02 運河 | 30° | 5.0% | 0.92 | 同上 |
| c03 俯瞰 | 43° | 5.9% | 0.72 | 霧の板が白い壁として写る(F-008)・ガラスが黒/白 |

結論: 座標変換(位置・向き・縮尺・鏡映)と法線マップの向きは正しい。残る差はすべてマテリアルの写し方(変換ミス)で、
Zen の描画の不具合はこの層ではまだ見つかっていない。

## F-008 半透明を不透明として写していた(変換ミス・対処済み)

- 霧の板(`m_Fog_01_01` の動的 MI・`m_LevelEnd_01_01`)とガラス(`m_Glass_01_01_transparent`)は UE では半透明で GBuffer に出ないが、
  変換ツールが不透明の白(ベースカラー無し)として写していた。c03 で建物の手前に白い壁が立つ。
- 対処: 半透明は glTF の `BLEND`・不透明度 0.25 で置く(見た目の再現ではなく、ベースカラーの層から外すため)。

## F-009 水面(変換ミス・対処)

- UE の水(`m_RiverWater_01_01`、142 ノード)は GBuffer のベースカラーが暗く、法線は平ら(波は別の仕組みで描いていると推定)。
  変換ツールは `Normal` 系のテクスチャを拾って波の法線マップを貼り、ベースカラーは白になる。水は P4 で SingleLayerWater への対応を作る。
- (2026-10-09)その後の簡易レシピ(水の色・粗さだけ)では波が無く、運河が完全な鏡になっていた。UE のグラフ
  (`graphs/m_RiverWater_01_01.json`・`mf_ChaosMotion_01_01.json`)を読み、`apply_zen_materials.py` の `recipe_river_water` に写した:
  流れる小さな波の法線 2 層(各 4 方向に流して平均 = ChaosMotion。Divisor の既定 0.25 は UE で読んで確認)・
  WPO(頂点を上へ 0.5 m × ノイズ³)・泡(泡テクスチャ 2 層 × ノイズのマスク)・空のキューブ(反射ベクトル。基本色と発光)。
  UE は不透明の Default Lit なので Zen でも不透明のまま(SingleLayerWater にはしない)。
  写さないもの: メッシュ距離場の項(岸辺の泡)・雨の波紋・Refraction(不透明では効かない)。頂点カラーの泡の項は板が全部白で 0。
  エンジン同梱のノイズ 2 枚と空のキューブ(.hdr)は `ue_export_textures.py` で書き出して `extra_textures.json` に足した。
- 罠: Zen の Output.Normal は**符号化した値**(0〜1。xy から z を復元 = `PerturbNormalFromMap`)を受ける。復号済みの値(定数 (0,0,1) など)を
  つなぐと 45° 倒れる(一度これで水面が黒くなった)。法線を計算で混ぜるときはサンプルを復号 → 計算 → 符号化する。
  `detail_normal_block`(詳細法線)は符号化のまま RNM を計算しており、同じ誤りの疑いがある(未修正)。
- WPO を持つので水は従来経路(メッシュレットではない)で描かれる。c01 の GPU 時間は変わらなかった(43.1 ms)。

## F-010 ブレンドモードの判定が当たっていなかった(変換ミス・対処済み)

- `ue_export.py` の `to_plain` が UE の列挙を `str()` で書いていたため、`materials.json` のブレンドモードが `"<BlendMode.BLEND_MASKED: 1>"` の形だった。
  変換ツールは `"BLEND_MASKED"` と比べていたので、Masked(12 個: 葉・布など)も半透明(22 個)も不透明として写っていた。
  F-008 の最初の対処が効かなかったのもこれが原因(`translucent_approximated` が 0 件で気づいた)。
- 対処: 変換ツールは両方の形を受け付ける(`enum_name`)。エクスポータは今後 `.name` で書く。

## F-011 想定外の例外の診断が足りない(不具合・未対応)

- 再現: `/Game/VeniceAll` を消した直後に `level import-scene` を実行したら `UnauthorizedAccessException: Access to the path is denied.`(パス無し)で失敗。
  直前に消した大量のファイルの削除が Windows 側で終わっていなかったと推定(未確認)。同じ glTF の取り込みは時間を置くと通った。
- 問題: Operations は `OperationException` 以外の例外を「型 + メッセージ」だけで返し、スタックも診断も付けない。.NET のメッセージに
  パスが入らない API があるので、どこで拒否されたか追えない。
- 案: 想定外の例外はスタックの先頭数行(と内側の例外)を `diagnostics` に入れる。ユーザーと相談して決める。

## 比較の 2 回目(F-008 / F-010 の対処後・2026-10-08)

| 視点 | 法線 p95 | ベースカラー p95(sRGB) | 1 回目から |
|---|---|---|---|
| c04 壁面 | 5.8° | 0.18 | ほぼ一致のまま |
| c03 俯瞰 | 18° | 0.57 | 霧の板が消えた(43° → 18°) |
| c02 運河 | 19° | 0.92 | 改善(30° → 19°) |
| c01 運河 | 31° | 0.92 | 水面が支配的(F-009) |

残る差: ベースカラーのテクスチャを持たない不透明マテリアルが白い(F-006)・窓の室内表示が黒い(インテリアキューブマップ。
ワールド/オブジェクト座標のノードが要る = 機能不足の候補)・水面(F-009)。どれも P3 / P4 のマテリアル対応で扱う。

## 機能不足の候補と、他エンジンでの一般性(2026-10-08・Web 調査)

Zen の状況は `UeSceneComparison.md` §5。一般性は Unity(HDRP/URP)・UE5・その他の公開資料で確かめた(【推】は推測)。

| 機能 | Unity | UE5 | 他の例 | 一般性 | Venice での必要性 |
|---|---|---|---|---|---|
| ワールド/オブジェクト座標ノード | Shader Graph の Object / Position ノード | ObjectPositionWS・Object Bounds など | — | **標準** | 窓の室内表示・Masked の布(12 MI) |
| マテリアル関数(サブグラフ) | Sub Graph | Material Functions | Godot も追加中 | **標準** | 全親が使う(Zen では手で展開) |
| 面光源(Rect)と影 | HDRP: Rectangle(影は EVSM/PCSS)。URP はベイクのみ | Rect Light | Frostbite・Godot 4.7(LTC) | ハイエンドでは標準 | 昼 1 灯 |
| 光源サイズのソフトシャドウ | HDRP High = PCSS・Contact Shadows | VSM の SMRT | Godot light_size(PCSS) | **標準** | 太陽 0.54°・曇り 4° |
| 遠景の影 | HDRP の影キャッシュ | Virtual Shadow Maps | CRYENGINE・Cyberpunk 2077・CoD:IW | よくある(オープンワールドでは必須に近い) | 遠くの建物 |
| 発光面からの間接光 | HDRP SSGI / RTGI | Lumen | Godot SDFGI は静的のみ | よくある(動的は高級寄り) | 夕方の発光板 37 枚 |
| グレーディング・ビネット・色収差・グレイン | HDRP: Lift Gamma Gain・Film Grain・CA | Color Grading・Vignette・CA・Film Grain | Godot はアドオン | **標準** | 曇り・ビネット(作者の設定のまま) |
| インテリアマッピング | 公式サンプル「Fake Interior」 | UDK 時代の手順書(UE5 標準は未確認) | Spider-Man(Insomniac) | よくある技法(サンプル提供が普通) | 窓 2 MI。座標ノード+関数があれば作れる |
| 水面専用のシェーディング | HDRP Water System | Single Layer Water | 未確認 | ハイエンドでは標準 | 運河(Zen には SingleLayerWater がある) |
| RVT 相当 | 標準には無い【推】 | Runtime Virtual Texturing | Frostbite(BF3)・Far Cry 4 | 一部の高級エンジンのみ | このマップは使っていない |
| メッシュ距離場 | 照明用は無い【推】(VFX の SDF Bake のみ) | Mesh Distance Fields | Godot SDFGI(シーン単位) | 一部の高級エンジンのみ | 単独では比較に出ない |
| 光源の色温度 | HDRP: Temperature | Use Temperature | — | **標準**(未調査の他エンジンは未確認) | 昼 5500K・夕方 3000K |

読み: **標準なのに Zen に無い**のは、座標ノード・マテリアル関数・光源サイズのソフトシャドウ・グレーディング類・色温度。
面光源・遠景の影・水はハイエンドでは当たり前。RVT・メッシュ距離場は後回しでよい。
出典(抜粋): Unity Object ノード https://docs.unity3d.com/Packages/com.unity.shadergraph@17.1/manual/Object-Node.html /
UE 座標系の式 https://dev.epicgames.com/documentation/unreal-engine/coordinates-material-expressions-in-unreal-engine /
HDRP の影 https://docs.unity3d.com/Packages/hdrp/manual/Shadows-in-HDRP.html /
UE VSM https://dev.epicgames.com/documentation/en-us/unreal-engine/virtual-shadow-maps-in-unreal-engine /
Cyberpunk 2077 の影 https://history.siggraph.org/wp-content/uploads/2022/06/2021-Talks-Dybisz_Shadows-Optimizations-in-Cyberpunk-2077.pdf /
Godot AreaLight3D https://docs.godotengine.org/ja/4.x/classes/class_arealight3d.html /
Interior mapping https://gamedeveloper.com/programming/interior-mapping-rendering-real-rooms-without-geometry
(色温度の行は UE / HDRP の既知の項目として追記。他エンジンの裏付けは未調査)

## F-012 `assets import` が理由を絞らない(不具合・未対応)

- 再現: 存在しない仮想フォルダ(`/Game/VeniceAll/ue_textures`)へ PNG を `zen assets import` すると、
  「Import failed ... (no importer, source error, or folder not writable)」。フォルダを作ると同じ PNG が通る。
- F-002 と同じ種類(失敗の理由を 3 択のまま返す)。取り込み側の経路も理由付きの例外にするか、フォルダを作るかを決める。

## F-013 Engine 以外のコンポーネントを含むレベルが CLI で cook できない(不具合・修正済み)

- 再現: レベルに PostProcessVolume + ExposureEffect のエンティティを足して `zen cook <Level> --runtime`(または `runtime run`)。
  「ZenCookPrefab failed (invalid JSON or unknown component type)」。ExposureEffect だけを外すと通る。
- 原因(コードを読んで確認): ネイティブの cook ツール(`Tools/PrefabCookHost`)は Engine モジュールだけに依存し、
  `EntityComponent::StaticTypeInfo()` で Engine の DLL を読み込ませて型を登録している(`PrefabCookHostApi.cpp:413`)。
  ExposureEffect / BloomEffect などは RenderIntegration モジュールの型なので、エディタを使わない CLI の cook では登録されていない。
  エディタの中で cook した場合に通るかは未確認(エディタが RenderIntegration を読み込んでいれば登録済みのはず)。
- 影響: ポストプロセスの効果を置いたレベルは、CLI・自動検証(RenderCheck など)で cook できない。
- 診断も弱い: 戻り値 3 は「JSON が不正 or 型が未知」のどちらかしか言わず、どの型かを出さない。
- 回避(比較): 露出はレベルに置かず、撮影時に `r.AutoExposure 0` + `r.AutoExposure.Compensation` で固定する。
- 修正(2026-10-09): cook ツールの依存に RenderIntegration・Camera・NavigationIntegration を足し、各モジュールの型を 1 つずつ参照して
  Debug でも DLL を読み込ませる(`EnsureComponentTypesRegistered`)。失敗の理由(未知の型名・生成できない型・プロパティの不一致)を
  `ZenCookPrefabLastError` で返し、C# の cook のエラー文に入れる。型の問い合わせ口 `ZenCookKnowsComponentType` を足した。
- テスト: `ZenEditor.Tests/PrefabCookComponentTypesTests`(スキーマにある全コンポーネント型を cook ツールが組めること)。
  型の参照を外すと BloomEffect / DepthOfFieldEffect / ExposureEffect / LocalExposureEffect / MotionBlurEffect / Nav* 4 種 / SpringArmComponent の
  10 型で落ちることを確かめた = **ナビゲーションと SpringArm も CLI では cook できなかった**。区画 1 のレベルに ExposureEffect を足して cook が通ることも確認。

## F-014 HDR のスクリーンショットが無い(機能不足・検証基盤)

- `runtime run --screenshot-frame` は 8bit の PNG だけ。トーンマップ前の光の比較は、表示モード 9(露出を掛けて 0..1 に切った sRGB)で
  取るしかなく、明るい所が切れ、暗い所の精度が足りない。UE は SceneCapture から EXR で取れる。

## F-015 光源の色温度(機能不足・未対応)

- UE の太陽は 5500K(夕方は 3000K)。Zen の DirectionalLight には色の項目しかないので、比較では黒体の色を換算して掛けている
  (`apply_zen_lighting.py`。輝度 1 に正規化。UE の正規化の仕方は未確認)。

## F-016 `material create` が型の誤りを保存してしまう(不具合・修正済み)

- 再現: 3 成分の色に VectorParameter の RGBA(4 成分)を掛けるグラフを `zen material create --replace` すると成功し、
  そのマテリアルを使うレベルの cook で「Multiply: 型 Float3 と Float4 は乗算できません」になる。
- 問題: 作る時点(エディタなら保存時)で型を検査していない。誤りが「レベルの cook」まで遅れて見つかり、236 個を作り直すことになった。
  AGENTS.md §7「実行時に初めて分かるものを増やさない」に当たる。
- 回避: 変換ツールは作成直後に `zen cook <Material> --runtime` まで通して確かめる。
- 修正(2026-10-09): `material create` が書き込む前に cook と同じコンパイラ(`SlangMaterialCompiler.Compile`)を走らせ、エラーなら
  ノード名つきで拒否する(dry-run でも)。テスト: `MaterialOperationsTests.Create_RejectsGraphThatDoesNotCompileAndWritesNothing`。

## P3: マテリアルの再現(2026-10-08)

- 手順: `ue_material_graph.py` で UE の親マテリアルのノードグラフ(アセットのデータ)を書き出し、同じ計算を Zen のマテリアルグラフで組む
  (`apply_zen_materials.py` のレシピ)。MI ごとの実効パラメータをノードの既定値に入れ、取り込みが作った `M_<名前>` を ID を保ったまま上書き。
- 対応済み: `m_BaseMaterial_01_01`(207)と `m_BaseMaterial_01_06_RMA`(29)= 279 個中 236 個。
  静的スイッチは 0/1 のスカラで lerp に写した(Zen の MI からは静的スイッチを上書きできないため)。彩度落としは `lerp(c, dot(c, 輝度係数), 量)`、
  詳細法線は Reoriented Normal Mapping、明滅はしない(静止画)、雨の濡れと灯りは昼の MPC が 0 なので素通し。
- 未対応: Masked(10・布の風 WPO)、発光(2)、窓・ガラス・水・霧・ツタなど。
- 結果(ベースカラーの差 平均 / p95、前回 → 今回): c04 0.066/0.18 → **0.028/0.09**、c03 0.142/0.57 → **0.082/0.57**、
  c02 0.134/0.92 → **0.099/0.92**、c01 は水面が支配的(0.315)。

## P3: ライティング(進行中)

- Zen へ写したもの: 太陽(向き・20,000 lux・5500K を換算した色・角半径)、大気(高さ 60 km・Rayleigh 4 km・Mie 1.2 km・地面の反射率)。
- 写せないもの: SkyLight の強さ(Zen に無い。空の光は大気から)、雲(方式が違う)、高さフォグ(未対応)。
- 中立モード: UE は範囲なしの PostProcessVolume で露出を EV100 固定・ブルーム等を切る。Zen は CVar で同じ(F-013 の回避)。
  EV14 では c03 の明るさが UE と Zen でほぼ同じ = 露出の定義(EV100 → ミドルグレー 0.18)は揃っている。
- 比較の方法の問題: UE の SceneCapture の HDR(`SCS_SCENE_COLOR_HDR`)は撮影ごとに倍率が違い(4〜13 EV)、絶対値の比較に使えない。
  最終画像と Zen の直接光 / 間接光の層で比べる方針に切り替える(EV12 で撮り直し中)。

## F-017 メッシュレットの予約数が DispatchMesh の上限を超える(不具合の疑い・未確認)

- マップ全体(44,287 インスタンス)を開くと `[MeshletCull] capacity=4720072 が DispatchMesh のグループ総数上限 2^22 を超過(超過分は描かれない)`。
- `MeshletCullPass.cpp:238` は「可視インスタンスの全クラスタの予約数」で判定している。描くのは詰めた後の可視リストなので、実際に欠けるのは
  可視数そのものが 2^22 を超えたときだけと読める(未確認)。俯瞰 c03 で Zen の幾何の被覆が UE より 2% 少ないので、関係するか確かめる。
- 確かめ方の案: 可視リストの実数を診断に出す / 2^22 を超えるときは DispatchMesh を分割する。
- 2026-10-09 確認(コード): 既定の経路は詰めた密リストの**生存クラスタ数**で起動する(`MeshletCull.slang` CsMeshletCompactScan の args)=
  予約数が 2^22 を超えても生存数が以下なら欠けない = 警告の「超過分は描かれない」は誤り。予約数の上限(`kMaxVisibleMeshletCapacity`)は
  その後 2^23 に上がっていて 4,720,072 は内側。逆に**生存数が 2^22 を超えたときの守りが無かった**(上限を超える DispatchMesh は未定義の動作)。
  修正: 起動引数を `TiledDispatchMeshArgs` で 2^22 に頭打ち(MeshletGpuScene.slang)。警告は詰めない経路(occlusionDebug)だけ Warning、既定の経路は Info。
  俯瞰 c03 の被覆 2% 差がこれ由来かは、生存数を測っていないので未確認(Venice 全体を開いて計測する必要がある)。

## F-018 ログの量(観察・修正済み)

- 取り込んだ Venice を開くと `LogRenderSceneBinder` の Info がエンティティごとに出て、ログ 44,378 行のうち 44,287 行を占める。警告が埋もれる。
- 修正(2026-10-09): エンティティごとの行(StaticMesh / SkinnedMesh / Material の解決・Effect の結線)を Debug へ下げた(カテゴリの既定の表示は Info
  = 既定では出ない)。集計の行(地形・川・焼き込み配置の計測)は Info のまま。実行中にカテゴリの表示を名前で変える入口は無い(未対応)。

## F-019 GI プローブの密度(機能不足の候補・比較中)

- `gi.bakevolume` の範囲は TLAS の全インスタンスの AABB(約 1.1 km × 1.4 km)。ブリックの上限に収めるため最小間隔が 17 m まで広がり、
  プローブは 49,920 個(セル 23×3×28)。幅 5〜10 m の路地では、建物の中と外の両側を 1 つのプローブが代表することになる。
- UE(Lumen)と日陰の色が違う(UE は壁の照り返しで暖色、Zen は空の光だけで青い)。まず焼いた GI で比べてから判断する。

## F-020 カメラの向きのノードが無い(機能不足・対応済み)

- UE のガラス(`m_Glass_01_01_transparent`)は不透明度を `pow(1 - |dot(視線, 頂点法線)|, Fresnel Exp)` で上げている。Zen のマテリアルには
  視線ベクトルのノードが無く、組めない(F-019 の比較表の「ワールド/オブジェクト座標ノード」と同じ系統。UE・Unity とも標準)。

## P3: GI の比較(2026-10-09)

c04(日陰の壁面)の最終画像の平均輝度(EV12・線形):

| 条件 | 平均 |
|---|---|
| UE(Lumen) | 0.0039 |
| Zen(GI なし = 遮られていない空の SH だけ) | 0.0036 |
| Zen(gi.bakevolume・マップ全体 = 最小間隔 17 m) | 0.0155 |
| Zen(gi.bakevolume・区画 1 = 最小間隔 3.4 m) | 0.0272 |

- プローブを細かくすると**さらに明るくなった** = 粗さ(F-019)が原因ではない。GI のプローブは空 SH を置き換える(lerp)ので二重計上でもない
  (`SceneLighting.slang` の `EvaluateAmbientDiffuseBase`)。
- 原因(F-021): 表示モード 10(RTAlbedo)で見ると、レイトレのベースカラーが全部同じ灰色。cook の解析(`RtSurfaceAnalysis.cs`)は
  「テクスチャ 1 枚 × 動的係数 1 つ」しか表せず、それ以外は `kRtFallbackBaseColor = 0.5`(`RayTracing.slang:46`)。Venice の壁の
  線形の反射率 0.17〜0.25 に対して 2〜3 倍で、照り返しが強すぎる。
- (訂正)「c01 で GI を焼くと空が白っぽくなる」は縮小画像での見誤り。空の部分を等倍で比べると変わっていない(明るくなったのは建物の日陰側)。

## F-021 レイトレのベースカラーが解析できないマテリアルは灰色(機能不足・影響大)

- 影響: GI のプローブ(照り返しの色と強さ)・RT 反射・パストレーサが、グラフを組んだマテリアルで正しくない。Venice は全マテリアルが該当。
- 他エンジン: UE の Lumen は面のキャッシュにマテリアルを評価して焼く。Unity HDRP のレイトレはヒットシェーダでマテリアルを評価する。
  どちらも「実際のマテリアルの色」で照り返す(一般性の調査表の 6 と関係)。
- 直し方の候補(要相談):
  1. cook 時に、解析できないマテリアルのベースカラーを UV 空間で評価してテクスチャへ焼き、レイトレはそれを読む
     (UV だけに依存するグラフなら正確。頂点色・ワールド座標に依存する部分は近似になる)。
  2. レイトレのヒット面でマテリアルのコードそのものを評価する(生成シェーダをレイトレ側にも出し、マテリアルで分岐)。正確だが重い変更。
  3. 解析できる形を広げる(pow・lerp・dot などの式を所在の小さな式として持つ)。表せる範囲は限られる。

- 対応(2026-10-09): マテリアルに World Position / View Direction / Vertex Normal のノードを足した(`GeometryNodes.cs`)。
  表面の評価は全経路(ラスタ・VisBuffer・前方・水・粒子)で使える。マスクでは World Position だけ使える(VisBuffer のマスクの頂点に
  位置を足した。影のマスクは元から位置を持つ)。マスクの視線・法線、頂点段の 3 つはコンパイルエラー。テスト = `MaterialGeometryNodeTests`。
  Venice のガラスは UE と同じフレネルの式で写した。オブジェクトの位置・境界(窓の室内表示)は未対応(インスタンスのデータの受け渡しが要る)。

## S4: マテリアルのヒット面の焼き(RtSurfaceBake)の後の GI(2026-10-09)

- RTAlbedo(表示モード 10): 灰一色 → 実際の色(黄色の壁・茶色の鉢・緑の鎧戸)。128² で焼くのでぼやける。
  掲示板のポスター 2 枚だけ灰のまま(原因は未確認。焼く CS の無い材質か、半透明か)。撮影 `E:TempESCENECOMPARISON
EVIEWS4`。
- c04(日陰の壁面・EV12・線形の平均)。区画 1 を cook し直して `gi.bakevolume`:

| 条件 | 平均 | R / G / B |
|---|---|---|
| UE(Lumen) | 0.0039 | 0.0066 / 0.0033 / 0.0018 |
| Zen GI なし(空の SH だけ) | 0.0039 | 0.0023 / 0.0038 / 0.0057 |
| Zen GI(焼く前 = 灰 0.5) | 0.0269 | 0.0329 / 0.0260 / 0.0216 |
| Zen GI(焼いた面) | 0.0238 | 0.0317 / 0.0230 / 0.0167 |
| 同上・GI の焼きをフレーム 200 へ遅らせる(材質の焼きが揃った後) | 0.0238 | 同じ |

- 直接光だけ = 0.0001、間接光だけ = 0.0238(この壁は全部 GI)。色は UE と同じ暖色の向き(R > G > B)になった。
- 区画 1 だけでは、灰色 0.5(F-021)は明るすぎの主因ではなかった(1 割減)。そこで GI の倍率と比較の条件を切り分けた。
- **GI の倍率は正しい**: 解析で答えの分かる場面(太陽に照らされた広い床の上の下向きの板。下面 ÷ 日なたの床 = b·(1 − sin²θ))で
  比 ÷ 期待 = 0.968(`RendererTests/GiEnergyTest.cpp`。許容 ±20%)。
- **パストレーサ(リファレンス)と比べる**(`viewport.pathtracer 1`、4 バウンス、同じ EV12):

| レベル | Zen パストレーサ | Zen GI(プローブ) | UE(Lumen) |
|---|---|---|---|
| 区画 1(周りの建物を切り落とした一部) | 0.0216 | 0.0238 | — |
| マップ全体 | **0.0041**(R 0.0065 / G 0.0037 / B 0.0022) | 0.0030 | **0.0039**(0.0066 / 0.0033 / 0.0018) |

- 結論: **「UE の 6 倍明るい」は比較の条件の違い**。区画 1 は周りの建物が無いぶん日なたと空がよく見え、照り返しが実際に強い
  (Zen 自身のパストレーサも同じ明るさ)。マップ全体では Zen のパストレーサと UE が色まで含めてほぼ一致した。
  Zen の GI(プローブ)はマップ全体で正解より 27% 暗い(最小間隔 17 m の粗さ。F-019 と同じ系統。未対処)。
- 以前の表の「マップ全体の GI 0.0155」は、灰色 0.5 と、ガラス(半透明)を不透明として当てていた頃の値。今は 0.0030。
- 比較の約束: GI の比較は**マップ全体**で、Zen のパストレーサを正解として並べる(区画だけで UE と比べない)。

## F-022 レイトレが半透明を不透明な面として当てていた(不具合・修正済み)

- 再現: RTAlbedo でショーケースのポスターが灰色。ポスターの手前のガラス(`mi_PosterCase_01_02_glass`、半透明)にレイが当たっていた。
  窓ガラスも同じで、GI・RT 反射・パストレーサの光を遮っていた。ラスタでは半透明は影を落とさず G-Buffer にも載らない。
- 修正: 半透明のサブメッシュはレイが素通りする(`kShadeFlagTranslucent`。候補として返して確定しない。含むインスタンスは ForceOpaque を外す)。
- テスト: `RayTracingRenderTest.TranslucentIsTransparentToRays`。
- Zen はラスタの扱い(影を落とさない)に揃えて「外す」を採った(屈折・色付きガラスの透過は将来)。他エンジンの扱いは未確認。

## 差分調査: 区画 1 のベースカラーと法線(2026-10-09)

マップ全体の撮影はメモリ不足で止まったので、照明に左右されない層(ベースカラー・法線)を区画 1 で撮り直した。UE は同じカメラのマップ全体
(照明は周りの建物の有無で公平に比べられない = S4。ベースカラーと法線は比べられる)。撮影 `E:\Temp\UeSceneComparison\region01\zen_v2`、比較 `review_v2`。

| カメラ | ベースカラーの差 平均 / p95(sRGB) | 法線の差 平均 / p95 |
|---|---|---|
| c01_canal | 0.008 / 0.021 | 1.5° / 5.5° |
| c02_plaza | 0.028 / 0.096 | 2.3° / 7.5° |
| c04_north | 0.028 / 0.090 | 1.8° / 5.8° |
| c03_overview | (区画の外が無く被覆 86% = 比較にならない) | |

- 残る差の大きい所は 2 つ: **窓**(F-023)と**床の汚れ・濡れ**(F-025)。落ち葉の山そのものの形と色はほぼ同じ。

## F-023 窓の室内表現のノードが無い(機能不足・ノード・レシピ済み・室内の向きを平面で確認)

- UE の窓(`m_Window_01_01_Interiors` + `mf_InteriorCubemap`)は、視線をオブジェクトの空間へ移し、インスタンスの範囲(中心・大きさ)で
  部屋の箱との交点を求めて、室内のキューブマップ(2D に展開したもの)を引く。部屋ごとの乱数で明かりの有無・明るさを変える。
- Zen のマテリアルに無いもの: Fmod / Ceil / Floor / Step、成分の取り出しと結合(Component Mask / Append)、ワールド → オブジェクトの変換
  (ベクトル・位置)、オブジェクト(インスタンス)の位置と範囲、インスタンスごとの乱数、露出の逆数。視線(View Direction)は F-020 で足した。
- 他エンジン: UE・Unity(Shader Graph の Object ノード・Transform ノード)とも標準。インテリアマッピングは都市のシーンで一般的な手法。
- 直し方: 上のノードを足す(マテリアルの式の共通の土台なので他の用途にも効く)。オブジェクトの範囲はインスタンスのデータから渡す。
- 2026-10-09: ノードは全部入った(計算ノード・Object Position / Transform = `830ca056`、Object Bounds / Per-Instance Random / Exposure = `8edb8a84`。
  設計 `MaterialObjectContext.md`。範囲のためにインスタンス記録を 128B → 80B + メッシュの記録の表へ = `aac0cf4d`)。
  **残り**: UE の窓のマテリアル(`mf_InteriorCubemap` の式)を Zen のグラフへ写す変換(`ue_export.py` / 取り込み側)と、室内キューブマップの
  テクスチャの書き出し。窓はまだ白い板のまま。
- 2026-10-09 続き: 残りのノード(TextureCube Sample・Transform Vector の World ⇔ Tangent)と、窓のレシピ
  (`apply_zen_materials.py` の `m_Window_01_01_Interiors`)、グラフに埋め込まれたテクスチャの書き出し(`ue_export_textures.py`)を入れた。
  - 書き出し: TextureCube の .hdr エクスポータは描画するので、コマンドレットでは落ちる。エディタ本体を `-ExecCmds="py ..."` で起動し、
    テクスチャのビルドを待って(300 フレーム)書く。すぐ書くとビルド前の仮の 64×32 が出る。
  - 向き: UE の .hdr(Z が上の緯度経度)を Zen で取り込んだキューブを d で引く = UE のキューブを (d.z, -d.x, d.y) で引く
    (ソースの 6 面と .hdr を 48 通りの軸の対応で総当たりして確認)。レシピはこの逆を通す。Zen 側の取り込み・cook の向きは
    `Engine/Content/Debug/CubemapAxes.hdr` と `CubemapAxesTest` で確かめた。
  - 比較: 全部の部屋を点灯・明るさ 3 にそろえて(`ue_capture.py --mi-file`)同じ窓を撮ると、ブラインドの位置は一致、部屋の明るさの向きが
    上下逆(UE は天井側が明るい)。視線の接線空間の Y を反転すると近づくが、Zen の窓に青い映り込みが強く乗り(UE では暗いブラインドの羽根
    まで明るい)、部屋ごとの乱数(ブラインドの高さ・明るさ)も UE と一致しないので確定できていない。レシピは反転していない。
  - 残り: 窓の青い映り込みの出どころ(ガラスの別の層か反射の処理か)の切り分け、乱数をそろえた比較、上下(と左右)の向きの確定。
- 2026-10-09 確定:
  - **向き(平面で確定)**: 窓のメッシュでの比較は部屋の箱の境目・乱数・映り込みが混ざって判定がぶれたので、1 m 四方の同じ平面
    (`make_test_plane.py`)を UE(`ue_capture.py --new-level --spawn-mesh`。プロセスの中だけ・保存しない)と Zen に置き、乱数を 0 に
    そろえ、**本物の室内キューブ**で 5 方向(正面・左・右・上・下)から撮って画素を比べた。キューブを uvw の水平 2 成分の符号を反転した
    (-x, y, -z) で引くと平均差 0.009(5 方向とも 0.016 以下。右から見た観葉植物の位置まで一致)。そのまま = 0.037、書き出しの写像の逆
    (-y, z, x) = 0.053 → レシピは (-x, y, -z)。
  - **誤った手順の記録**: 先に CubemapAxes を UE に取り込んで窓で比べ「そのまま引く」と結論したのは誤り。UE の .hdr の取り込みの写像は
    書き出しの逆とは限らない(UE は緯度経度のソースをそのまま持ち、キューブにするのはビルド時)ので、取り込んだ画像の見え方は本物の
    キューブ(6 面のソース)の見え方と一致しない。UE 側は本物のアセットのまま比べる。
  - **窓の青い映り込み**: 間接光の側にある空のグラデーション = 周りを映す反射が無く、空の環境マップだけを映している(UE は Lumen の反射で
    暗い路地を映す)。`r.Reflections.Mode 3`(RT 反射)にすると羽根が暗くなり UE に近づく。VeniceAll の既定の反射の設定をどうするかは未決。
  - 部屋ごとの乱数(ブラインドの高さ・明るさ・彩度)は UE と値が一致しない(PerInstanceRandom と位置の単位・軸が違う)。性質だけ写している。

## F-024 デバッグ表示の「DBG n」が撮影に焼き込まれる(不具合・修正済み)

- `DebugView.slang` が左上にモード番号を無条件で印字していた。比較の撮影(ベースカラー・法線)でその画素が差になる。
- 修正: CVar `r.DebugView.Label`(既定 1 = 表示。0 = 描かない)。撮影ツール `zen_capture.py` は 0 にする。

## F-025 デカールを書き出していない(変換ミス・対処。目視の比較は未)

- UE のマップの DecalActor: 汚れ(`mi_Dirt_01_01〜05`。約 160)・水たまり(`m_Puddle_01_01`。38)・アーチの影(`mi_Arch_01_01〜03`。84)。
  c04 の落ち葉の下や柱の根元の暗い染みはこれ。書き出しの道具(`ue_export.py`)がデカールを運んでいない。
- 直し方の案: DecalActor の変換・大きさ・マテリアルを書き出し、Zen のデカール(`Docs/Design/` の Decal)へ写す。デカールのマテリアル
  (DBuffer のベースカラー・法線・粗さ)の対応は別に確かめる。
- 2026-10-09: Zen のデカールをマテリアルのグラフで作れるようにした(`ef68c941`。Docs/Design/Decal.md)。書き出し(`ue_export.py
  --decals-only`)・マテリアルのレシピ(`apply_zen_decals.py`。親 2 つ・MI 9 個 + 鏡映版)・配置(`place_zen_decals.py`。280 個、
  うち鏡映 34)を入れた。UE のデカールの軸・大きさ・UV の向きは、同じ平面に UE と Zen でデカールを置いて撮り比べて確かめた(Decal.md §4)。
  残り: マップでの UE との目視の比較、まとめて作る操作(1 個ずつの CLI で 30〜40 分かかる)。

## F-026 水面の見た目の差は空(大気の霞)と露出で、水のマテリアルと反射の強さは揃っている(所見・2026-11-09)

- きっかけ: c01 運河で UE の方が「影が映って自然」に見える。SSR の走査を変えた後の確認で疑った。
- マテリアル: UE の `mi_RiverWater_01_02` が親 `m_RiverWater_01_01` から上書きするのは RefractionDepthBias だけ。粗さ 0.05・Water Color・
  空キューブの係数は Zen のレシピ(`recipe_river_water`)と同じ(F-009)。
- 両方で SSR を切って測った(1080p・AA なし・同じカメラ。輝度は sRGB 8 bit の相対輝度):
  | 領域 | Zen | UE | Zen/UE |
  |---|---|---|---|
  | 空(上中央) | 119(青 100,122,151) | 207(淡い 201,208,213) | 0.58 |
  | 日向の壁(右) | 140 | 174 | 0.80 |
  | 水面 中央(SSR なし) | 60 | 119 | 0.51 |
  | **水面 / 空 の輝度比(SSR なし)** | **0.51** | **0.57** | — |
  水面が空を映す強さは同じ。違うのは映している**空そのもの**(UE は大気の霞で白く明るい、Zen は彩度の高い濃い青)と、全体の露出
  (Zen は壁でも 0.8 倍)。水の青さ・暗さはここから来る。
- 影: 舟の影の領域と同じ高さの影の外の輝度比は Zen 0.76(SSR なし)/ 0.49(SSR あり)、UE 0.86 / 0.65。**Zen の方が影(と舟の映り込み)が濃い**。
  「Zen に影が映っていない」は誤認で、LightingOnly / DirectOnly(viewmode 30 / 32)でも水面に舟の影が出ている。
- Zen の水面の内訳(SSR なし・viewmode): LightingOnly 164・DirectOnly 42・IndirectOnly 42(影の中 92 = プローブの青)。
- 残る未確認: Default Lit の誘電体 F0(UE 0.04)が Zen で何になっているか(`WaterMaterialExtras::specularScale` の 0.02 は
  SingleLayerWater ドメインの値で、この運河の水 = Default Lit のレシピには当たらない)。UE 側は SSR を切っても Lumen の拡散 GI が乗る。
- 方針: SSR ではなく、空(大気・霞)と露出の一致を取る項目(F-0xx の大気比較)で扱う。
- 追記(2026-11-10・空を合わせる試行): UE の c01 は ExponentialHeightFog(密度 0.03・減衰 0.22・inscatter ≈ (4469, 4690, 6000) cd/m²)+
  VolumetricCloud + SkyLight 1.3 を持ち、Zen の `PL_Venice` は Sun + SkyAtmosphere だけだった。Zen に `HeightFog` エンティティ
  (`VolumetricFogComponent`)を足して 3 回回した。比較は日向の壁で露出を正規化(係数 = UE/Zen)し、空は画面上部の帯ごとの輝度比:
  | 版 | σt [1/m] | アルベド | g | ambient | 空の帯(上→地平) | 遠景の建物 | 水面中央 | 露出係数 |
  |---|---|---|---|---|---|---|---|---|
  | フォグなし | — | — | — | — | 0.58(上) | — | 0.51 | — |
  | fog1 | 0.008 | (0.90, 0.92, 0.95) | 0.3 | 1 | 0.94〜1.05 | 1.15 | 0.80 | 1.57 |
  | fog2 | 0.006 | 同上 | 0.3 | 1 | 0.91〜1.02 | 1.09 | 0.75 | 1.51 |
  | **fog3** | 0.006 | (0.92, 0.95, 1.0) | 0.5 | 2 | **0.88〜0.99** | **1.06** | 0.78 | 1.52 |
  いずれも baseHeight 0・heightFalloff 0.02・maxDistance 2000。fog3 の空の彩度は 0.11 / 0.09 / 0.05 / 0.04(UE 0.09 / 0.05 / 0.05 / 0.06)で
  UE の「白く淡い空」と並ぶ。日陰の壁は 1.00。**水面は 0.78 のまま**で、空を合わせても埋まらない。残る水面の差は空ではなく、
  UE の水が底(緑がかった浅瀬)を屈折で見せていること・Lumen の拡散 GI が水面に乗ること(SSR を切っても残る)の側。
  露出係数が 1.5 なのは Zen の自動露出がフォグで明るくなった空に引かれて下がるため(壁の絶対値は UE の 0.66 倍)。
  撮影: `E:/Temp/tb/a118/shots/fog3*_c01_canal_ew_lit.png`、cook は `Samples/Sandbox/Saved/MeshletBench/c01/a118_fog{,2,3}`。
  **エンティティは `PL_Venice.znasset`(git 管理外のサンプル)に保存したまま**。ベンチの基準 cook(`a89_base`)は変えていない。
  残すかどうか(計測の基準が変わる)と、雲・SkyLight まで合わせるかはユーザー判断待ち。
- 追記(2026-11-10・**両方フォグなしで比較**。ユーザー指示): Zen は HeightFog エンティティを削除して元に戻し(cook `a118_nofog`)、UE は
  `r.Fog 0` + `r.VolumetricFog 0`(雲・SkyLight は残る。UE のログで ExponentialHeightFog / ComputeVolumetricFog のパスが消えたのを確認)。
  日向の壁で正規化(係数 UE/Zen = 1.17。フォグありの 1.5 より近い = Zen の自動露出はフォグの明るい空に引かれていた):
  | 領域(SSR なし) | Zen/UE | 彩度 Zen / UE |
  |---|---|---|
  | 空の帯 上→地平 | 0.74 / 0.74 / 0.87 / 0.76 | 0.36/0.22・0.33/0.18・0.22/0.03・0.20/0.03 |
  | 遠くの建物(橋の奥) | 0.62 | — |
  | 水面 中央 | 0.62(SSR あり 0.69) | — |
  | 日陰の壁 | 0.97 | — |
  フォグを外しても **UE の空は Zen の 1.3 倍明るく、彩度は半分以下**。地平近くは UE がほぼ無彩色(0.03)。
  原因の候補(UE 側は Python の get_editor_property で読んだレベルの値 = `E:/Temp/tb/a118/ue_skydump/sky.json`。UE のソースは読んでいない):
  | 項目 | UE(L_Lighting_01_01_Day) | Zen(PL_Venice = 標準環境の既定) |
  |---|---|---|
  | 太陽 | 20,000 lux・5500 K・色 (255,250,237) | 100,000 lux・白 |
  | Rayleigh 散乱(1/km) | 0.0331 × (0.216, 0.573, 1.0) = (0.00715, 0.0190, 0.0331) | (0.00580, 0.01356, 0.0331)= UE の工場出荷値。**Venice は赤 +23%・緑 +40% で空を白く調整** |
  | Mie / 吸収 | 0.003996 / 0.000444・0.001881 | 同じ |
  | 地面アルベド | 0.667 灰 | (0.25, 0.22, 0.18) |
  | SkyLight | 1.3・キャプチャ(リアルタイムでない) | なし(空 SH + プローブ) |
  | 雲 | VolumetricCloud(既定マテリアル) | なし |
  | 露出 | ヒストグラム・EV 10.8〜15・**補正 +1 EV**・物理カメラ露出 | 自動(撮影は既定のまま。補正値の既定は未確認) |
  | トーンマップ | Filmic(ACES 系の曲線)slope 0.9 / toe 0.6 / shoulder 0.26 / white clip 0.04・**Blue Correction 0.6**・Expand Gamut 1 | **ACES 2.0** フル出力変換(r.Tonemap 2) |
  → **トーンマップは同じではない**。UE の Blue Correction 0.6 は青の彩度を落とす(空の彩度 0.22 対 0.36 の主因候補)。曲線が違うので
  壁(中間調)で正規化しても空(ハイライト)の比は揃わない。空のモデル(Hillaire 2020 系)と Mie / 吸収は同じで、Rayleigh の色と地面アルベドだけ
  レベル側で変えられている。太陽 20k 対 100k lux は空も同じ太陽で照らすので比率には効かず、自動露出で吸収される。
- 水面の残差 0.62〜0.69(フォグなし)は、空の明るさ 0.74 の分と、UE の底の屈折表示・Lumen GI・SkyLight 1.3 の分。
- 追記(2026-11-10・トーンマップを揃える): UE 5.8 は ACES 2.0 基盤(`r.HDR.Aces.Version` = 2 既定)で、PostProcessVolume の Film → Method に
  Filmic / Standard ACES の選択がある(Venice は既定の Filmic。slope 0.9 / toe 0.6 を上書き)。Standard ACES = Filmic の曲線なしの ACES 2.0 出力変換
  (Epic のフォーラム回答・UE-383303)。UE を Standard ACES に上書きして撮り直し(`scripts/ue_a118_stdaces.py`・`ue_nofog_nossr_aces`):
  | UE の方式 | 空の帯 Zen/UE | 彩度 UE | 遠景 | 水面 | 壁の係数 |
  |---|---|---|---|---|---|
  | Filmic | 0.74 / 0.74 / 0.87 / 0.76 | 0.22 / 0.18 / 0.03 / 0.03 | 0.62 | 0.62 | 1.17 |
  | Standard ACES | 0.78 / 0.78 / 0.88 / 0.78 | 0.20 / 0.18 / 0.02 / 0.01 | 0.62 | 0.57 | 1.09 |
  **トーンマップを揃えても空の差はほぼ動かない**(Filmic と Standard ACES の差は 0.04)。差の主体はトーンマップではなく空の入力。
- 追記(2026-11-10・Rayleigh の色と地面アルベドを UE レベルの値にする試行。cook `a118_sky`・撮影 `sky1`。試行後に元の値へ戻した):
  Zen の `SkyAtmosphereComponent` を Rayleigh (0.00715, 0.01896, 0.0331)・地面アルベド 0.667(元は Rayleigh (0.0058, 0.01356, 0.0331)・
  アルベド 0.402)にすると、UE Standard ACES 比で **空の帯 0.78 → 0.92 / 0.91 / 0.99 / 0.88、彩度 0.36 → 0.27(UE 0.20)**。
  遠景 0.66・水面 0.60・日陰の壁 0.93 は変わらず。→ 空の明るさ・青さの差の大半は**レベル側の Rayleigh 色の調整**で説明でき、
  残りの地平の無彩色(UE 0.01〜0.02)は雲・SkyLight・aerial perspective 側。遠景と水面の 0.6 は空とは別(SkyLight 1.3・Lumen GI・底の屈折)。
- 追記(2026-11-10・UE の GI を切る。**以後の UE 撮影は Standard ACES(ACES 2.0)で統一**=ユーザー決定): `r.DynamicGlobalIlluminationMethod=0`
  (ログで LumenSceneLighting が消え DiffuseIndirectAndAO 0.9 ms だけ残るのを確認)、さらに `r.SkyLight=0`。フォグなし・SSR なし・Standard ACES:
  | UE の条件 | 遠景 Zen/UE(Zen 既定 / 空合わせ) | 水面 | 日陰の壁 | 地平の帯 UE 彩度 |
  |---|---|---|---|---|
  | Lumen GI あり | 0.62 / 0.66 | 0.57 / 0.60 | 0.94 | 0.02 / 0.01 |
  | GI なし | 0.72 / 0.78 | 0.57 / 0.60 | 0.95 | 0.11 / 0.11 |
  | GI なし + r.SkyLight 0 | 0.71 / 0.76 | 0.57 / 0.60 | 0.95 | 0.11 / 0.11 |
  GI を切ると遠景は 0.62 → 0.78 まで寄り、地平の無彩色も半分は GI 由来だった(Lumen が遠景に明るい間接光を乗せている)。**水面 0.57〜0.60 は
  GI・SkyLight・空・トーンマップのどれを変えても動かない** → 水そのもの(底の屈折表示・水面の拡散 / 反射の式)の差。`r.SkyLight 0` は画を変えなかった
  (この CVar が効いているかは未確認。SkyLight の寄与は別の方法で切り分ける必要あり)。
- 追記(2026-11-10・**線形(トーンマップ前)で比較**): UE は DumpGPU(c01・1920×1080・Standard ACES・フォグなし・GI なし・SSR なし。雲あり)の
  後処理前 SceneColor(PF_FloatRGBA。`E:/Temp/tb/a118/uedump.py` で読む。資源の版は内容で選ぶ = 版 id の並びは時系列でない)、Zen は viewmode 9
  (SceneColorHdr = 露出のみ・sRGB 符号化)を `r.AutoExposure.Compensation -2` でクリップ 0.1% に抑えて撮り(`shothdr.py`)、sRGB を逆変換。
  Zen はプローブ GI あり。日向の壁で正規化(線形係数 4.54):
  | 領域 | Zen 線形 RGB(正規化) | UE 線形 RGB | 輝度比 Zen/UE | 8 bit 最終画の比(参考) |
  |---|---|---|---|---|
  | 空 0-20 | (0.207, 0.346, 0.607) | (0.258, 0.465, 0.572) | 0.78 | 0.78 |
  | 空 80-100 | (0.236, 0.390, 0.671) | (0.296, 0.527, 0.645) | 0.78 | 0.78 |
  | 遠くの建物 | (0.361, 0.300, 0.295) | (0.408, 0.424, 0.410) | 0.74 | 0.72 |
  | **水面 中央** | (0.091, 0.124, 0.152) | (0.083, 0.127, 0.140) | **1.01** | 0.57 |
  | **日陰の壁** | (0.751, 0.590, 0.477) | (0.829, 0.609, 0.457) | **0.96** | 0.95 |
  **水面と日陰の壁は線形で一致**(水面 1.01・色もほぼ同じ)。最終画で水面が 0.57 に見えた差は水の陰影ではなく **後処理(露出の置き方)**:
  UE は補正 +1 EV・ヒストグラム測光で壁を曲線の上に置き、Zen は暗めに置くので、同じ ACES 2.0 でも暗部の圧縮が変わる。壁で 8 bit を正規化する
  比較は非線形で、暗部の比を過小に見せていた(以後は線形で比べる)。
  残る実装差は 2 つ: **空 0.78**(青は同じ 0.607 対 0.572。赤・緑が UE に多い = レベルの Rayleigh 色 + 雲)と **遠景 0.74**(UE の遠景は無彩色寄り
  (0.41, 0.42, 0.41)で Zen は赤み (0.36, 0.30, 0.30) = UE の aerial perspective(開始 0.1 km)の方が霞が強い。GI なしの UE に対し Zen は GI ありなので
  Zen の遠景が暗いのは間接光ではない)。
  撮影の罠: Zen の撮影を UE と並行して走らせるとテクスチャの常駐が間に合わず市松(プレースホルダ)が混ざり、日陰の壁が 1.8 倍に見えた(hdr2)。
  撮影は単独で回す。撮影物: `E:/Temp/tb/a118/ue_dump_fr_scenecolor.npy`(UE 線形)・`zen_hdr3_lin.npy`(Zen 線形)・`linear_cmp.png`
  (同じ露出・ガンマで並べた画)・`lincmp.py`。DumpGPU は `run_ue118_dumpgpu_fr.sh`(`-ForceRes` が無いと窓が 2.2:1 に縮んで構図が変わる。
  pawn の目の高さ 0・カメラ部品の無効化は a66 の place_raw と同じにする)。
- 追記(2026-11-10・**空を揃える(適用)**): `PL_Venice` の `SkyAtmosphereComponent` を UE レベル値に変更して保存した(Rayleigh (0.00715, 0.01896, 0.0331)・
  地面アルベド 0.667。Rayleigh のスケール高は Zen も 4 km で UE の exponential distribution 4.0 と同じだった = 変更なし)。cook `a118_sky3`。
  露出補正 +1 EV は UE と同じくレベルのデータに置いた: `PL_Venice` に `PostProcess` エンティティ(PostProcessVolume `_global` = true +
  ExposureEffect `_params.compensationEV` = 1・override on。2026-11-10)。`r.AutoExposure.Compensation` は開発用の差分で場面の値を持たせない
  (PostProcessVolume.md §の方針。CVar で撮った画と PP の画は一致 = 平均差 0.007/255)。最終画の壁の係数は 0.91 で UE と同じ置き方になる。
  | 領域 | 線形 Zen/UE(壁で正規化) | 最終画 Zen(+1 EV)/UE(Standard ACES・GI なし) |
  |---|---|---|
  | 空 0-20 / 80-100 | 1.22 / 1.21(彩度 0.58 / 0.55) | 0.93 / 0.91(彩度 0.19 / 0.19) |
  | 空 200-215(地平) | 1.25 | 0.98 |
  | 遠くの建物 | 0.87(変更前 0.74) | 0.87 |
  | 水面 中央 | 1.28(空が明るくなった分) | 0.76 |
  | 日陰の壁 | 0.95 | 0.98 |
  同じ大気パラメータで **Zen の空は日向の壁に対して 1.22 倍明るい**(色は一致)。候補: UE の SkyLight 1.3(キャプチャした場面 = 日向の建物や水面を
  含む)が壁に非物理的な環境光を足している / 雲 / 多重散乱の実装差。SkyLight を 0 にした UE ダンプは**空も 0 になった**(SceneColor の空画素が 0。
  Venice の空の描画が SkyLight に依存している様子。理由は未解明)ので切り分けに使えなかった。遠景 0.87 は残りの霞の差(UE の aerial perspective が強い)。
  最終画の比が線形の比と逆向きなのは露出の置き方と曲線の非線形のため。**判断の物差しは線形**(`lincmp.py`)にする。
  戻すとき: `level set ... SkyAtmosphereComponent '{"_rayleighScattering": {"_x": 0.005802, "_y": 0.013558, "_z": 0.0331}, "_groundAlbedo": {"_r": 0.402, "_g": 0.402, "_b": 0.402, "_a": 1.0}}'`。

- **SkyLight と雲の切り分け・空の差の正体(2026-11-10 追記)**: UE の SkyLight 強さをアクタ側で上書きしてダンプ(`ue_a118_dumpgpu.py --skylight N`)。
  前項の「SkyLight 0 で空も 0 になる」は**私の抽出ミス**(DumpGPU の SceneColor は版が十数個あり、非ゼロ率で選ぶと SkyLight 0 では影が真っ黒
  (GI なしだと影の光は SkyLight だけ)で完成版を落としていた。`extract118.py` は空と壁の両方が入っている版から選ぶ)。線形・日向の壁で正規化:
  | UE: SkyLight / 雲 | 空 0-20 / 80-100 Zen/UE | 遠景 | 水面 | 日陰 | UE 内の比(対 1.3・雲あり) |
  |---|---|---|---|---|---|
  | 1.3 / あり | 1.22 / 1.21 | 0.87 | 1.28 | 0.95 | - |
  | 1.0 / あり | 1.20 / 1.20 | 1.09 | 1.48 | 0.93 | 空 1.02・遠景 0.80・水面 0.86 |
  | 1.0 / なし(r.VolumetricCloud 0) | 1.18 / 1.17 | 0.79 | 1.39 | 0.94 | 雲は空の上端で 1.5%、120 行付近で 7〜9% |
  | 0 / あり | 1.11 / 1.10 | 1.00 | 2.40 | 0.91 | 空 1.10・遠景 0.87・水面 0.53 |
  | **1.0 / あり、Zen の地面アルベドを 0.402 へ戻す(cook `a118_sky5`)** | **0.97 / 0.97** | **1.00** | 1.31 | 0.93 | |
  空の 1.2 倍の正体は **`_groundAlbedo` 0.667 が誤り**(UE の Ground Albedo 170/255 は sRGB の `Color` 型。線形は 0.402 = Zen の元の値。前項で
  私が線形と誤読した)。多重散乱で地面の反射が空を持ち上げていた。SkyLight 1.3 → 1.0 は空に 2%・雲は 1.5% で、どちらも主因でない。
  `PL_Venice` の SkyAtmosphereComponent#132866 は Rayleigh (0.00715, 0.01896, 0.0331)・アルベド 0.402 で保存(2026-11-10)。
  「空 160-180」の帯(1.5〜1.9)は空でなく遠くの屋根(画像で確認)なので空の指標から外す。残る差は水面 1.3〜1.5(UE の SkyLight が水面に効く:
  0 → 1.3 で 1.9 倍)と日陰 0.93。UE の SkyLight に相当する「空の環境光の強さ」を Zen に場面のデータとして持つ案は `SkyLight.md`(設計・実装前)。
  罠: DumpGPU 1 回 17〜21 GB。E: が満杯だとダンプが黒い画(全画素 0)で終わり、ログに「ディスクに十分な空き領域がありません」が出る。撮る前に空きを見る。
