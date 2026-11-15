# マテリアルインスタンス: 根への参照 + 上書きだけ(設計 2026-10-03・未実装)

状態: **実装済(2026-10-03)**。Codex 設計レビュー 2 巡で合意(孤立した上書きテクスチャの契約は 2 巡目の指摘で追記)。2026-08-02 の決定(MI を自己完結の `Zen.Material` product に畳む。AssetSystemV2.md §6 の
依存 2 軸の表「マテリアルインスタンス→親 = Include あり・Reference なし」)を**見直す**。

## 0. なぜ見直すか(実測・確認済み)

- **cook**: MI の cook は毎回親のグラフを焼き直す(`MaterialInstanceCooker` → `MaterialBake.TryBake(parent.ToGraph())`)。
  シェーダのキャッシュ(`MaterialBake.CompileCached`)は「見る → 無ければコンパイル」で、**コンパイル中の同じものへの合流が無い**。
  Bistro の cold で `Zen-ShaderCompiler.exe` が **55 回**起動したが、出来上がる DXIL は **7 種類**(約 8 倍の重複。CPU 飽和の主因。
  EditorPerfMeasurement.md §11.1)。
- **ランタイムのメモリ**: MI ごとの `ResMaterial` が CAS から**自分用に DXIL を読み込んで持つ**(PSO を作った後に捨てるが、それまでは
  MI の数だけ複製)。Bistro: MI 132 個で読み込む DXIL の合計 **約 4.0 MB**、中身が違うのは 7 個。常駐は小さい(DXIL は退避・PSO は
  SourceHash で共有済み)が、読み込みの山が MI 数に比例する。

## 1. 決定

MI の product は **「根のマテリアルへの参照 + 上書きした値だけ」**(UE の MaterialInstanceConstant と同じ考え)。
シェーダ・表(パラメータ/テクスチャ/コレクション/RT 所在)・SourceHash・**既定値のブロック**は根のものを使い、MI は持たない。
上書きは**パラメータの永続 ID**(`parameterId`。根の product の表とオーサリング側の上書きの両方が持つ。リネーム不変)で持ち、
**ランタイムが根に結び付けるときに、根の今の既定ブロックへ適用する**。

| 項目 | MI の product が持つもの |
|---|---|
| 根 | 根のマテリアルの Guid(中間の MI はチェーンを cook で畳む = leaf-wins の合成は今のまま。ランタイムは 1 段だけ) |
| 値の上書き | `{ parameterId, 成分数, 値[4] }` の疎な表(スカラ・ベクトル) |
| テクスチャの上書き | `{ parameterId, texture Guid }` の疎な表。**行がある = 上書き**(Guid が無効 = 明示的な解除 = 欠落用の既定テクスチャ)、行が無い = 根の値を継承。今の「上書き行なし」と「無効 Guid の上書き行」の区別を保つ |
| ImportMap | 根(**Hard**。Include かつ Reference = cooker が明示的に書く。AssetSystemV2 §6 依存 2 軸の実装規則 2)+ 上書きテクスチャ(Hard) |

依存 2 軸の表は「MI → **根** = Include あり・Reference あり」(メッシュ→マテリアルと同じ象限)、「MI → **中間の MI** = Include あり・
Reference なし」(内容を畳む。今のまま)に分かれる。

これで次のことが**構造的に**起きない:
- 根の既定値・パラメータの追加を変えても MI の作り直しは要らない(上書きは ID で当たり、既定値は根の今の値)。
  = 「MI の作り直しに失敗して、古い既定値の入ったブロックが新しい根に結び付く」経路が無い。
- レイアウトの不一致で MI が読めなくなることが無い(ブロックを持たない)。根から消えた ID の上書きは**警告して飛ばす**
  (エディタの「kind 不一致の上書き = 警告スキップ」と同じ規則)。
