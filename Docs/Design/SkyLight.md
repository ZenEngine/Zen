# SkyLightComponent(空の環境光の強さを場面のデータに置く)

作成: 2026-11-10。状態: **実装済(2026-11-10。`_cubemap` は未実装 = §2.1 の注)**。
関連: `RenderPipeline.md`(§Environment の SkyLight 焼き)/ `RenderBinding.md`・`ComponentBinding.md`(結線層)/
`UeSceneComparison_Findings.md` F-026(発端の計測)/ `GlobalIlluminationArchitecturePlan.md`(プローブ GI)。

## 0. 発端と結論

c01 運河の線形比較(トーンマップ前。日向の壁で正規化)で Zen の空が UE より 1.2 倍明るかった。切り分けの結果:

| UE 側の条件(SkyLight 強さ / 雲) | 空 Zen/UE | 備考 |
|---|---|---|
| 1.3 / あり(レベルの値) | 1.22 | |
| 1.0 / あり | 1.20 | SkyLight 1.3 → 1.0 で壁に対する空は 2% しか動かない |
| 1.0 / なし | 1.18 | 雲は上端で 1.5%(地平近くで 7〜9%) |
| 0 / あり | 1.10 | 影が真っ黒になる(UE は GI なしだと影の光は SkyLight だけ) |
| **1.0 / あり、Zen の地面アルベドを 0.402 に戻す** | **0.97** | 遠景 1.00・日陰 0.93 |

差の正体は Zen の `SkyAtmosphereComponent._groundAlbedo` を 0.667 にした私の誤変換(UE の Ground Albedo 170/255 は sRGB の Color。
線形では 0.402 = Zen の元の値)。**SkyLight の強さは空の見た目の差の主因ではない**。ただし UE の SkyLight は影・水面・遠景に効く
(0 → 1.3 で水面 1.9 倍・遠景 1.15 倍)ので、場面を揃えて比べるには Zen にも「空の環境光の強さ」を**場面のデータとして**持つ入口が要る。
CVar や PreviewScene の直叩きでは比較条件がレベルに残らない(`PostProcessVolume.md` の露出補正と同じ理由)。

## 1. 今あるもの(確認済み)

- レンダラ `SkyLightFeature`(`Renderer/Public/ZnRenderer/SkyLightFeature.h`)が IBL 一式(環境 BRDF LUT・ソースキューブ・SH9・GGX プリフィルタ)を持つ。
  - 手続き経路 `CaptureFromSkyView`: SkyView LUT → キューブ → SH9 + プリフィルタ。**強さのつまみは無い**(= 大気から導出した物理値 1.0 固定)。
    大気の入力が変わったフレームだけ焼き直す(`_proceduralCaptureKey`)。
  - 外部キューブ経路 `SetCubeSource` + `SetCubeSourceTransform(yaw, intensity)`: cooked TextureCube を向き・強さを焼き込んで展開し、背景もそのキューブで描く。
    呼び手は `RenderIntegration/Private/PreviewScene.cpp`(サムネイル・プレビュー)とテストだけ。**レベルから指定する手段は無い**。
  - `CollectNode.cpp:123`: 大気が有効で外部キューブが無いときだけ手続きキャプチャ。
- 消費側(ライティングの SH / プリフィルタ、SSR の空補完、ReflectionProbe の空補完、水面の環境光、パストレーサ、`gi.bakevolume`)はすべて
  `SkyLightFeature` の SRV を読む。**強さを焼き込みの前に掛ければ消費側は無改造**(外部キューブ経路が既にそうしている)。
- Engine に SkyLight の Component は無い(`Engine/Public/ZnEngine/Components/` は SkyAtmosphere・VolumetricCloud・VolumetricFog)。
  レベルの標準環境(`SceneLevelComposer.StandardEnvironment`)は Sun + SkyAtmosphere。

## 2. 契約

### 2.1 Component(純データ。`ZnEngine/Components/SkyLightComponent.h`)

| 欄 | 型・既定 | 意味 |
|---|---|---|
| `_intensity` | float・**1.0**(≥ 0) | 空の環境光の倍率。1.0 = 大気から導出した物理値そのまま。1.0 以外は「芸術的な上書き」(詳細パネルの説明文に明記) |
| `_color` | LinearColor・白 | 倍率に掛ける色(UE の Light Color と同じ置き場) |
| `_lowerHemisphereBlack` | bool・false | true で下半球を 0 にして焼く(UE の Lower Hemisphere Is Black。Venice は true)。false は大気の地面側(アルベド)をそのまま使う |
| `_cubemap`(未実装) | TextureCube 参照・なし | 指定すると外部キューブ経路(背景もこのキューブ)。今の `PreviewScene` の直叩きをデータへ移す入口。Component が cooked 資源を参照する形がまだ無い(`ResourceRef` を持つ Component が無い)ので、その形を決めてから足す |
| `_cubemapYawDegrees`(未実装) | float・0 | 外部キューブの Y 軸回転 |

