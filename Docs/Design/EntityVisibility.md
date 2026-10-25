# Entity Visibility 設計(アウトライナー目アイコン ⇄ ランタイム)

作成: 2026-09-04。状態: **実装済(2026-09-05。§8 の 1〜6 完了・実機目視は未)**。
前提工事として結線層を登録制に開いた(Docs/Design/RenderBinding.md)。可視性の漏斗は
`RenderSceneBinder::SyncEntity` の入口 1 行で、型固有 binder / feature に判定コードは存在しない。

## 実装メモ(2026-09-05)

| 層 | 実装 |
|---|---|
| ランタイム Entity/World | `Entity::_flags`(Visible/EditorHidden/VisibleInHierarchy)+ `World::SetVisible/SetEditorHidden`(サブツリー再計算・変化した entity だけ変更リスト)。SetParent でも再計算。`CloneWorld` は Visible 複製・EditorHidden 破棄 |
| cooked Prefab/Level | 'ZPFB' **v2**(entity record に `visible:uint8`)。PrefabCookHost は JSON `visible`(省略=true)を読む。テストの手組み payload も v2 |
| 描画 | `RenderSceneBinder::SyncEntity` 先頭で `!IsVisibleInHierarchy()` → RemoveEntity(+子孫)。`RenderIntegrationTests` で固定 |
| IPC | `SceneSetVisibilityMsg{entityId, visible, editorHidden}` + `SceneSpawnMsg.visible`(Field 5)。applier `SetVisibility` |
| C# モデル/永続 | `Entity.Visible` / `EntityRecord.Visible`(省略=true)/ `SetEntityVisible`(Kind=VisibilityChanged, Undo 可) |
| C# 一時非表示 | `IEntityVisibilityService`(Core 契約+既定実装。document 外=Dirty/Undo/保存なし。シーン切替で破棄。階層合成の導出もここ)。SceneSyncService が購読して送信、スナップショットでも送る |
| Outliner | セルは状態を持たず行 VM にバインド(`IsHiddenInHierarchy`/`IsHiddenByAncestor`/`IsPersistentlyHidden`/`ToggleVisibilityCommand`)。H=Hide Selected / Ctrl+H=Show All / 右クリック Isolate。永続非表示は名前斜体 |
| Details | Entity ヘッダに「Visible in Game」チェック(永続。Undo 可) |
| C# スクリプト | `Entity.Visible { get; set; }` / `Entity.IsVisibleInHierarchy`(interop v16) |
| Mock | `SceneComponent.bVisible` 撤去 |

残: 実機目視(§6 実機)、Prefab 上書き差分への Visible 反映(現状は Name と同様に差分保存の対象外)、
Saved/ への目アイコン永続化(§7)。

## 0. 現状(調査結果)

「連動していない」のではなく **可視性という概念がどの層にも存在しない**。

| 層 | 現状 | 根拠 |
|---|---|---|
| Outliner 目アイコン | `<ToggleButton Classes="eye" />` にバインド無し。アイコン切替だけ | `ZenEditor.SceneOutliner/Views/OutlinerVisibilityCell.axaml:60` |
| 同上の副作用 | 状態が ToggleButton(コントロール)に居るため TreeDataGrid のセル再利用で別行へ移る/再構築で消える | `SceneOutlinerViewModel.cs:104-113` |
| 編集モデル `Entity` | Id/Name/Components/Children のみ | `ZenEditor.Core/Assets/Entity.cs` |
| 永続 `EntityRecord` | 可視フィールド無し | `EntityAssetPersistence.cs:12-15` |
| IPC | Scene* 9 op に可視 op 無し | `EditorLinkMessages.h:232-297` |
| ランタイム `Entity` | flags 無し | `ZnEngine/Entity/Entity.h:96-106` |
| `RenderSceneBinder::SyncComponent` | 型別 dispatch のみ。可視ゲート無し | `RenderSceneBinder.cpp:424-473` |
| 各 feature(Mesh/Skinned/Light/Sky/Probe/Decal/Terrain/Ocean/EditorIcon/Shadow/RT/Picking) | 全て「常に描く」 | 同上 |
| Mock スキーマ | `SceneComponent.bVisible` を宣言(実体無し) | `ZenEditor.Reflection/Mock/MockSchemaProvider.cs:86` |
| 設計上の需要 | Cutscene の VisibilityTrack が「エンティティの active」を前提 | `CutsceneModel.md:72` |

## 1. 他エンジンから取る教訓(「特定コンポーネントだけ効かない」の真因)

