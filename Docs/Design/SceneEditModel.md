# シーン編集モデル — 文書を唯一の真実にする

作成: 2026-10-04。状態: **段階 1・段階 2 とも実装済み**(§6)。

レベル / Prefab のエンティティとコンポーネントを編集する経路の約束。GUI(詳細パネル・ギズモ・ブラシ)も外からの操作(Operations)も
**同じモデル層を同じ入口で**書き、表示・ランタイム同期・Prefab の上書き記録はモデル層の変更通知を購読するだけにする。

## 1. 原則

- **モデル = `EntityDocument`**(組み直した `EntityAsset` + 索引 + 編集入口)。レベルも Prefab も同じ。
- **編集入口は `EntityDocument.ApplyLocalChange(s)` の 1 つ**。Undo 1 段・dirty・`Changed` 通知はここがまとめて行う。
  値だけの変更は `SetComponentValuesChange`(コンポーネントの値を丸ごと置き換える。旧値・新値は deep clone で持つ)。
- **購読側は `EntityDocument.Changed` / `ISceneService.Edited` だけを見る**。「誰が書いたか」で経路を分けない。
  - 表示(詳細パネル・アウトライナー)・ランタイム同期(`SceneSyncService`)・Prefab の上書き記録(`PrefabLevelExtension`)・
    地形の派生物(`TerrainSplineSyncContribution` / `TerrainPatchSyncContribution`)。
- 書いた側が「表示を更新して」「ランタイムへ送って」を呼ぶ規約は作らない(呼び忘れが構造的に起きる)。

## 2. 段階 1 以前の状態(なぜ分岐が要ったか)

詳細パネルの値編集だけが入口を迂回していた。`PropertyHandle` がコンポーネントの `StructValue` を直接書き、Undo は
`PropertyEditSession` の memento、dirty はパネルが `MarkDirty`、Prefab の上書き記録と地形の再計算は `EntityDocument.ValuesEdited`、
ランタイムへの再送は `DetailPanelViewModel.EntityValuesChanged` → `ScenePropertyDirtyContribution` と、**通知が 3 系統に割れていた**。
外から値を書く経路は、この後始末を全部知っている必要があった。

## 3. 段階 1: 詳細パネルの値編集を入口へ寄せる

### 3.1 対象とスロット

- コンポーネントの編集対象は `ComponentPropertyTarget`(`ZenEditor.Core.Assets`)= 文書・エンティティ id・コンポーネントを持つ。
  `DetailPanelViewModel` は、エンティティが表示中の文書に属するときにこれを使う(属さない = 従来の `DocumentTarget`)。
- そのスロットは**持ち主付き**(`IOwnedValueSlot`。持ち主 = `IValueSlotOwner` = 文書)。構造体の子・配列の要素へ降りても同じ持ち主と
  コンポーネントを引き継ぐ。

### 3.2 確定

- `PropertyEditSession` は、スロットが全部同じ持ち主を持つとき、記録を自分で持たずに**持ち主へ確定を委ねる**。
- 持ち主(文書)の確定: 対象コンポーネントの値を写す → スロットへ書く(write-through。子・要素のパス処理はスロットのまま)→ 書いた後の値を
  写す → 書く前へ戻す → 変わったコンポーネントごとの `SetComponentValuesChange` を `ApplyLocalChanges` で 1 バッチ適用。
  複数選択(N エンティティ)の 1 回の編集 = 1 Undo。
- スクラブ等のライブ編集は、従来どおり履歴のトランザクション(合併あり)で 1 操作にまとめる。使う履歴は**文書の履歴**。
  取り消し(Esc)はトランザクションの Rollback = 文書の変更の Invert。
- 確定 1 回 = 文書の記録 1 つ(入れ子のスコープを開かない)。値だけの記録どうし(同じ観測者・同じコンポーネントの並びで、前の新値 = 後の旧値)は
  合併して「最初の旧値 → 最後の新値」の 1 つになる = スクラブ 1 回の Undo / Redo で `Changed` もハンドルの通知も 1 回。
  A → B → A と戻した記録は空として消える。
