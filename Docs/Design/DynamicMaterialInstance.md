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
| `UMaterialInstanceDynamic::Create(Parent, Outer)` | `MaterialInstanceDynamic.TryCreate(ResMaterial parent, out instance)`(親未ロードなら false + 読み込み要求。無効な親は例外) |
| `SetScalarParameterValue(Name, float)` | `SetScalarParameterValue(string, float)` |
| `SetVectorParameterValue(Name, FLinearColor)` | `SetVectorParameterValue(string, Color)` / `(string, Vector4)` |
| `SetTextureParameterValue(Name, UTexture*)` | `SetTextureParameterValue(string, ResTexture)`(無効ハンドル = 親のテクスチャへ戻す) |
| `K2_GetScalarParameterValue` / `GetScalarParameterValue(Name, out)` | `GetScalarParameterValue(string)`(親に無い名前は例外。Set も同じ) |
| (無し) | `HasParameter(string)`(親が持つか。持たないかもしれない引数を試すときに使う) |
| `K2_GetVectorParameterValue` | `GetVectorParameterValue(string)`(Float3 の表は A=1 で返る) |
| `K2_GetTextureParameterValue` | `GetTextureParameterValue(string)`(実効値 = 上書き or 親) |
| `ClearParameterValues()` | 同名(親の値へ戻す。テクスチャ上書きも消える) |
| `CopyParameterOverrides(Source)` | 同名(同じ親の個体から。親が違えば例外) |
| `K2_InterpolateMaterialInstanceParams(A, B, Alpha)` | `InterpolateMaterialInstanceParams(a, b, alpha)`(全成分線形。テクスチャは alpha<0.5 で a、以上で b。alpha はクランプ) |
| `GetBaseMaterial()` | `Parent`(別名は置かない) |
| `UPrimitiveComponent::SetMaterial(Index, Material)` | `MeshComponent.SetMaterial(int, ResMaterial)` / `(int, MaterialInstanceDynamic)`(生成ラッパーの partial のメソッド) |
| `GetMaterial(Index)` | `MeshComponent.GetMaterial(int)`(上書き or メッシュ資産の既定。`MaterialInstanceDynamic.TryFromResource` で個体に戻せる) |
| `GetNumMaterials()` | `MeshComponent.GetNumMaterials()`(既定材質数と上書き表の長い方) |
| `CreateDynamicMaterialInstance(Index, Source?)` / `CreateAndSetMaterialInstanceDynamic(Index)` / `…FromMaterial(Index, Parent)` | `MeshComponent.TryCreateDynamicMaterialInstance(int, out instance, ResMaterial? parent = null)` の 1 つ(省略 = slot の現在材質が親。既に個体が差さっていればそれを返す。親が未ロードなら false) |

`Resource`(ResMaterial ハンドル)が個体の実体で、`SetMaterial` にそのまま渡せる。

## 2. データの通り道