- 1 World に 1 つ。2 つ以上あれば**最後に同期されたものが勝ち、警告を 1 回**出す(SkyAtmosphere / VolumetricFog と同じ単一レコードの規約)。
- **無ければ今と同じ**(手続き・1.0・下半球あり)。既存レベルの画は変わらない(RenderChecks の Golden 不変が受け入れ条件)。
- 入れないもの: UE の「場面のキャプチャ」(日向の建物や水面を含むキューブ)。Zen ではプローブ GI が同じ役割を物理的に担っており、
  同じ光を 2 回数える入口を作らない。比較で UE の 1.3 を再現したいときは `_intensity` 1.3 を場面に書く(どこで何を足したかがレベルに残る)。

### 2.2 レンダラ側(`SkyLightFeature` に足すもの)

- `SetProceduralScale(r, g, b, lowerHemisphereBlack)`(r,g,b = 強さ × 色): 手続きキャプチャの SkyView → キューブ展開(`CsSkyViewToCube`。
  定数 `proceduralScale` / `proceduralLowerHemisphereBlack`)で掛ける。**焼き直しの判定にこの値を含める**(`_proceduralCaptureScale` /
  `_proceduralCaptureLowerHemisphereBlack`。変えたフレームに焼き直す。含め忘れると値を変えても画が動かない)。
- 外部キューブ経路は既存の `SetCubeSourceTransform(yaw, intensity)` を使う(倍率の意味を手続き経路と揃える: どちらも「焼き込む前の放射輝度に掛ける」)。
- 背景の空(大気の描画)には掛けない。UE の SkyLight も背景を変えない(環境光だけ)。これで「空は一致・影の明るさだけ違う」比較ができる。

### 2.3 結線(`RenderIntegration/Private/Binders/AtmosphereBinders.cpp`)

- `SkyLightRenderBinder final : SingleRecordBinderBase`(SkyAtmosphere / VolumetricClouds / VolumetricFog と同じ形。`AtmosphereBinders.cpp`)。
  `Sync` で 強さ(負は 0)× 色 と下半球を `SkyLightFeature::SetProceduralScale` へ写す。最後の Component が外れたら既定(1・下半球あり)へ戻す。
- `PreviewScene` の直叩きは残す(World の無いプレビュー経路。Component を要求しない)。

### 2.4 エディタ・標準環境

- 標準環境(`SceneLevelComposer.StandardEnvironment`)は `SkyLight` エンティティ(既定値)を足す(SchemaDump に型が無い古い環境では省く)。
  import-scene で作るレベルに既定で入る。既存レベル(`PL_Venice` など)には入っていない = 従来どおりの画。
- 追加メニュー(`Rendering/Environment/Sky Light`)・詳細パネルは既存の Component と同じ機構。アイコンは未登録(汎用)。
- 将来の環境の束(時刻 → 太陽・空・雲・環境光を一括で動かす DayCycle 相当)ができたら、その一部になる。先にこの Component を単体で入れる。

## 3. テスト(合否)

- `SkyLightUnitsTest.ProceduralScaleMultipliesTheSkyIrradianceAndRecaptures`: 一様な SkyView LUT で倍率 (2,1,4) → SH9 の DC が成分ごとに
  その倍(±2%。同じ空の入力で焼き直す = 鍵に含まれている証拠)、下半球 0 → DC が半分(±3%)、既定へ戻すと元の値。
- 既存 `ProceduralSkyRecapturesOnlyWhenTheSkyInputsChange`(空の入力で焼く / 焼かない)は不変。
- `SceneLevelComposerTests`: 標準環境に `SkyLightComponent` が入る(ルート 4 つ)。
- `.\Verify.ps1 -SkipTests -RenderChecks`: 既存シナリオの Golden 不変(Component 無しの既定が今と同じことの実機確認)。

## 4. 比較の運用(F-026 の続き)

- 既定の比較は**両方 1.0**(UE のレベルは 1.3 なので UE 側を 1.0 に上書きして撮る: `E:/Temp/tb/a118/scripts/ue_a118_dumpgpu.py --skylight 1.0`)。
- UE の値をそのまま再現する比較は Zen の `_intensity` 1.3・`_color` (207,235,255)/255・`_lowerHemisphereBlack` true を場面に書く。
- 物差しは線形(DumpGPU 対 viewmode 9。`lincmp.py`)。8 bit を壁で正規化する比較は暗部を過小評価する。