- 持ち主の無いスロット(アセット・設定・ScriptData の詳細パネル)は従来どおり `PropertyEditSession` が記録する。

### 3.3 廃止するもの

`EntityDocument.ValuesEdited` / `NotifyValuesEdited`、`DetailPanelViewModel.EntityValuesChanged`、`ScenePropertyDirtyContribution`、
詳細パネルが値編集のたびに呼んでいた `MarkDirty`。購読していた側は `Changed` / `Edited` で足りる。

### 3.4 表示の追従

- Undo / Redo は文書の変更として届く。詳細パネルは「値だけの変更(`SetComponentValuesChange` だけのバッチ)」なら `RefreshValues`
  (各ハンドルへ `ExternalChanged`)、構造の変更なら作り直す(`DetailPanelRefreshContribution`)。
- `RefreshValues` は、単一選択の配列行の要素行数が実際の要素数と食い違っていたら作り直す(要素の追加・削除の Undo)。
- 編集子は値の変化を `ExternalChanged` で受ける(モデル駆動)。`Changed` は「このハンドルからのユーザー編集」の合図で、ホストへの
  ライブ通知(`ValueChanged`)に使う。
- Prefab エディタの窓も同じ規則: 値だけの変更でツリーを作り直さない(作り直すと選択ノードが差し替わり、編集中の詳細パネルが破棄される)。

### 3.5 Prefab の上書き表示

`PrefabDetailBinding` は対象が `ComponentPropertyTarget` なら、そのコンポーネントの派生マーカからテンプレート値を引く
(以前は `DocumentTarget` の `StructValue` の参照からコンポーネントを逆引きしていた)。

## 4. 段階 2: 外からの操作(`level.set`)

- op は Target = Headless の 1 本・ハンドラ 1 本(Operations.md §3.1)。ハンドラは `EntityDocument` に `SetComponentValuesChange` を当てるだけ。
- 文書は**常にエディタコアが開いているもの**(`LevelEditing`、2026-10-25、Operations.md §6f.3): 対象のレベルが `ISceneService.ActiveDocument` でなければ
  `OpenSceneAsync` で開いてから(エディタでは表示中のレベルを切り替える = UE / Unity の LoadLevel と同じ。開いているレベルに未保存の変更があれば拒否)
  当てる。zen.exe もエディタも同じ経路(GUI と同じ Undo・dirty・拡張・ランタイム同期)。ファイルから組んだ別の文書(旧 `LevelEditFiles` /
  `ILevelEditHost` の 2 実装)は廃止。`--no-save` は「開いている文書に未保存の変更が残る」= GUI で編集して保存しないのと同じ。
- 値の検査は `PropertyValuePatch`(書いたフィールドだけを型・名前・範囲を見て当てる。構造体は中へ再帰)。
  詳細パネルが編集させないもの(ReadOnly・EditConst)は書かせない。整数は long のまま読み(2^53 を超えても丸めない)、float に入らない値は弾く。
  JSON のキーの重複は引数エラー。
  整数はスキーマの幅(`ZnTypeRef.IntegerType`。Int8〜UInt32)に入らない値を弾く(ランタイムは long の下位バイトを幅ぶん写すだけ =
  UInt8 に 300 は黙って 44 になる)。詳細パネルの整数欄も同じ幅を hard の範囲にする(幅だけではスライダにしない)。
  Int64 / UInt64 は long 全域(UInt64 は long のビットパターンで持つ)。
- エディタで開いているレベルへの op は、ユーザーの操作の途中(ストロークの占有・文書の履歴にスコープ/トランザクションが開いている
  = ギズモや詳細パネルのドラッグ)なら拒否する。受けると op の変更がその操作の Undo 単位に入り、取り消し(Esc)で一緒に消える。

### 3.6 ハンドルの観測者への通知