このバグは 3 エンジン全てに歴史がある。共通の真因は **可視性の判定を消費者(各コンポーネント/描画パス)の側に分散させた**こと。

| エンジン | モデル | 起きたこと |
|---|---|---|
| UE | Actor.bHidden / SceneComponent.bVisible / bHiddenInGame / bHiddenEdTemporary / bHiddenEdLayer … を各 Proxy が **各自で合成**(`ShouldRender`) | 後から足された Component が一部のフラグを見落とす。「エディタでは消えるがゲームで出る」「影だけ残る」 |
| Unity | `GameObject.activeSelf` → `activeInHierarchy` は**エンジンが 1 箇所で導出**。エディタ目アイコン(SceneVisibility)は **永続データと分離した編集専用状態**で、描画側はカメラ単位の一括マスク | 分散判定が無いのでこの種のバグは少ない。反面 `Renderer.enabled` と `activeSelf` の二重概念 |
| Godot | `Node3D.visible` + `is_visible_in_tree()`(祖先との AND を **ツリーが導出**)+ `NOTIFICATION_VISIBILITY_CHANGED` | 導出は集約されているが、各ノード型が通知を**自分で処理**するため新ノード型で処理漏れが起きる |

**採用する原則(既存原則の射影。新原則は増やさない)**

1. **導出は 1 箇所** — 階層 AND は World が計算し、各コンポーネント/feature は「入力」を持たない。
2. **消費は 1 つの漏斗** — 描画への反映は `RenderSceneBinder::SyncEntity` の**入口 1 行**で「非表示=コンポーネントが無いのと同じ」に落とす。feature 側には可視性のコードを **1 行も置かない** → 後から増える feature も自動で正しい(漏れようがない)。
3. **編集専用状態と永続状態を分ける** — 目アイコン(一時的・保存しない・ゲームに影響しない)と、Details の Visible(永続・cook される・ゲームに影響する)は別物。混ぜると「保存したら消えていた」「PIE で出ない」を生む。
4. **可視性 ≠ 物理/スクリプト** — 非表示でも衝突・Tick は動く(3 エンジン共通の慣習。UE `SetActorHiddenInGame` も衝突を残す)。「無効化(active=false)」は別概念として**今回はやらない**(必要時に §7)。

## 2. 概念モデル

```
Entity
  ├ Visible        : bool  永続(レベル/Prefab に保存・cook 対象・C# から読み書き・Cutscene が書く)。既定 true
  └ EditorHidden   : bool  一時(EditorWorld のみ・保存/cook/Clone 対象外・PIE 世界へ複製しない)。既定 false
World が導出:
  VisibleInHierarchy(e) = Visible(e) && !EditorHidden(e) && VisibleInHierarchy(parent(e))   (ルートの親は true)
```

- **目アイコン = EditorHidden**(UE の一時非表示 / Unity の SceneVisibility と同じ扱い)。
- **Details パネルの「Visible in Game」チェック = Visible**(永続。ラベルは Outliner の目=一時非表示と区別するためゲーム可視だと明示する)。
- 目アイコンは **`!VisibleInHierarchy` を表示**(親が隠れていれば子も閉じ目・薄色)。クリックは自分の EditorHidden だけを反転(UE/Unity 同様)。
- コンポーネント単位の可視性(メッシュだけ隠してライトは残す)は**今回スコープ外**。将来やるなら `EntityComponent::_enabled` を足し、§4 の漏斗の 2 行目に `component.IsEnabled()` を足すだけで全型に効く(feature 側は依然無改造)。

### 2-1. 各消費者の挙動(設計として固定・コードで個別判定はしない)

| 消費者 | 非表示時 | 実現手段 |
|---|---|---|
| Mesh/Skinned/Light/Sky/Probe/Decal/Terrain/Ocean/EditorIcon | 描かれない。影・RT(BLAS/TLAS)・SSR 寄与・Meshlet visbuffer も消える | binder が proxy を **Release**(コンポーネント消滅と同経路) |
| ピッキング | 当たらない | 上と同じ(`_pickingEntities` は proxy と共に消える) |
| 選択アウトライン | 出ない(選択自体は保持) | 同上。再表示時に SyncEntity が `SetSelected` を再適用する(要確認: `_selectedCount` の整合) |
| ギズモ | 選択中なら**出す**(隠したまま動かせる) | 変更なし |
| 物理 | 影響なし | 変更なし(WorldPhysicsAttachment に**意図をコメントで明記**) |
| C# Tick/ZnTask | 影響なし | 変更なし |
| アニメ評価 | 影響なし(Skinned の pose は継続。描画だけ止まる) | 変更なし。最適化は将来 |
| Cutscene VisibilityTrack | `Visible` を書く | ComponentFieldAccess 同型の Entity フィールド書き込み |

