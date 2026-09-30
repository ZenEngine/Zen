# Dynamic Material Instance(実行時マテリアル個体)

状態: **実装済(2026-09-27)・実機目視未**。UE の `UMaterialInstanceDynamic` / `UPrimitiveComponent` の材質 API と**同じ名前・同じ意味**で
C# から使える。テスト: EngineTests `DynamicMaterialInstanceTest`(4 本)/ RendererTests `MaterialSystemUpdateBlockTest`(GPU 読み戻し)/
ScriptingTests `ScriptDynamicMaterialTest`(C# `DynamicMaterialProbeScript` の 8 条件往復)。

## 0. 何か

- **cook 済みマテリアル(親)から実行時に作る個体**。パラメータ(スカラ / ベクトル / テクスチャ)を**名前**で書き換えられ、次フレームの描画から効く。
- **シェーダは親と共有**(PSO は SourceHash キーで同じもの)。個体が増えても PSO は増えない。増えるのは共有マテリアルバッファのブロック 1 個(数十〜数百 B)。
- **保存されない**。スクリプトが Play 中に作って差す(UE と同じ)。保存済みシーンに残った上書き欄は解決できず既定材質で描かれる。
- 個体の identity は**合成 Guid**(セッション内のみ有効)。`ResourceManager::AddProcedural` で所有登録され行は Ready。破棄 API は無し(v1。procedural 行の削除口が無いため。個体は Play 寿命に釣り合う想定)。

## 1. C# API(UE と同名)

| UE | Zen(`ZenManaged`) |
|---|---|
| `UMaterialInstanceDynamic::Create(Parent, Outer)` | `MaterialInstanceDynamic.Create(ResMaterial parent)`(親未ロードなら null + 読み込み要求) |
| `SetScalarParameterValue(Name, float)` | `SetScalarParameterValue(string, float)` |
| `SetVectorParameterValue(Name, FLinearColor)` | `SetVectorParameterValue(string, Color)` / `(string, Vector4)` |
| `SetTextureParameterValue(Name, UTexture*)` | `SetTextureParameterValue(string, ResTexture)`(無効ハンドル = 親のテクスチャへ戻す) |
| `K2_GetScalarParameterValue` / `GetScalarParameterValue(Name, out)` | `GetScalarParameterValue(string)` / `TryGetScalarParameterValue(string, out float)` |
| `K2_GetVectorParameterValue` | `GetVectorParameterValue(string)` / `TryGet...`(Float3 の表は A=1 で返る) |
| `K2_GetTextureParameterValue` | `GetTextureParameterValue(string)` / `TryGet...`(実効値 = 上書き or 親) |
| `ClearParameterValues()` | 同名(親の値へ戻す。テクスチャ上書きも消える) |
| `CopyParameterOverrides(Source)` | 同名(同じ親の個体から。親が違えば false) |
| `K2_InterpolateMaterialInstanceParams(A, B, Alpha)` | `InterpolateMaterialInstanceParams(a, b, alpha)`(全成分線形。テクスチャは alpha<0.5 で a、以上で b。alpha はクランプ) |
| `GetBaseMaterial()` | 同名(= `Parent`) |
| `UPrimitiveComponent::SetMaterial(Index, Material)` | `MeshComponent.SetMaterial(int, ResMaterial)` / `(int, MaterialInstanceDynamic)`(拡張メソッド) |
| `GetMaterial(Index)` | `MeshComponent.GetMaterial(int)`(上書き or メッシュ資産の既定。`MaterialInstanceDynamic.FromResource` で個体に戻せる) |
| `GetNumMaterials()` | `MeshComponent.GetNumMaterials()`(既定材質数と上書き表の長い方) |
| `CreateDynamicMaterialInstance(Index, Source?)` | 同名(省略 = slot の現在材質が親。既に個体が差さっていればそれを返す) |
| `CreateAndSetMaterialInstanceDynamic(Index)` | 同名 |
| `CreateAndSetMaterialInstanceDynamicFromMaterial(Index, Parent)` | 同名 |

`Resource`(ResMaterial ハンドル)が個体の実体で、`SetMaterial` にそのまま渡せる。

## 2. データの通り道

| 層 | 実体 |
|---|---|
| Engine | `ResMaterial::CreateDynamicInstance(const ResMaterial* parent, guid)`: 親のパラメータブロックをコピー、表(textures/parameters/collections)/SourceHash/blendMode/flags は親の blob 内 view を共有、DXIL アクセサ(`PixelShader()` 等)と `Name()`/`HasBulkResident()` は親へ委譲。親は `ResourcePin`(型を落とした AddRef/Release ピン。**同型の `TResourcePtr<ResMaterial>` はクラス内で完全型要求を満たせない**ため Resource.h に足した基盤 API)で生かす。親に個体を渡すと根(cook 済み)を親にし値は元個体の現在値。 |
| 値 API | `SetScalarParameterValue` / `SetVectorParameterValue(name, rgba)`(使用成分だけ書く)/ `SetTextureParameterValue` / `Get*` / `ClearParameterValues` / `CopyParameterOverrides` / `InterpolateParameters` / `EffectiveTexture(i)`。動的でない資産への Set は false(Get は親でも可)。全て `DynamicGeneration()` を進める。テクスチャ上書きは `_textureOverrides`(Textures() と同じ並び。無効 = 親の値)。 |
| Renderer | `MaterialSystem::UpdateBlock(offset, span)`: CPU 正本 `_blob` をその場で書き換え `_dirtyBegin = min`。`Flush` は `min(_uploadedBytes, _dirtyBegin)` から末尾をコピー(append-only の追記分と統合)。同一キューで前フレームの読みより後にコピーが並ぶので in-place で安全。 |
| RenderIntegration | `MaterialBindingCache::Resolve`: 動的なら先に親を Resolve(PSO キャッシュを温める)、ブロックの焼き込みは `PatchBlock`(テクスチャは `EffectiveTexture(i)`。上書きテクスチャは Hard import でないので未ロードなら `RequestRoots`)、登録後 `_dynamic[guid] = {paramOffset, generation}`。`SyncDynamicMaterials()`(`RenderResourceBridge::SyncDynamicMaterials` ← `RenderSceneBinder::BeginFrame`、コレクション同期の直後)が世代差分を見て `PatchBlock` → `UpdateBlock`。bulk の主体(EnsureCpuBulk)は親の Guid。Invalidate / サンプラ設定変更で追跡も捨てる。 |
| Scripting(interop **v33**) | `materialDynamicCreate / GetParent / SetScalar / SetVector / SetTexture / GetScalar / GetVector / GetTexture / Clear / Copy / Interpolate`、`meshSetMaterial / meshGetMaterial / meshGetNumMaterials`(componentSerial = 個体、0 = 最初の MeshComponent)。`meshSetMaterial` は `OverrideMaterials()` を index+1 まで伸ばし、ロード済みなら typed ピンで持ち `MarkChanged` + `onEntityMutated`。書き手は Res の CPU 正本(const_cast。Material Parameter Collection と同じ割り切り)。 |
| C# | `ZenManaged/MaterialInstanceDynamic.cs`(`MaterialInstanceDynamic` + `MeshComponentMaterialExtensions`)。 |

## 3. 決定事項

| # | 決定 | 却下 |
|---|---|---|
| D1 | 個体 = ResMaterial(合成 Guid の procedural 資産)。結線(SlotMaterialResolve)は既存の上書き欄 `_overrideMaterials` をそのまま通る | 専用のインスタンス型を Engine/Renderer に新設(結線・シリアライズ・C# 参照の型が二重になる) |
| D2 | 値の更新は登録済みブロックの**その場書き換え**(UpdateBlock + dirty 範囲) | 変更ごとに新ブロック追記(毎フレーム書く用途でバッファが際限なく育つ) |
| D3 | 描画側が**世代差分**で写す(フレーム先頭 1 回。コレクションと同形) | Set のたびに Renderer へ push(Engine は Renderer を知らない契約に反する) |
| D4 | PSO は SourceHash 共有。個体は DXIL を持たず親のバイト列を見せる | 個体ごとに DXIL コピー(常駐が個体数に比例) |
| D5 | 名前引き(UE と同じ)。同一性は parameterId だが個体 API は表示名で引く | parameterId(Guid)だけの API(スクリプトから書けない) |
| D6 | 破棄 API は v1 に無い(procedural 行の削除口が無い) | 個体ごとの Release(ResourceManager の寿命規則を先に決める必要がある = 後回し §4) |

## 4. 罠 / 後回し

- **保存されない**: エディタで Play を止めるとゲーム World ごと消える。エディタ World の Entity に差した個体は上書き欄に合成 Guid が残る(保存すると解決不能の欄になる)。エディタ側で個体を作らない契約。
- `MeshMaterialBinding.rtAlbedoTextureSrv`(レイトレースのアルベド近似)は Resolve 時の値のまま(テクスチャ差し替えは世代同期で追わない)。
- 上書きテクスチャは親の Hard 閉包に無いので、差し替え直後のフレームは未解決(欄の役割の既定テクスチャ。MaterialDefaultTextures.md)で描かれ、Ready 後の次の世代同期で焼かれる … ただし世代は変わらないので **Ready 到達だけでは再焼きされない**。当面は C# 側で `LoadAsset` を先に済ませる作法(次: ResourceReady リスナーで dirty を立てる)。
- 破棄 API(`ResourceManager` の procedural 行削除)/ Material Parameter Collection と同じ「PIE 二世界」での個体の写し / ベクトルの `SetVectorParameterValueByInfo` 系(レイヤパラメータ)は未対応。
