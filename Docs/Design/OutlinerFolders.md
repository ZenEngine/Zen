# アウトライナーのフォルダ

状態: v2 実装済み(2026-09-30。エンティティの下のフォルダ・削除 = 中身ごと)。v1(2026-09-26)はルート直下のフォルダだけ・削除 = 解散だった。
エディタのテスト(`OutlinerFolderTests` / `SceneObjectRefTests.PlacementContents_Folders_*`)は通過済み。実機での目視確認はまだ。

## 0. v2 で変えたこと(ユーザー指摘 2026-09-30)

- 「Prefab 配置(UE の Level Instance に当たるもの)の下にフォルダを作れない」→ **フォルダの持ち主を「レベル」または「任意の
  エンティティ」にする**。エンティティのフォルダは、そのエンティティの子を整理する。
- 「フォルダを削除しても中身が消えない」→ **Delete は中身ごと消す**(UE と同じ手触り)。中身を 1 つ上へ出す従来の動作は
  別コマンド「フォルダを解除(Dissolve)」として残す。
- Zen には Level Instance(レベルを部品として置く機能)が無い。配置の単位は Prefab なので、Prefab 配置のルートの下で
  フォルダが使えれば同じことができる。

## 1. 方針

フォルダは**エディタ専用の整理**であり、それ以外の役割は持たない。

- **状態を持たない。** フォルダにはロック・非表示・読み込み状態・レイヤーといったフラグを付けない。
  UE では Level・Data Layer・フォルダ・ファイル単位のチェックアウトがそれぞれロックや非表示を**継承**させるため、
  「なぜ触れないのか/見えないのか」の出どころが分からなくなる。Zen ではこれを避け、状態は常にエンティティの行に置く。
- **目アイコンは一括操作であって、フォルダの状態ではない。** フォルダの目アイコンを押すと、中身のエンティティの
  一時非表示(`IEntityVisibilityService`)をまとめて切り替える。フォルダ側の表示は中身の集計にすぎない。
- **transform の親子とは無関係。** フォルダはエンティティの親にならない。エンティティのフォルダに入った子の transform の親は、
  フォルダの持ち主のエンティティのまま(フォルダは表示上の仕切り)。
- **ランタイムにも cook にも送らない。** `SceneChangeKind.FolderChanged` は SceneSync で無視される。
- **削除は中身ごと。** フォルダを消すと、中のエンティティ(サブフォルダの中も・その子孫も)を消す。1 操作 = 1 Undo。
  中身を残してフォルダだけを外したいときは「フォルダを解除」。

## 2. モデル

フォルダは **(持ち主, パス)** で決まる。持ち主 = レベル(`EntityId.None`)または エンティティ。

| 何 | どこ | 保存 |
|---|---|---|
| エンティティの所属 | `Entity.FolderPath` = **親(持ち主)の中の**フォルダ。ルートならレベルのフォルダ | `EntityRecord.FolderPath` |
| レベルの空フォルダ | `EntityAsset.Folders` | `[ZnProperty]` |
| エンティティの空フォルダ | `Entity.ChildFolders`(新設) | `EntityRecord.ChildFolders`(新設) |
| Prefab 配置ルートの所属 | 派生ルートの `FolderPath` | `PrefabInstanceRecord.FolderPath`(従来どおり) |
| Prefab の中身(派生個体)の所属・空フォルダ | 派生個体の `FolderPath` / `ChildFolders` | `PrefabInstanceRecord.EntityFolders`(新設): テンプレートと違う**項目**だけ `{ 宛先パス, HasFolderPath, FolderPath, HasChildFolders, ChildFolders }`。`ChildFolders` は集合ごとの置き換え |
| インスタンス側で追加した個体 | `FolderPath` / `ChildFolders` | 追加個体の `EntityRecord`(`PrefabLevelExtension.CaptureEntity` が写し、`PrefabMerger.HydrateAdded` が戻す) |

- 持ち主のフォルダ一覧 = 空フォルダ ∪ 直下の子の `FolderPath`、それぞれの全祖先(`EntityFolders.All(document, owner)`)。
- パスの比較は ordinal。表示順は名前順(大文字小文字を区別しない)。
- Prefab のテンプレート自身の子にフォルダがあれば、実体化で派生個体へ写る(`PrefabMerger.Hydrate` が `FolderPath` / `ChildFolders`
  を戻す。同時に `Visible` も戻すようにした = 以前はテンプレートで隠した個体がインスタンスでは見えていた)。配置ルートの所属は
  テンプレートのルートの所属ではなく配置の記録(`PrefabInstanceRecord.FolderPath`)。