「Release 方式」の利点: feature に「hidden フラグ」を持たせる方式(UE 型)と違い、**忘れる場所が存在しない**。欠点: 再表示時に proxy を作り直す(リソースは ResourceManager が保持しているので再ロードは走らない。Terrain/Ocean の GPU 生成物は作り直しコストがあるが、目アイコン操作の頻度では許容)。

## 3. ランタイム(C++)

### 3-1. Entity / World

- `Entity.h`: `uint8_t _flags` を追加(`friend World` 更新)。bit: `Visible`(既定 1)/`EditorHidden`(既定 0)/`VisibleInHierarchy`(キャッシュ、既定 1)。公開 getter は `IsVisible()` `IsEditorHidden()` `IsVisibleInHierarchy()` の 3 つ。**setter は Entity に置かない**(階層導出と変更通知が World の責務のため。SetParent と同じ規約)。
- `World.h`: `SetVisible(EntityId, bool)` / `SetEditorHidden(EntityId, bool)`。変更が無ければ no-op。変更時は **サブツリーを走査して `VisibleInHierarchy` を再計算**し、値が変わった entity だけ `AddChangedEntity`(既存の change list → `FlushChangedEntities` → `SyncEntity`)。`SetParent` の末尾でも子の `VisibleInHierarchy` を再計算(親が隠れている木への付け替え)。
- `CreateEntity`: 親の `VisibleInHierarchy` を継承。
- `WorldClone`: `Visible` は複製、`EditorHidden` は複製しない(PIE 世界は必ず「編集専用非表示」を持たない)。→ **PIE で目アイコンの影響が出ない**ことがテストで固定される。
- Prefab instantiate(`PrefabInstantiator`): `Visible` を反映。
- `WorldObserver` に通知は**追加しない**(change list で足りる。観測者を増やすと「購読し忘れ」が新たな漏れ源になる)。

### 3-2. RenderSceneBinder(漏斗)

`SyncEntity` の先頭:

```cpp
// 非表示(階層合成済み)は「描画コンポーネントを 1 つも持たない entity」と同一に扱う。
// feature 側に可視性判定は置かない(= 後から増える feature も自動で従う)。
if (!entity.IsVisibleInHierarchy()) { RemoveEntity(id); /* 子は下の再帰で同様に落ちる */ }
```

実際は `present` を空にして既存 diff 経路(Release)に流し、子への再帰はそのまま行う。`RemoveEntity` は冪等なので再表示時は通常の upsert で戻る。`RetryUnresolvedMeshes` 等の再同期経路も `SyncEntity` を通るので同様に従う。

### 3-3. シリアライズ / cook

- ランタイム側レベル読み込み(cooked level → World)がある箇所に `Visible` を追加。`EditorHidden` は wire に出さない。
- ZPRB/ZTFS の**フィールド追加は既定値付きで後方互換**(Visible 省略=true)。

### 3-4. C# スクリプティング(ZenManaged)

- `Entity.Visible { get; set; }` と `Entity.IsVisibleInHierarchy { get; }` を interop に追加(setter は `World::SetVisible`)。`EditorHidden` は公開しない。

## 4. IPC(EditorLink)

- `SceneSetVisibilityMsg { entityId, visible:uint8, editorHidden:uint8 }` を 1 つ追加(2 ビットを 1 op にして順序問題を無くす)。`SceneSyncWorldApplier::SetVisibility` → `World::SetVisible/SetEditorHidden`。
- `SceneSpawnMsg` にも `visible` を追加(初期状態。既定 1)。ロード時に非表示 entity が 1 フレーム描かれるのを防ぐ。

## 5. エディタ(C#)

### 5-1. モデル・永続・Undo

- `ZenEditor.Core/Assets/Entity.cs`: `bool Visible = true`(永続)。
- `EntityAssetPersistence.EntityRecord`: `[ZnProperty] bool Visible = true`。Capture/Hydrate に 1 行ずつ。旧ファイルは省略=true。
- `SceneChanges.cs`: `SetEntityVisible : ISceneChange`(RenameEntity 同型。Kind は新設 `VisibilityChanged`)。`SceneSyncService` の Msg 変換と `RuntimeSceneSyncBridge` の送信を追加。
- Prefab: `Visible` は通常フィールドとして差分保存に乗る(DerivedFrom の疎な差分の 1 項目)。
- **EditorHidden は EntityDocument に入れない**(Undo 履歴を汚さない・Dirty にしない)。`ISceneVisibilityService`(Core 契約、App 実装)に `HashSet<EntityId>` を **レベル(document)単位**で持つ。レベル閉じで破棄。IPC は同じ `SceneSetVisibilityMsg` を送る。将来 Unity 同様に Saved/ へ保存するなら service 内で閉じる。
- Details パネル: Entity ヘッダ部に「Visible in Game」チェック(永続)。Mock スキーマの `bVisible` は撤去。

