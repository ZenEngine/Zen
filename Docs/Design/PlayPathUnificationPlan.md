# PIE とスタンドアロンの Play 経路の統一(計画)

作成: 2026-10-27。状態: **段階 1〜3 実装済み(2026-10-27。未コミット)**。各段階の「結果」に、計画からの変更点と残りを書いた。
**2026-10-27 追記**: 段階 3 の「組み立ての関数列」(D4。`EntityAssembly` に `SpawnAssembledEntity` / `PrepareNativeComponent` /
`AssembleNativeComponent` を足した形)は、ユーザーの指示で**作る / 値の 2 つの入口**へ置き換えた(UE / Unity と同じ形。
`EntityCreationAndValues.md`。`EntityAssembly` は削除)。World の複製の値もタグ付きバイナリをやめて同じ形式へ寄せた。下の記述は経緯として残す。
関連: `EntityCreationAndValues.md`(作る / 値の 2 つの入口)・`GameFramework.md` §4(起動の契約)・`Collision.md` §3-8・`CollisionChannels.md`(#54)・
`AgentOperations.md` / `Engine/Skills/zen-operations/SKILL.md`(実機の確かめ方)。

## 0. 背景(なぜ今やるか)

2026-10-27、SpeedSter の PIE でコインとギミックに当たらない原因が **エディタ → ランタイムの部品の値の写し(`EntityAssembly.cpp`
`ApplyTaggedValue`)が String 欄を黙って捨てていた**ことと判明した(Issue #54 の根本原因。`_collisionPreset` が空になり全部 Ignore)。
cooked レベルは別の読み口(`LoadTagged`)で String を読むので、スタンドアロンだけ動いていた。「同じ事を 2 回書いた片方だけが直っていない」
典型で、経路が 2 本ある限り再発する。

UE はエディタとゲームが同じプロセスなので PIE はメモリ上の World を複製するだけでシリアライズが要らない。Zen はエディタが別プロセス
(C#)なので PIE でも必ず「送る」工程があり、そこで形式が分かれた(SceneSync が先、cooked レベルが後)。

## 1. 現状(3 つの経路)

| 観点 | PIE(エディタ接続) | スタンドアロン(`--level`) | cook(エディタ → cooked) |
|---|---|---|---|
| Entity の供給元 | SceneSync のメッセージ(Spawn / Attach / Ready …)| cooked レベル / Prefab(`PrefabInstantiator`) | エディタの文書 |
| native 部品の値の形式 | **ZTFS v2** 名前付きフィールド文書(C# `StructValueTaggedCodec.Encode`) | **タグ付きバイナリ**(C++ `TaggedSerialization`。fieldId) | **JSON**(`PrefabJsonWriter.ToNode`)→ cook host(C++)が `SaveTagged` |
| ランタイムの読み口 | `ApplyNamedFieldDocument` / `ApplyTaggedValue`(`EntityAssembly.cpp`。kind ごとの手書き) | `LoadTagged`(`FileSystem/TaggedSerialization.cpp`) | − |
| スクリプト部品の値 | ZTFS blob(managed が読む) | ZTFS blob(cook が hex で運ぶ。同じエンコーダ) | 同左 |
| 資産の到着 | `RegisterAssetPath`(Guid → cooked の場所)を後から登録し、解決した時点で cook(cook-on-resolve) | 起動時にレベル閉包を Hard ロードしてから実体化 | − |
| Play の待ち | シーンの受信完了(`PlaySessionSubsystem` が保留)→ GameSession の起動(Experience / Rules / 必須 Body)| 同期ロード済みなので待たない → GameSession の起動 | − |
| 物理の形状待ち | MeshCollider は pending(cooked が来るまで当たり無し)。`Collision.md` §3-8 の `IsReady` ゲートは**未実装** | 閉包ロード済みなので実質無し | − |
| 二世界の複製 | editor world → game world(`PopulatePlayWorld`)| 同じ | − |

供給元が違うのは必然。**値の形式・読み口・資産の到着・Play の待ち**が違うのは必然ではない。

## 2. 決定(既定案。実行者は根拠を確かめてから従う)

| # | 決定 | 理由 | 代案(採らない理由) |
|---|---|---|---|
| D1 | **native 部品の値の形式を ZTFS v2 に統一**し、ランタイムの読み口を `ApplyNamedFieldDocument` の 1 つにする。cook は native 部品も ZTFS blob(スクリプト部品と同じ hex)で運び、cook host の JSON → `SaveTagged` 変換を消す | C# は保存・同期・スクリプト部品で既に ZTFS を書いている(送る側は 1 つ)。ObjectRef / AssetRef の wire も ZTFS に既にある。第 3 の経路(JSON)が消える | 「タグ付きバイナリに統一」= C# に C++ `TaggedSerialization` 互換の書き手を新設する必要があり、fieldId(ハッシュ)の契約を C# が知ることになる |
| D2 | **PIE でも Hard 閉包を Play 前に揃える**。GameSession の起動段階(門を開く前)に「レベル閉包の cooked が Ready」を待つ(上限付き。超えたら理由を出して `Failed`)。物理の pending 0 はこの帰結として満たす | UE / Unity の保証「Hard 参照はロード済みで BeginPlay」に合わせる。床抜け・当たり無しの時間を消す | 「待たずに描画だけ遅らせる」= ゲームプレイの正しさが cook の速さに依存したまま |
| D3 | エディタはレベルを開いた時点で閉包を背景で cook する(Play 時は待つだけにする) | D2 の待ちを短くする。cook-on-resolve は編集中の差分だけに残す | − |
| D4 | SceneSync と `PrefabInstantiator` は `EntityAssembly` の同じ関数列(Spawn → 部品 upsert → 値の適用 → Ready)を呼ぶ | 読み口が 1 つでも組み立ての順序が 2 つあると再発する | − |
| D5 | PIE の「Play 中もエディタの差分を受ける」性質は供給元の違いとして残す(統一しない) | ライブ編集は PIE の価値 | − |

## 3. 段階と手順

順番は **1 → 2 → 3**(1 は今日の修正の延長で小さい。2 は床抜けの保証。3 は構造の整理)。各段階の終わりで `.\Verify.ps1`(該当テスト)と
SpeedSter の PIE / スタンドアロン両方の実機確認(自動操縦 `EX_SpeedSter_Auto` で Shard 12 個・Boost・Launch Pad・中間地点が通ること)。

### 段階 1: 値の形式を ZTFS に統一(D1)

1. **C# cook**: `Engine/Sources/Editor/ZenEditor.Prefab/Cook/PrefabJsonWriter.cs` の native 部品の `properties`(JSON)を、スクリプト部品と同じ
   `StructValueTaggedCodec.Encode(... objectRefs: cooked local id 変換)` の hex `fields` にする。`type` / `id` は据え置き。
2. **cook host(C++)**: `Engine/Tools/PrefabCookHost` と `Engine/Sources/PrefabCook` の JSON → `SaveTagged` 変換を、hex を復号してそのまま blob に書く形へ。
   cooked Prefab / レベルの product version を上げる(`PrefabInstantiator.cpp` の magic/version 検査。`ScriptGameSessionTest` の `BuildBodyPrefab` が
   旧形式を手組みしているので同時に更新)。
3. **ランタイム**: `PrefabInstantiator.cpp` の `LoadTagged(reader, component, *type, &refs)` を `ApplyNamedFieldDocument(*component, *type, blob, resources, &refs)`
   に置き換える。`ApplyTaggedValue` に無い kind(例: `Vector` の要素が Struct 以外・`Guid`・`Name`)は **`LoadTagged` が読めていた型を全部列挙して**
   対応を足す(`TaggedSerialization.cpp` の `case` 一覧と突き合わせる。抜けは今日の String と同じ事故になる)。
4. **テスト**: `EngineTests/EntityAssemblyTest` に kind ごとの往復(Bool / Int 各幅 / Float / Double / String / Enum / Struct / Vector / ResourceRef /
   EntityRef / ComponentRef / Guid)を 1 本ずつ。`PrefabSpawnTest` / `WorldCloneTest` / `ScriptGameSessionTest` / `ScriptGameStartupTest` を新形式で通す。
   `InputMappingContextCookedTest` のような「実 cooked を読む」テストを 1 本足す(SpeedSter の `PF_Runner` を cook して `CharacterControllerComponent::_collisionPreset`
   が `"Pawn"` で読めること)。
5. **掃除**: `TaggedSerialization` の `SaveTagged/LoadTagged` は他の用途(セーブ・World の複製 `WorldClone`)で残る。Prefab / レベル専用の分岐があれば消す。
6. **Docs**: `EntityAssembly.md`(読み口は 1 つ)、`Plugins.md` / `AssetSystem` 系の cooked 形式の記述、`CollisionChannels.md` の #54 の節。

受け入れ: PIE とスタンドアロンで同じレベルを Play したとき、全 native 部品の値が一致する(`game state` のハッシュではなく、`scene dump --components`
相当をランタイムから出して比べる op を足してもよい)。SpeedSter の自動操縦が PIE / スタンドアロン両方で同じ Shard 数に達する。

**結果(2026-10-27 実装)**:
- 形式: cooked エンティティ列を 'ZPFB' **v5** に上げた(native record = `typeName, componentLocalId, fields:bytes`。fields = ZTFS v2。
  定数と形式の説明は `PrefabInstantiator.h` の `kCookedEntitiesMagic / kCookedEntitiesVersion` の 1 か所)。v4 は読まない(マジック/版の不一致で
  Error = 再 cook)。product の `ProductVersion`(layout ハッシュ)は変わらないので、cook キャッシュの鍵に `zpfb5` を足した
  (`PrefabCooker` / `LevelCooker` の `CacheStamp`。C# の中間 JSON の形は cook ツールのソース閉包に入らないため)。
- C#: `PrefabJsonWriter` は native もスクリプトも `StructValueTaggedCodec.Encode(…, cooked local id 変換)` の hex を `fields` に書く(`ToNode` 削除)。
- cook host: JSON の値を reflection で読み直して `SaveTagged` する処理を消し、document をそのまま書く。検証(型が登録済み・生成可能・
  ランタイムと同じ `ApplyNamedFields` で適用できる)は残した。旧形(`properties`)の中間 JSON は理由つきで失敗。
- ランタイム: 読み口の本体 = `ApplyNamedFields(object, type, doc, rootRequests*, refs*)`(`EntityAssembly`)。`ApplyNamedFieldDocument` も
  cooked(`PrefabInstantiator`)も cook のレベル分割(`WorldPartitionCook/LevelPartitioner`)もこれを通る。cooked はルート要求をしない
  (ImportMap が閉包を運ぶ。`RequestRoots` の約束)。未知の型は record が長さ前置になったので Warning で skip(v4 は全体が失敗)。
- kind の突き合わせ: `LoadTagged` の case と `ApplyTaggedValue` を比べた結果、抜けは String(修正済み)だけだった(`Guid` / `Name` は
  `ReflectedKind` に無い。Guid は Struct)。`EntityAssemblyTest.KindProbeCoversEveryReflectedKind`(probe が全 kind を単独・配列要素で持つ)+
  `EveryReflectedKindRoundTripsThroughTheCookedReader`(ZTFS 往復 = 元の値 = タグ付き往復)+ `CookedReaderDoesNotRequestAssetRoots`。
  書き手 `WriteNamedFields(object, type, refs)` は参照も wire ObjectRef で書けるようにした(cooked を組むテストの手組みはこれに置換)。
- 実 cooked: `PrefabSpawnTest.SpeedSterCookedRunnerReadsNativeValuesThroughTheSceneSyncReader`(PF_Runner。preset "Pawn"・半径 0.45・
  入力文脈の ResourceRef 配列・子の Transform / StaticMesh)。cooked が無い / v5 でなければ理由つき SKIP。
- 値の一致を比べる op は足していない。代わりに読み口が 1 つになったこと(上のテスト)と、SpeedSter の自動操縦が PIE / スタンドアロンとも
  Shard 1〜12・Boost Strip・Launch Pad に達することで受け入れた(2026-10-27 実機)。
- 掃除: `TaggedSerialization` に Prefab / レベル専用の分岐は無かった(残る用途 = セーブ・`WorldClone`・UI レイアウト・テスト)。

### 段階 2: Play 前に Hard 閉包を揃える(D2 / D3)

1. **エディタ**: `SceneSyncService` がレベルを開いた / 差分を送った時点で、参照資産の閉包(Hard)を `RegisterAssetPath` と同時に **cook の依頼**として
   出す(背景。`ISyncAssetPathResolver` の cook-on-resolve を「先に依頼」へ)。
2. **ランタイム**: `GameSession.BeginStartup`(C#)の段階 1〜2 の間に「World が参照する資産の閉包が Ready」を待つ段を足す。native 側は
   `ResourceManager` に「World の全 `TResourcePtr` を列挙して `RequestRoots` → Ready を待つ」口(`WorldAssetClosure.Collect(world)` のような
   1 関数)を足し、interop(v46)で `worldAssetsReady(outPending, outFailed)` を公開。上限秒数は Experience か起動引数(`--cvars`)で。超過は `Failed`
   (理由 = 未到着の資産名)。
3. **物理**: `WorldPhysicsAttachment::IsReady()`(pending が 0)を実装し、上の待ちの条件に含める(`Collision.md` §3-8 の記述と一致させる)。
4. **テスト**: `ScriptingTests` に「未ロードの Prefab を参照するレベルで Play → 門が開く前に Ready になる / 上限超過で Failed」。
   `PhysicsTests` に「MeshCollider の cooked が遅れて来ても、門が開く時点では結線済み」。
5. **実機**: SpeedSter で Play 直後の床抜けが無いこと(自動操縦の 1 走目から Shard 1 が取れる)。cook を意図的に遅らせる(cooked を消してから Play)
   でも落ちないこと。

**結果(2026-10-27 実装。計画からの変更あり)**:
- **待つ場所を C# の GameSession ではなく native の `PlaySessionSubsystem`(GameWorld を作る前)にした。** 理由: (1) interop(Interop.cs /
  ScriptHost.cpp)を別セッションが並行して編集中で、v46 の追加は衝突する。(2) GameWorld を作る前に待てば BeginPlay の時点で閉包が揃う =
  UE / Unity の保証そのもので、GameSession の段 1〜2 の間より強い(物理の結線も編集中の World で済んでいて、複製先は共有形状キャッシュに当たる)。
  失敗は `PlayStartState::Failed` + `GetStartFailure()`(GameSession の `Failed` ではない)。`game.reset` は理由をそのまま返す。
- Engine: `WorldAssetClosure`(`CollectWorldAssetRoots` = 全コンポーネントの ResourceRef + スクリプトの値の中の AssetRef /
  `EvaluateAssetReadiness` = Ready・未着・読めなかった / `DescribeAssets`)。`ResourceManager::FindAssetPath` を足した(失敗の行が
  「場所の未着」か「読めなかった」かの区別)。
- 物理: `WorldPhysicsAttachment::IsReady()` / `PendingBindingCount()`(未処理の結線要求 + メッシュ / 地形 / 配置の待ち)。
  **固定ステップを IsReady で止める門は未実装**(Collision.md §3-8 に明記)。読めなかった資産があるときは物理の待ちを数えない
  (その資産を参照する結線は待っても解けない)。
- 上限: CVar `play.ReadyTimeoutSeconds`(既定 120 秒)。Experience 側の設定は足していない(`--cvars` で変えられる)。
- 読めなかった資産(場所はあるのに失敗)は**待たない**(Warning で名前を出して始める)。待つのは「着いていない」物だけ。
  UE も Hard 参照のロード失敗は警告で BeginPlay まで進む。止めると壊れた資産 1 個で PIE が 2 分固まるため。
- D3(レベルを開いた時点の背景 cook)は**既にあった**: `SceneSyncService.SendComponent` が送る前に `SendAssetPathsFor`
  (全フィールドの ResourceRef を辿る。スクリプトの型もスキーマにあるので同じ)→ `SendAssetPathById` が cook の要るものを背景の
  cook-on-resolve へ積み、`SendGameSettings` が Experience のパスも先に送る。コードの変更は無し。
- テスト: `EngineTests/WorldAssetClosureTest`(集め方・振り分け)、`EditorRuntimeTests/PlaySessionReadinessTest`(着くまで始めない・
  上限超過で Failed と理由・待ちの間の Stop)、`PhysicsTests/ColliderBindingTest.MeshColliderWaitingForItsMeshKeepsAttachmentNotReady`。
  計画の ScriptingTests の項は、門が native へ移ったので EditorRuntimeTests で代えた(未ロードの Prefab の代わりに読み込み中の資産)。
- 実機: スタンドアロンは「待っています(資産 8/8・結線 170)」→ 0.07 秒で「揃いました」→ Shard 1〜12。PIE は自動操縦で Shard 1〜12・
  Boost・Launch Pad(猶予なしで reset しても同じ)。「cooked を消してから Play」は運用中の cook キャッシュを壊すので実施していない
  (待ちの経路は PlaySessionReadinessTest が確かめる)。

### 段階 3: 組み立ての入口を 1 つに(D4)

1. `SceneSyncWorldApplier`(`EditorRuntime/Private/SceneSyncWorldApplier.cpp`)と `PrefabInstantiator` の「Spawn → 部品 upsert → 値 → Ready」を
   `EntityAssembly` の同じ関数列にする(どちらかが独自に持つ処理 = 参照解決・可視フラグ・親子の順序 を比較表にしてから寄せる)。
2. `EntityAssembly.md` の「残り(別件)」を更新。`WorldClone` も同じ関数列を使えるか確かめる(複製は値の往復 = D1 の形式で足りるか)。

**結果(2026-10-27 実装)**:
- `EntityAssembly` に `SpawnAssembledEntity(EntitySpawnDesc)` / `PrepareNativeComponent` + `ApplyComponentValues`(= `AssembleNativeComponent`)を
  足し、SceneSync・cooked・`WorldClone`(Entity の生成)が同じ関数列を呼ぶ。比較表と「供給元の違いとして残したもの」は `EntityAssembly.md` §1b。
- 挙動の変化: cooked の値の適用後にも `MarkChanged` を呼ぶ(SceneSync と同じ)。それ以外(親子の index・安定キー・参照の解決の時点)は不変。
- `WorldClone` の値はタグ付きの往復のまま(ZTFS v2 で足りることはテストで確かめたが、同じ TypeInfo の間の往復で言語境界が無く、
  名前キーは PIE 開始の複製を遅くするだけ)。

## 4. 直近の作業(段階 1 の前に片付ける)

1. **String 修正の実機確認**(PIE で Shard / Boost / Launch Pad が効く)。手順は `Engine/Skills/zen-operations/SKILL.md`。CLI は
   `Engine/Intermediate/claude-artifacts/bin/ZenEditor.CLI/debug/zen.dll`(`zen mcp` が bin を掴んでいる)。`game reset --seed 1` → `game resume` →
   `input inject Move 0,1 --hold 240` → `log tail` で `Shard 1..` を見る。
2. **コミット**(ユーザーに頼まれたら): String 修正(`EntityAssembly.cpp`)+ テスト 2 本 + `CollisionChannels.md` + 診断ログ
   (`WorldPhysicsAttachment.cpp` の未解決プリセット Info / `SceneSyncSubsystem.cpp` の受信 Info / `EngineLoop.cpp` の seed 行)+
   `WorldInputAttachment.cpp` の割り当て Info + `Samples/SpeedSter/Source/build_level.py`(入力を Prefab へ)。作業ツリーには他セッションの未コミット
   変更(`ScriptHost.cpp` / `ScriptHost.h` / 描画系 20 ファイル)があるので **自分の hunk だけを index に置く**(HEAD + 自分の編集を再計算して
   `git update-index --cacheinfo`。scratchpad の `stage_input.py` と同じやり方)。
3. **SpeedSter の `CollisionResponseWorkaround`(#53/#54 の回避)を削除**し Game.dll を再ビルド(`dotnet build Samples/SpeedSter/Scripts/SpeedSter.Game.csproj`。
   実行中のランタイムはホットリロードする)。`build_level.py` の該当行も。
4. **Issue #54 を閉じる**(根本原因と修正コミットをコメント)。
5. RenderCheck の決定性失敗 6 件(2026-10-26。Sponza 5 件が同じ 0.069%)は他セッションの未コミットの描画変更の疑いが強い。別件として切り分け
   (`-RenderCheckFilter mesh-streaming` を、それらを除いた worktree で)。

## 5. 実行者への約束(AGENTS.md の再掲 + このトピック固有)

- ユーザー向けは日本語。コミットは頼まれたときだけ。エディタ(`ZenEditor.App` / `Zen-Entry`)と `zen mcp` を勝手に終了しない。
- エディタ起動中は Profile の `Zen-Entry.exe` と既定の `ZenManaged.dll` がロックされる。Debug でビルド・テストし、Profile は閉じてもらってから。
  テストは scratch の managed(`-p:ZenManagedOutputRoot=<scratch>/managed/` + `--managedDir`)で回す。
- 診断は「Info で残す値のある物」だけ残す。一時診断(`[diag]`)は消してからコミット。
- 設計書(`Docs/Design/*.md`)は挙動を変えたら同じコミットで更新。