持ち主で確定した編集では、`PropertyEditSession` がハンドルの観測者への通知を持ち主の確定へ渡し(`IValueSlotOwner.Commit` の `notify`)、
文書はそれを同じ記録(`SceneUndoChange`)に添える。観測者(行の変更マーク・ホストへのライブ通知・編集子)への通知を履歴の通知に載せるため:
観測者の例外は履歴が預かり(操作元へ投げない)、Undo / Redo / 取り消しでも観測者へ届く(記録を自分で持っていたときと同じ見え方)。
通知を別の記録(以前の `EditNotice`)にすると、文書の記録と交互に並んでライブ編集の合併が効かなかった(2026-10-04 のレビューで修正)。

## 5. 段階 3: 構造編集(作成・削除・付け替え・コンポーネントの追加/取り除き)

- **共通の入口** = `EntityEdits`(`ZenEditor.Core/Assets/EntityEdits.cs`。旧 `EntityComponentAdder` を改名・拡張)。検証と変更列の組み立て(計画)と、
  計画を 1 回で当てる `EntityEdits.Apply`(`ApplyLocalChanges` の 1 回 = Undo 1 段・dirty・Changed・ランタイム同期)。削除の入口は従来どおり
  `EntityDocument.DeleteChangesFor`(拡張が削除の意味を決める = Prefab の配置ルートなら配置ごと)。
  - 作成 `PlanCreate`: 既定コンポーネント(Transform)/指定順の追加・各々の requires を先に解決・DisallowMultiple の拒否・id 採番・index の範囲検査
    (`0..子の数`、既定 = 末尾)。足せる型 = `EntityFactory.IsCreatableComponent`(作れる・`EntityComponent` の派生・基底そのものでない)。
  - 付け替え `PlanReparent` / `ReparentProblem`: 自分や子孫の下へは入れない(以前のアウトライナーの可否は「文書があるか」だけだった)。index は
    「自分を外した後の並び」で範囲外は拒否、親も位置も変わらなければ空の計画(Undo・dirty を増やさない)。アウトライナーのドラッグ
    (`MoveToFolder`)も同じ判定を通る。
  - 適用 `Apply(document, changes, label, selection?)`: 選択を渡すと、消える個体(削除とその子孫)を**同じ Undo の単位の中で適用より先に**選択から外す
    (選択は履歴に積まれるので、後で外すと Ctrl+Z 1 回で選択だけが戻る)。アウトライナーの削除と外からの操作が通る。
  - コンポーネント `PlanAddComponent`(依存 → 主の順を 1 回で適用。以前の Add Component は依存と主が別々に積まれて Undo 2 段だった)・
    `PlanRemoveComponent`・`CanAddComponent`・`HasComponentOfType`。
- **GUI も同じ入口**: エンティティ作成メニュー(`EntityContribution`)・Prefab エディタの Add Entity / コンポーネント削除・詳細パネルの追加/削除・
  アウトライナーの付け替え(可否と実行)。以前は作成の組み立てがレベルと Prefab エディタで別々に書かれ、Prefab 側は requires を解決していなかった。
  - 文書ごとの追加の制約は呼び手が持つ: Prefab エディタはネスト Prefab の中のコンポーネントを消せない(その Prefab を開いて編集。
    `PrefabEditorViewModel.CanRemoveComponent`)。詳細パネルはホストが差し込む `DetailPanelViewModel.CanRemoveComponent` を削除ボタンの表示と
    コマンドの実行の両方で見る(片方だけだと別の入口から迂回できる)。レベルでは Prefab の個体由来のコンポーネントを消すと
    「取り除いた上書き」(`RemovedComponents`)として記録される(拡張が変更を観測する)。