### 5-2. Outliner

- `EntityTreeItemViewModel` に `IsHiddenInEditor`(自分の EditorHidden)と `IsVisibleInHierarchy`(表示用の合成値。`Visible`・親の状態を含む)を追加。合成は **C# 側でも同じ式**で計算(表示専用。真実はランタイムだが、ランタイム未接続でも UI は動く)。
- `OutlinerVisibilityCell`: `IsChecked="{Binding IsVisibleInHierarchy}"`+`Command`。**セルは状態を持たない**(再利用バグの根治)。親起因で隠れている行は薄色表示+クリックで自分の EditorHidden を反転。
- 操作: 目クリック / `H`=選択を隠す / `Ctrl+H`(または `Shift+H`)=全て再表示 / 右クリック「Isolate(これ以外を隠す)」。Keymap はデータ駆動の既存経路。
- `Visible=false`(永続)の行は目アイコンとは別の表現(例: 名前を斜体/淡色)にして「一時非表示」と区別できるようにする。

## 6. テスト

- EngineTests `EntityVisibilityTest`: (a) 親を隠すと子孫の `VisibleInHierarchy` が false・change list に積まれる (b) 隠れた親へ SetParent した子が false (c) 再表示で戻る (d) `CloneWorld` が EditorHidden を落とし Visible を保つ (e) 変化無し呼び出しは change list に積まない。
- RenderIntegration テスト(既存 binder テストがあればそこへ): 非表示 entity の StaticMesh/Light/Decal/Probe が binder の `_components` から消え、再表示で戻る。**feature 列挙をテーブル化**し、Components/ 配下に新型を足したら表に追加する運用(漏斗方式なら追加しなくても通るが、契約として明文化)。
- Editor テスト: EntityRecord 往復(Visible 省略=true)、SetEntityVisible の Undo/Redo、目トグルが document を Dirty にしないこと。
- 実機: `--devpreview` 相当でレベルを開き、目アイコン → viewport 消滅(影・反射も)、Play → 目アイコンの影響が無いこと、Visible=false → Play でも消えること。

## 7. スコープ外(将来)

- **Active(無効化)**: Tick/物理/スクリプトまで止める Unity `activeSelf` 相当。Cutscene の「active」が本当にこれを要求するなら別 flag として追加(可視性と混ぜない)。
- コンポーネント単位 enabled(§2)。
- 隠れた Skinned のアニメ評価スキップ、Terrain/Ocean の Release 回避(hidden フラグ保持方式への切替)などの最適化。
- 目アイコン状態の Saved/ 永続化(§9-1 で view 側へ移すときに一緒に扱う)。

**→ §9 に、表示状態と描画参加を層として分ける将来計画を起案(2026-09-10)。§7 の項目はそこへ吸収される。**

## 8. 実装順(各段で単体ビルド+テスト通過)

1. C++ Entity/World flags+導出+Clone+テスト(§3-1, §6a-e)
2. binder 漏斗+テスト(§3-2)
3. IPC msg+applier(§4)
4. C# モデル/永続/SceneChange/Bridge(§5-1)
5. Outliner セル・VM・キー操作(§5-2)
6. Details の Visible、Mock スキーマ撤去、C# interop(§3-4)
7. 物理側の意図コメント、実機確認、本ドキュメントを「実装済」に更新

## 9. 将来計画: 表示状態と描画参加の分離(2026-09-10 起案・未着手)

現状の問題は §7 の「最適化」ではなく **層の混同**にある。目アイコン(EditorHidden)は
「エディタセッション限りの作業状態」と定義しているのに、`RenderSceneBinder::SyncEntity` の漏斗で
binding ごと落ちるため、加速構造にも載らなくなる。つまり**作業者の都合が GI のベイク結果を変える**。
他エンジンはこれを分けており(UE のアウトライナの目はセッション限り。共有はレイヤ/データレイヤ側の
保存データ)、アクタ個別の目アイコンを共有データにしている例は無い。

### 9-1. 層の定義(混ぜない)