| 層 | 実体 |
|---|---|
| Engine | `ResMaterial::CreateDynamicInstance(const ResMaterial* parent, guid)`: 親のパラメータブロックをコピー、表(textures/parameters/collections)/SourceHash/blendMode/flags は親の blob 内 view を共有、DXIL アクセサ(`PixelShader()` 等)と `Name()`/`HasBulkResident()` は親へ委譲。親は `ResourcePin`(型を落とした AddRef/Release ピン。**同型の `TResourcePtr<ResMaterial>` はクラス内で完全型要求を満たせない**ため Resource.h に足した基盤 API)で生かす。親に個体を渡すと根(cook 済み)を親にし値は元個体の現在値。 |
| 値 API | `SetScalarParameterValue` / `SetVectorParameterValue(name, rgba)`(使用成分だけ書く)/ `SetTextureParameterValue` / `Get*` / `ClearParameterValues` / `CopyParameterOverrides` / `InterpolateParameters` / `EffectiveTexture(i)`。動的でない資産への Set は false(Get は親でも可)。全て `DynamicGeneration()` を進める。テクスチャ上書きは `_textureOverrides`(Textures() と同じ並び。無効 = 親の値)。 |
| Renderer | `MaterialSystem::UpdateBlock(offset, span)`: CPU 正本 `_blob` をその場で書き換え `_dirtyBegin = min`。`Flush` は `min(_uploadedBytes, _dirtyBegin)` から末尾をコピー(append-only の追記分と統合)。同一キューで前フレームの読みより後にコピーが並ぶので in-place で安全。 |
| RenderIntegration | `MaterialBindingCache::Resolve`: 動的なら先に親を Resolve(PSO キャッシュを温める)、ブロックの焼き込みは `PatchBlock`(テクスチャは `EffectiveTexture(i)`。上書きテクスチャは Hard import でないので未ロードなら `RequestRoots`)、登録後 `_dynamic[guid] = {paramOffset, generation}`。`SyncDynamicMaterials()`(`RenderResourceBridge::SyncDynamicMaterials` ← `RenderSceneBinder::BeginFrame`、コレクション同期の直後)が世代差分を見て `PatchBlock` → `UpdateBlock`。bulk の主体(EnsureCpuBulk)は親の Guid。Invalidate / サンプラ設定変更で追跡も捨てる。 |
| Scripting(interop **v33**) | `materialDynamicCreate / GetParent / SetScalar / SetVector / SetTexture / GetScalar / GetVector / GetTexture / Clear / Copy / Interpolate`、`meshSetMaterial / meshGetMaterial / meshGetNumMaterials`(componentSerial = 個体、0 = 最初の MeshComponent)。`meshSetMaterial` は `OverrideMaterials()` を index+1 まで伸ばし、ロード済みなら typed ピンで持ち `MarkChanged` + `onEntityMutated`。書き手は Res の CPU 正本(const_cast。Material Parameter Collection と同じ割り切り)。 |
| C# | `ZenManaged/MaterialInstanceDynamic.cs`(`MaterialInstanceDynamic` + `MeshComponent` の partial)。 |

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
- レイトレースはベースカラー・マスク・しきい値を**パラメータブロック内の所在**から読む(Docs/Design/RayTracing.md §2.1)。SRV を結線へ写さないので、焼き直した欄・値の変更はそのまま RT に届く(2026-10-03。旧 `rtAlbedoTextureSrv` の作り直しは不要になった)。
- 上書きテクスチャは親の Hard 閉包に無い = 差し替え直後は未ロードのことがある。§5 で「テクスチャが使えるようになったら再焼き」を結線層が保証する
  (旧: 世代が変わらないので Ready 到達だけでは再焼きされず、C# 側で `LoadAsset` を先に済ませる作法に頼っていた)。
- 破棄 API(`ResourceManager` の procedural 行削除)/ Material Parameter Collection と同じ「PIE 二世界」での個体の写し / ベクトルの `SetVectorParameterValueByInfo` 系(レイヤパラメータ)は未対応。

## 5. テクスチャ待ちの再焼き(2026-09-30 設計・実装済)

### 5.1 問題
- `SetTextureParameterValue` に未ロードのテクスチャを渡すと、`PatchBlock` は読み込みを要求(`RequestRoots`)して欄に既定テクスチャを書く。
  再焼きの契機は `DynamicGeneration()` の変化だけなので、テクスチャが後で Ready になっても**既定テクスチャのまま描かれ続ける**。
  使用中の上書きテクスチャの再ロード・読み込み失敗(欠落表示への切り替え)も同じく拾わない。
- 作法(先に `LoadAsset`)は守られなかったときに黙って誤った絵になる = 契約として弱い。
- 通常マテリアル向けの表示待ち(`_materialsWaitingOnTexture` → `InvalidateMaterialBinding` + Reloaded)を個体に当てると、
  結線を捨てて Resolve し直す = **新しいパラメータブロックの追記**(D2 の「その場書き換え」に反し、差し替えのたびにバッファが育つ)。
- `rtAlbedoTextureSrv`(RT のアルベド近似)は Resolve 時の値のまま。再焼きで旧テクスチャの保持だけ外すと、RT が退役済みの SRV を
  引き続き参照しうる(寿命の不整合)。→ 2026-10-03 に RT がブロックの所在を読む方式へ変えて解消(RayTracing.md §2.1)。

### 5.2 決定
1. **個体の再焼きは `SyncDynamicMaterials` に一本化**。契機 = `DynamicGeneration()` の変化 **または** `DynamicEntry::repatchPending`。
2. **印を立てる契機(テクスチャ Guid 単位)**: ① 資源の Ready(再ロードの新世代を含む。`AddReadyListener`)、② 資源の失敗
   (新設 `ResourceManager::AddFailedListener`。FailedSelf / FailedDependency への遷移)、③ GPU 常駐状態の変化
   (`CollectTextureResidencyChangesSince`)。各契機で `MaterialBindingCache::MarkDynamicInstancesUsingTexture(texture)` が
   追跡中の全個体の `EffectiveTexture(i)` を走査し、一致した個体に印を立てる(**使用中の依存も未解決の待ちも同じ走査で拾う**。
   個体は少数なので逆引き表は持たない = 表の掃除漏れが起きない)。
3. **再焼きの後始末**(`SyncDynamicMaterials` 内):
   - ブロックはその場書き換え(`UpdateBlock`。paramOffset 不変)。
   - 結線の派生値(ストリーミング要求先。当初は `rtAlbedoTextureSrv` も。2026-10-03 廃止)をブロックから作り直して `_bindings[guid]` を更新する。
   - 結線の完全性を更新(`_bindingStates[guid].complete`)。未完成 → 完成なら旧い組(`_superseded`)を手放す。
   - 描画側の写しが変わる場合(派生値が変わった / 旧い組から新しい結線へ切り替わった)は、その材質を使う entity を
     **同じフレームで**再同期する(`SyncDynamicMaterials` が変更した材質 Guid を返し、`RenderSceneBinder::BeginFrame` が
     Reloaded として `ResyncAffectedEntities`。サンプラ設定の変更と同じ窓)。結線を捨てないので Resolve はキャッシュをそのまま返す。
   - 旧テクスチャの保持は、この再同期の後に外す(描画側の写しが旧 SRV を指したまま保持が消える窓を作らない。
     GPU の in-flight は RHI の遅延破棄が守る)。
4. **読み込み中と欠落の区別**: 資源が未ロードのとき、`RequestRoots` の**後**に `ResourceManager::GetState` を見る。
   Queued / Loading / PayloadReady = 読み込み中(中立の既定)、FailedSelf / FailedDependency = 欠落(カラー欄はマゼンタ)。
   要求前の Unknown では判定しない。
5. **通常マテリアルは従来どおり**(`_materialsWaitingOnTexture` → Invalidate + Reloaded)。個体はこの表に登録しない
   (登録すると Invalidate で追記になる)。通常マテリアルでも「資源が未ロード」経路(非 Hard の参照・パス後着)を待ちに登録し、
   ①②の契機でも表を引き取る(従来は GPU 常駐の変化だけ)。
6. 作法(先に `LoadAsset`)は不要にする。

### 5.3 保証の範囲外(明記)
- 個体を登録(`AddProcedural`)した直後の Ready 通知は、同期点で `InvalidateMaterialBinding` として適用される。登録 → 同期点 →
  結線の順(実運用の順)なら何も起きない。同期点より先に結線すると一度だけ結線を捨てて引き直す(ブロックが 1 つ追記される)。
- サンプラ設定の変更(`r.Material.MaxAnisotropy`)は全結線を捨てて引き直す = 個体もブロックを追記する(まれな設定変更の割り切り)。
- 親マテリアルの再ロードに個体は追従しない(個体は作成時の親を `ResourcePin` で保持。表・SourceHash はその世代のまま)。

### 5.4 却下
- Engine 側(`SetTextureParameterValue`)で同期ロード: ゲームスレッドを止める。
- 個体も Invalidate + 再 Resolve: ブロックの追記で際限なく育つ(D2 違反)。
- Ready 到達で `DynamicGeneration` を Engine 側から進める: Engine は描画側の待ち状態を知らない(D3 と逆)。
- テクスチャ → 個体の逆引き表: 表の掃除(個体の消滅・差し替え)が要り、漏れると再焼きしない。個体数は少なく走査で足りる。

### 5.5 検証
- RenderIntegrationTests `DynamicMaterialTextureWait.*`(実デバイス):
  - `OverrideTextureLoadedLaterIsBakedInPlaceWithoutNewGeneration`: 未ロードの上書き → 結線時は読み込み中の灰 → 資源 Ready・GPU 表示可能を経て
    同じ paramOffset の欄が実 SRV に焼き直される。世代は変わらない。
  - `MissingOverrideShowsMagentaThenRecoversOnPathRegistration`: パス未登録 → 欠落のマゼンタ → パス登録(失敗行の再試行)で回復。
  - 故障注入: binder の `MarkDynamicMaterialsUsingTexture` を外すと両方落ちる(2026-09-30 確認)。
- 通常マテリアルの表示待ちからの引き直しは従来経路(待ちの表)のまま。専用の結合テストは未整備(RenderCheck の実アセット経路で間接的に通る)。
- **未整備(2026-09-30)**: entity(メッシュ)を結線した状態での「同じフレームの Reloaded 再同期」「旧い組 → 新しい結線への切り替えと
  保持の解放順」「ストリーミング要求先の更新」「再焼き直後の破棄で旧世代が退役すること」の結合テスト(メッシュ資産を含む足場が要る)。
  Retail では失敗テストのマゼンタ検査がコンパイル対象外(欠落の既定値が灰になるため)。

## 6. cook 済みのマテリアルインスタンスを親にしたとき(2026-10-03)

cook 済みのマテリアルインスタンスは「根 + 上書きだけ」になった(MaterialInstance.md)。動的インスタンスの親にそれを渡すと:
- **根 = インスタンスの根**(`DynamicParentId` / C# の `Parent`・`GetBaseMaterial` は根を返す。UE の GetBaseMaterial と同じ)。
- 値の出発点 = インスタンスの現在値(根の既定 + インスタンスの上書き)。
- `ClearParameterValues` の戻り先 = **作った元の直近の cook 済みの値**(インスタンスから作ればインスタンスの値、根から作れば根の値、
  動的から作ればその戻り先)。旧来(インスタンスが自己完結の product だった頃)と同じ見え方を保つ。
- テクスチャの上書きは「上書きあり + 無効 Guid = 明示的な解除」を表せる。動的インスタンスの `SetTextureParameterValue(無効)` は
  従来どおり「親へ戻す」(= 上書きなし)。