- **外からの操作**: `level.entity.create` / `level.entity.delete` / `level.entity.reparent` / `level.component.add` / `level.component.remove`
  (契約 `LevelStructureOperations.cs`・ハンドラ `LevelStructureHandlers.cs`)。`level.set` と同じく Target = Headless・ハンドラ 1 本・入口は
  `LevelEditing`。応答は 5 本とも `LevelStructureResponse`(対象・足した/消したコンポーネント `Type#id`・増えた/消えたエンティティ・change)。
  コンポーネントを作る 2 本(create / component add)はスキーマ(`EntityFactory`)が要り、無ければはっきり失敗する。
  - **一覧** `level.entity.list`(契約 `LevelQueryOperations.cs`・ハンドラ `LevelEntityListHandler`): id・名前・親・経路・コンポーネント `Type#id`
    (`--components` で値 = `level.set` と同じ JSON)。`--entity`(部分木)/`--depth`/`--name`(部分一致)/`--type`(派生型も拾う)で絞る。
    読み取り専用の入口 `LevelEditing.ReadAsync`(開いている文書 = 未保存の編集・派生個体を含む。開いていなければ開く。読むだけなので操作の
    途中でも拒否しない)。`prefabInstancesHidden` は常に false(文書は拡張ごと開くので派生個体が隠れることは無くなった。欄は互換のため残す)。
  - 適用は `LevelEdit.Apply`(= `EntityEdits.Apply` に選択サービスを渡す。消える個体は同じ Undo の中で選択から外す)。`level.set` も同じ。
  - 旧「ファイルから組んだ文書では削除・付け替え・index 指定の作成を拒否」は不要になった(文書は常に拡張 = Prefab の配置を載せて開く。
    登録されていない拡張のブロブは触らずに書き戻す = 保持されるが、その拡張が親 id・兄弟の位置を持つなら整合は保てない。前提は「必要な拡張が登録済み」)。
  - 開いているレベルを切り替えるとき、`LevelEditing` は読み込みの**前と後(差し替えの直前)**に今の文書の未保存の変更・操作の途中を検査する
    (`ISceneService.PrepareSceneAsync` → 検査 → `ActivateScene`。読み込みを待つ間に GUI が編集しうるため)。後の検査で拒否したら組んだ文書を
    `EntityDocument.Discard()` で捨てる(文書は構築時に `FindForUndo` の表へ登録され、拡張が強参照する。捨てないと今のレベルの参照ピッカーが
    拒否した文書の候補を出す)。
  - 同じレベルを並行して開く(読む op は直列化されない。GUI と op も並行しうる)と、後の `PrepareSceneAsync` は読み込みの後に対象が既に
    アクティブなら文書を組み直さず `ActiveDocument` を返す(アセットはキャッシュで共有。組み直すと開いている文書の派生個体を剥がして作り直し、
    索引と木が食い違う)。`LevelEditing` はそれを有効化せずそのまま使う。
  - 保存(`IAssetManager.SaveAsync`)はヘッダの編集用メタをセッションから、無ければ今のファイルから引き継ぐ(文書のセッションはメタを持たない。
    旧経路は開いたときのヘッダから引き継いでいた)。
  - Undo の要らない headless は、文書に使い捨ての `UndoRedoHistory` を渡している(1 プロセス 1 操作で捨てるので記録の量は問題にならない)。
    Null 実装を作らないのは、文書の編集入口が履歴の `Execute`/`BeginScope` を通して変更を当て・通知しているので、それを「当てるが記録しない」と
    再実装する意味が薄いため。**失敗時の自動の巻き戻しは無い**(`BeginScope` は例外で抜けても記録済みを確定し、適用の失敗は履歴を faulted にして
    投げ直す)。headless では失敗した操作は確定(保存)に進まないので、ファイルは変わらない。

## 6. 未確認・既知の制約

- ライブ編集中は更新のたびに `Changed` が飛ぶ(購読側の負荷はギズモの Live = 30Hz の `ApplyRemoteChange` と同じ水準)。GUI での体感は未確認。
- 開いているレベルへの `level.set`(保存あり)は、ユーザーの無関係な未保存の編集もまとめて保存する(開いていないレベルの置き換えは
  未保存の変更があれば拒否する。非対称は設計判断として残している)。
- Transient(保存しない)のフィールドも書ける(応答は saved)。
- 文書に属さないエンティティ(選択が古い等)の表示は従来の `DocumentTarget` のまま(編集しても文書には反映されない = 従来と同じ)。
- `level.set` がファイルから組む文書(zen.exe・エディタで開いていないレベル)には拡張を載せない = Prefab のインスタンス(派生個体)は現れず
  書けない。拡張のブロブは触らずに保存し直す。派生個体を書くのはレベルを開いているときだけ。