| 層 | 所有者 | 永続 | 影響範囲 |
|---|---|---|---|
| ツール表示(目/Isolate) | 編集セッション + view | ローカル(Saved/。レベルには書かない) | そのビューの提出のみ |
| 共有の編集時表示 | 描画グループ(§9-3) | レベル | エディタ表示のみ。cook で落とす |
| ゲーム可視(`Visible`) | コンポーネント/エンティティ | レベル + cook | 実行時の描画 |
| 描画参加 | コンポーネント種別ごとの設定 | レベル + cook | 影 / 間接光 / RT / 反射 |
| 導出結果 | RenderScene | しない | 各経路が読む唯一の値 |

**ロック運用(バイナリ + ロック)である以上、一時的な非表示をレベルへ書く選択肢は無い**
(隠すためにレベルのロックが要る運用は成立しない)。共有したい非表示はグループ単位に持たせ、
差分が出るのはグループ 1 個に留める。

### 9-2. 参加設定は「一語」にまとめない

`ContributeGI` のような 1 語は、GI 方式が増えた時点で意味が壊れる。最低限、次は別々に持つ。

- ベイクの入力として照明に寄与する。
- 実行時の間接光計算(RT/プローブ更新)から見える。
- ベイクされた照明を受け取る。

保存形式は bool/enum で足り、**DXR の 8bit インスタンスマスクは最後の変換で生成する**
(ハードウェアのビット幅を保存形式やエンジンの概念に持ち込まない)。現状 `RayTracingScene` は
全インスタンス 0xFF で埋めているので、写す先は既にある。

さらに「参加するか」と「**何を使って参加するか**」を分ける。カメラは詳細メッシュ、影は簡略形状、
GI は代理形状、RT は加速構造。評価順は 参加意図の解決 → 用途に合う表現の選択 → GPU データ生成。
Zen は既に実質そうなっている(地形/海は `vertexBufferOverrideSrv` で TLAS から除外)が、
実装都合の除外条件であって概念になっていない。`RayTracingScene::IsTraceableInstance` がその芽。

### 9-3. 描画グループ(RenderGroup)

レベルに保存される名前付きの入れ物。中身はエンティティ参照の一覧と参加設定。位置も形も持たない。

- **トランスフォームの親子で伝播させない**。親を付け替えただけで照明への参加が変わるのを避ける。
- アウトライナのフォルダ(並べ方)とも別概念。UI は 1 本で足りる(グループへ設定を付けられればよい)。
- 重なりの規則は**禁止が勝つ**。グループが禁止したらメンバー側では戻せない。複数所属も同じ。
- cook ではエディタ表示を落とし、影/GI の参加は各インスタンスの導出値へ畳み込む
  (実行時までグループの参照関係を持ち歩かない)。

### 9-4. ベイク入力の固定(GI 側の宿題)

現状 `gi.bakevolume` は範囲だけ開始時に確定し、太陽・空・アセットは毎フレーム生きた状態から読む。
数千フレームかかるベイクの途中で編集すると、前半と後半で入力が違う成果物が無言で出来る。
オフラインのベイクは **入力(transform/材質/ライト/環境/参加設定/参照アセットの版)を固定したジョブ**にする。

ただし**カメラ追従の連続更新へ寄せる道**([[gi-probe-volume-scene-owned]] の代表ビュー @TODO)とは
契約が別物。固定入力のジョブと継続更新の購読を、同じ抽出コードの上に**並列の使い方**として置く。
一方に他方を押し込まない。

### 9-5. 実装順

1. **目アイコンをビューのフィルタへ**(不具合修正)。`SyncEntity` の漏斗から EditorHidden を外し、
   RenderScene には残したまま、view の提出側で主視点とピッキングだけ落とす。影/GI/ベイクは維持。
   持ち主が Entity から編集セッション/view へ移るので、Isolate はペインごとに持てるようになる。
2. **参加設定の 3 分割**(§9-2 前半)+ インスタンスマスクへの写像。
3. **用途ごとの表現選択**(§9-2 後半)を概念として明示。
4. **描画グループ**(§9-3)。共有したい編集時表示はここへ。
5. **ベイクのジョブ化**(§9-4)。
6. 説明用の検査画面(なぜ出ないのかを導出結果から表示。判定を再実装しない)。

### 9-6. 最初から固定する検査

- 編集表示(目/Isolate)を変えても TLAS のインスタンス数とベイク範囲が変わらない。
- 用途ごとの参加設定が、各描画経路(ラスタ/GPU 駆動/RT)で守られる。
- 1 回の評価に異なる入力の版が混ざらない。