- インスタンス側で変えた項目だけが `EntityFolders` に乗る(項目ごと = 変えていない項目にはテンプレートの更新が届く)。
  テンプレートの更新の伝播(`DiffAgainstLive`)はフォルダの差分も当てる(`SetEntityFolder` / 持ち主つき `Add/RemoveEntityFolder`)。
  宛先がテンプレートから消えた記録は、値の上書きと同じく保存で持ち越す。
- 複製・コピー&ペースト(`EntityCloner` / Prefab の `CopyInto`)もフォルダ(`FolderPath` / `ChildFolders`)を写す。
- **親が変わると所属は外れる**: `ReparentEntity` は `FolderPath` を空にする(古い持ち主のパスを新しい持ち主へ持ち込まない)。
  Undo で戻る。フォルダへ入れる操作は親の付け替えの後に `SetEntityFolder` を積む。

## 3. 変更(Undo 可)

基本の変更: `SetEntityFolder`(任意のエンティティ)/ `AddEntityFolder(owner, path)` / `RemoveEntityFolder(owner, path)`。
owner = `EntityId.None` なら `EntityAsset.Folders`、それ以外は `Entity.ChildFolders`。

| 操作 | 内容 |
|---|---|
| `CreateFolder(owner, path, moveIn)` | フォルダを作り、`moveIn`(その持ち主の直下の子だけ有効)を中へ移す |
| `MoveFolder(owner, old, new)` | 改名/同じ持ち主の中での移動。配下のフォルダとエンティティも付け替える。既存フォルダへは合流 |
| `DeleteFolders(folders, alsoEntities)` | **中身ごと削除**。中のエンティティ(サブフォルダ含む)を `EntityDocument.DeleteChangesFor` で消し(Prefab 配置は配置ごと)、フォルダを外す(外す変更を先に並べる)。選択の解除も同じ Undo |
| `DissolveFolders(folders)` | 解除(v1 の削除)。フォルダだけを外し、中身を 1 つ上へ出す。深い順 |
| `MoveToFolder(entities, owner, folder, index)` | 持ち主が違えば親を付け替えてから(付け替えの可否は `CanReparent`)フォルダへ入れる。親を付け替えた個体は元と同じパスでも入れ直す |

## 4. アウトライナー

- 行: 持ち主の下 = フォルダ(名前順)→ そのフォルダに入っていない子(並び順)。レベル行もエンティティ行も同じ組み立て。
  フォルダのノードは (持ち主, パス) をキーに据え置く(改名で展開状態と選択を保つ)。
- 新規作成(右クリック「New Folder」/ 検索欄の横のボタン)の置き場所:
  1. フォルダを選んでいれば、その中(同じ持ち主)
  2. エンティティを選んでいて、**全部が同じ親**の子なら、その親の中(共通のフォルダの中)に作り、選んだものを入れる
  3. それ以外(親の違うものが混ざる / 何も選んでいない)はレベルのルート(選んだもののうちルートのものを入れる)
  - **エンティティの中に空のフォルダを作る**のは「New Folder Inside」(エンティティ行 1 つを選んでいるとき)
- D&D: エンティティ/フォルダをフォルダ行へ落とすと中へ入る(持ち主が違うフォルダへは、エンティティは親の付け替えを伴う。
  フォルダは同じ持ち主の中だけ動かせる)。持ち主をまたいでフォルダを落とすのは不可(持ち主を変えるとフォルダの中身の親子が
  変わる = 意図しない大きな変更)。エンティティ行の中へ落とすとそのエンティティの子(フォルダ無し)。親の付け替え・並び・
  フォルダの付け替えは 1 ドロップ = 1 Undo。
- コンテンツブラウザからフォルダ行へアセットを落とすと、フォルダの持ち主の下に生成してそのフォルダへ入れる(1 Undo)。
- Delete: フォルダは中身ごと削除、エンティティは削除。混在していれば 1 Undo。
- 右クリック「Dissolve Folder」: フォルダを解除(中身は 1 つ上へ)。
- 検索・H / Isolate / 目アイコン: v1 と同じ(対象はフォルダの中身のエンティティ)。

## 5. 未対応

- 選択中のフォルダの中に新規エンティティを作る(現状は持ち主の直下に作られる)。
- フォルダ操作の Operations/CLI 入口。
- 持ち主をまたぐフォルダの移動(4 の D&D の制限)。