- id を引く読み取り口は `level.entity.list`(下記 §5)。ファイルから読む一覧には Prefab の配置の派生個体が載らない(応答の `prefabInstancesHidden`)。
- 構造編集の計画はコンポーネント id を計画の段階で採番する = dry-run・失敗でも採番は進む(番号が飛ぶだけ。文書の内容は変わらない)。
- 外からの操作で作ったエンティティは選択しない(GUI の作成メニューは作成後に選択するが、操作は利用者の選択を動かさない)。
- headless の削除・付け替え・index 指定の作成は、拡張のデータがあるレベルでは使えない(上記)。実際の Prefab を含む保存・再読み込みの往復テストは未(拒否の判定だけをテストしている)。
- コンポーネントの取り除きは、それを requires している他のコンポーネントの有無を見ない(GUI と同じ。ランタイム World 側の扱いに任せる)。

## 7. 実装状況(2026-10-04)

- 段階 1: `IValueSlotOwner` / `IOwnedValueSlot`(`ZenEditor.Reflection/IValueSlot.cs`)・`PropertyEditSession` の持ち主への委譲(通知は持ち主の記録に添える)・
  `ComponentPropertyTarget` / `EntityDocumentValueOwner`(`ZenEditor.Core/Assets/ComponentPropertyTarget.cs`)・`EntityDocument.ValueOwner`・
  `DetailPanelViewModel`(対象の選び分け・後始末の削除・`RefreshValues` の配列の行数検査)・`PrefabDetailBinding`・Prefab エディタの値だけの変更の扱い。
  削除: `ValuesEdited` / `NotifyValuesEdited` / `EntityValuesChanged` / `ScenePropertyDirtyContribution`、地形 2 つと Prefab の `ValuesEdited` 購読。
- 段階 2: `level.set`(契約 `LevelEditOperations.cs`・ハンドラ `LevelSetHandler`・入口 `LevelEditing`。2026-10-25 までは `ILevelEditHost` の 2 実装)・
  `PropertyValuePatch`。
- テスト: `DetailPropertyNotificationTests`(書き直し 8 本)・`LevelSetOperationTests`(10 本)・`PrefabOverrideRecordTests` / `PrefabEditorNestedTests`
  を新経路へ。`ZenEditor.Tests` 全 1816 本が通る(レビュー修正後)。`DetailPanelTests` と `DetailPropertyNotificationTests` は Avalonia の静的なプロパティ登録表を
  触る(配列の要素行が `MenuItem` を作る)ので `[Collection("AvaloniaStatics")]`。
- 実機: エディタで `PL_SponzaCompare` を開いた状態で `zen level set … 403 TransformComponent '{"_rotation":{…}}'` → `host: editor`・
  `openInEditor: true`・保存、ランタイムの太陽がその場で変わる(警告 0)。エディタを止めて同じ op の `--dry-run` → `host: headless` で `no change`
  (保存が入っている)、綴りの誤りは終了コード 2。詳細パネルの GUI 操作(スクラブ・Undo)の実機確認は未。
- 段階 3(2026-10-05): `EntityEdits` と GUI の寄せ先・`level.entity.*` / `level.component.*` 5 本。テスト: `EntityEditsTests`(8 本追加。Undo 1 段・
  作成の組み立て・付け替えの循環拒否・index の範囲と動かない付け替え・抽象/非コンポーネントの拒否・削除で選択を同じ 1 段で外す・取り除き)・
  `LevelStructureOperationTests`(8 本: ファイルの往復・id 衝突なし・dry-run・誤りは引数エラー・その場への付け替えは変更なし・拡張のあるファイルの
  削除拒否・スキーマ無し・開いている文書で Undo 1 段)・`OutlinerFolderTests`(ドラッグで子孫の下へ入れない)・`PrefabEditorNestedTests`
  (詳細パネルからネストのコンポーネントを消せない)。ガード 3 つ(削除拒否・ドラッグの判定・詳細パネルの判定)を外すと該当テストが落ちることを確認。
  Codex の設計レビュー 1 巡目の指摘 6 件を反映。