- **契約: 上書きテクスチャは、根が今も使っているかに関係なく MI の必須の依存(Hard)**。根からそのパラメータが消えても、
  上書き先のテクスチャが読めなければ MI は `FailedDependency`(飛ばす処理には届かない)。今も MI の実効テクスチャはすべて Hard import
  なので、失敗の条件は今と同じ。孤立した上書きは MI の次の cook で落とす(cook は根のソースを Include として読むので、根の表に無い
  ID の上書きを警告して product に書かない。根の保存で MI の作り直しは必須ではないが、行われれば孤立は消える)。

## 2. ランタイム(C++)

1. **型**: product の型 ID は `Zen.Material` のまま(消費側 `TryGet<ResMaterial>` / 結線 / C# の `ResMaterial` を変えない)。
   `MaterialProduct` に「インスタンス」の形を足す(`instanceRoot` Guid・値の上書き表・テクスチャの上書き表。インスタンスはシェーダの
   chunk・表・ブロックを持たない)。product レイアウトが変わるので全 cooked は自動で作り直し(ProductSchemaStamp)。
2. **依存が揃った後の結び付け(基盤に足す)**: `Resource` に仮想 `RequiresLink()`(既定 false)と `Link(ResourceLinkContext&)` を足す。
   - ResourceManager は、結び付けが要る資産を**結び付けが成功するまで公開しない**: `PayloadReady` で `SelfOnly` の要求を完了させない・
     `TryGet`(どのポリシーでも)が返さない・完了コールバックも依存元への成功の伝播も Ready リスナーも、すべて結び付けの**後**。
     結び付けは行の Hard 依存が揃った時点(`ReadyWithHardDeps` へ移る直前。ゲームスレッド)で 1 世代につき 1 回。
   - `ResourceLinkContext` は Hard import の現世代を Guid で引ける(import に無い Guid・型違いは引けない = 失敗)。
   - 失敗 = `FailedSelf`(依存元は `FailedDependency`)。**再読み込みの失敗は既存の契約どおり旧世代を返し続ける**
     (ResourceManager.h の世代維持。初回の失敗だけが「無い」になり、結線は既定材質で描く)。
3. **再読み込みの伝播**: 今の `Reload` は直接の依存元だけを読み直す(ResourceManager.cpp `_dependents`)。結び付けで**他の資産を
   ピンで持つ**資産は、相手が新しい世代になったら自分も結び直さないと旧世代を持ち続ける。そこで「結び付けた相手」(`Link` が引いた Guid)
   を逆引きに記録し、`Reload` は**結び付けの逆引きを推移的に**たどって対象を一度ずつ再キューする
   (例: テクスチャ T → 根(T を Hard import = 今も読み直される)→ MI(根に結び付け = 新たに読み直される))。
   Hard import しているだけで結び付けていない資産(メッシュ → マテリアル。Guid だけ持つ)へは広げない(テクスチャ 1 枚の更新で
   全メッシュを読み直さない)。
4. **ResMaterial のインスタンス**: `Link` で根を引き、`TResourcePtr<ResMaterial>` で生かし、表・SourceHash・フラグを根の blob 内 view で共有する
   (`CreateDynamicInstance` と同じ手順を共通化)。ブロック = 根の既定ブロックの写し + 上書きの適用。テクスチャの上書きは
   「上書きあり」の印付き(今の `_textureOverrides` の「無効 Guid = 継承」に、明示的な解除を表す印を足す)。
   DXIL のアクセサと常駐の問い合わせ(`HasBulkResident`)は根へ委譲(動的インスタンスと同じ)。**bulk の再取得・退避は根の Guid を渡す**
   (`EnsureCpuBulk` / `EvictCpuBulk` の対象は bulk の持ち主 = 根。インスタンスは bulk を持たないので、インスタンスの Guid への
   `EnsureCpuBulk` は未常駐なら失敗にする = 読み直しても DXIL は戻らない。結線は根の Guid を渡している)。
   `IsDynamicInstance()`(値を実行時に書き換えられる個体)とは区別する: 根を持つか = `InstanceRoot()`、値 API の可否 = 動的かどうか。
5. **結線(MaterialBindingCache)**: 根を持つなら先に根を Resolve(PSO を温める)→ 自分のブロックを登録(動的インスタンスと同じ道。
   世代同期の `_dynamic` 追跡は動的だけ)。bulk の主体は根の Guid。MI 自身の新しい世代が Ready になれば、今の
   `ApplyResourceReady` → `InvalidateMaterialBinding` で結線が作り直される(§2-3 の伝播で MI も新しい世代になる)。
6. **動的インスタンスの親に MI**: 根 = MI の根、値の出発点 = MI の現在値(今の「動的を親にしたとき」と同じ規則)。

## 3. cook(C#)

1. **MI の cook はシェーダもレイアウトも作らない**: 親チェーンの解決(全祖先を `OpenDependencySource` = Include 依存の記録)と
   leaf-wins の合成は今のまま。合成した上書きを ID 付きの疎な表として書き、根を Hard import として明示する。根のグラフは焼かない。
2. **根の cook** は今のまま。
3. **シェーダのコンパイルの合流**: `CompileCached` に「コンパイル中の同じキーへの合流」(キー → 実行中の Task)を足す
   (根同士で同じソースが並行に来る場合。Bistro は根も 134 個あり、グラフはほぼ同じ)。

## 4. エディタの同期

- MI の解決(cook-on-resolve)は依存として根を返す → SceneSync の deps-first が根を先に登録する(今の仕組みのまま)。
- **根を保存したとき**: MI の作り直しは要らない(§1)。ランタイムの `Reload(根)` が §2-3 の伝播で MI を結び直す。
- **中間の MI を保存したとき**: それを畳んでいる leaf の MI は作り直しが要る(Include)。ランタイムの参照(`RuntimeDependencies`)には
  中間の MI が現れないので、逆引きは **cook の記録(.cookmanifest の Include 依存 = 実際に開いたソース)** から取る:
  `AssetPathResolver` が持つ cook の記録(`CookedEntry.SourceDeps`)から「この id を Include 依存に持つ、cook 済みの資産」を引き、
  SceneSyncService は `NotifyAssetSaved(id)` で**送信済み**のものを解決し直して(cook)送る。
- **部分的な失敗**: 送り直しの集合のうち cook に失敗したものは送らない(旧世代のまま。ログに出す)。§1 により、根だけが送られて MI が
  古いままでも、MI の上書きは ID で根の今の既定へ当たるので「古い既定値が新しい根に結び付く」ことは無い(古いのは MI 自身の上書きだけ)。

## 5. 失うもの・リスク

- 根が読めないと MI も読めない(今は MI が自己完結)。= メッシュ→マテリアルと同じ扱い。
- ResourceManager に「結び付け」と「結び付けの逆引きによる推移的な再読み込み」を足す(基盤の変更。全資産型に効く順序の契約)。
- product レイアウトの変更 = 全マテリアル再 cook(1 回)。

## 6. テスト(わざと壊すと落ちること)

- C#: MI の cook がシェーダコンパイラを起動しない(数える)/ MI の product に DXIL の chunk もブロックも無く、根の Hard import と
  ID 付きの上書きがある / テクスチャの「上書きなし」と「明示的な解除」が区別されて product に出る / 中間 MI の保存で leaf が作り直されて
  送られる / 並行に同じソースを `CompileCached` してもコンパイルは 1 回。
- C++(EngineTests):
  - 根 + MI を読み、MI の表・SourceHash が根と同じ・ブロックは根の既定 + MI の上書き / 根から消えた ID の上書きは飛ばす(警告)/
    根から消えたパラメータの上書きテクスチャが読めないと MI は `FailedDependency`(契約どおり)。
  - 結び付け前の MI は `SelfOnly` でも `TryGet` でも返らない・完了コールバックが半完成を見ない / 結び付けの失敗で依存元が Ready にならない。
  - 根を `Reload` すると MI が新しい世代に結び直す・根の既定値の変更が MI に反映される / **テクスチャ T を `Reload` すると根と MI が読み直される**
    (結び付けの推移)/ メッシュは読み直されない。
  - 再読み込みの失敗で旧世代が返り続ける / 根の bulk を退避しても MI の DXIL アクセサが根に委譲される / 動的インスタンスの親に MI /
    テクスチャの明示的な解除が欠落用の既定テクスチャで結線される。
- 計測: Bistro cold のシェーダコンパイラの起動回数(55 → 7 前後)と読み込み時の DXIL(4.0 MB → 根の分だけ)。

## 7. 実装(2026-10-03)

| 層 | 実体 |
|---|---|
| 基盤 | `Resource::RequiresLink` / `Link(ResourceLinkContext&)`(Resource.h)。ResourceManager: `Row::linkPending`(結び付けまで SelfOnly でも公開しない・TryGet も返さない)、`SettleRow` の先頭で `LinkRow`(失敗 = FailedSelf)、結び付けの逆引き `_linkTargets` / `_linkDependents`(detach で外す)、`Reload` が逆引きを推移的にたどる。テスト = EngineTests `ResourceDependencyTest`(結び付け 4 本) |
| product | `MaterialProduct` Field 18〜20(`instanceRoot` / `valueOverrides` / `textureOverrides`)+ `MaterialProductValueOverride` / `MaterialProductTextureOverride` |
| ResMaterial | `HasInstanceRoot` / `InstanceRoot` / `InstanceRootId`(cook 済み・動的の両方)、`IsDynamicInstance` は動的だけ。`LoadProduct` のインスタンス分岐、`Link`(根の今の既定ブロック + ID で上書き。消えた ID は警告して飛ばす)、`AdoptRoot`(動的インスタンスと共通)。テクスチャの上書きは `{texture, overridden}`(明示的な解除を表す)。動的インスタンスの `ClearParameterValues` の戻り先 = 作った元の直近の cook 済みの値。テスト = EngineTests `CookedMaterialInstanceTest`(4 本)+ 既存の DMI テスト |
| 結線 | `MaterialBindingCache::BuildBinding`: 根を持つなら先に根を Resolve・bulk の主体は根(`_dynamic` の追跡は動的だけ) |
| cook | `MaterialInstanceCooker`: `MaterialBake.TryBuildLayout`(コード生成 + 配置のみ)で根の表を作り、上書きを ID 付きで `MaterialBake.WriteInstance`(bulk なし・根と上書きテクスチャを Hard import)。`MaterialBake.CompileCached` に進行中のコンパイルへの合流。テスト = `MaterialInstanceCookerTests`(13 本。生成 writer の payload とのバイト一致)・`MaterialShaderCacheTests`・golden `MaterialProductGoldenTests`(根・インスタンス) |
| 同期 | `ISyncAssetPathResolver.CookedDependentsOf`(AssetPathResolver = cook の記録の Asset 依存から)、`SceneSyncService.NotifyAssetSaved` が送信済みの cook 依存元も送り直す。テスト = `SceneSyncServiceTests` / `AssetPathResolverTests` |

## 8. 再確認(2026-10-04)

- **実アセット**: 常設の RenderChecks のレベルには MI がほぼ無い(Sponza 1 個・glTF Feature Tests 0 個)ので、Bistro(MI 132 個・根 2 個 = 120 + 12)を
  一時シナリオで撮った: 警告・エラー 0、2 回撮って完全一致、ライティング・アルベド(メッシュレット経路)とも MI ごとのテクスチャが出ている(目視)。
  cook 済みの MI 132 個はすべて bulk なし。**常設のシナリオに MI を含むレベルが無い**のは残課題(Bistro は git 管理外)。
- **受け入れた代償**:
  - 根の既定テクスチャは根の Hard import なので、MI がすべて上書きしていても読み込まれる(根 1 つにつき 1 回。旧方式では読まれなかった)。
  - 結線は MI ごとに根も Resolve する(根のブロック 1 個と根のテクスチャの保持が増える)。
  - 動的インスタンスは、根の再読み込みに追従しない(従来どおり。DynamicMaterialInstance.md)。
- **再確認で直したもの**: `IndexProcedural` が行の `linkPending` を持ち越さない(同じ Guid の前の正本が未結び付けだった場合に、手続き生成の資産へ
  `Link` を呼んで失敗させない)。
