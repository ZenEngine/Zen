# PIE とスタンドアロンの Play 経路の統一(計画)

作成: 2026-10-27。状態: **計画(未実装)**。実行は別セッション(Opus 5.5)に引き継ぐ前提で、手順・対象・受け入れを具体に書く。
関連: `EntityAssembly.md`(組み立ての単一入口)・`GameFramework.md` §4(起動の契約)・`Collision.md` §3-8・`CollisionChannels.md`(#54)・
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

### 段階 3: 組み立ての入口を 1 つに(D4)

1. `SceneSyncWorldApplier`(`EditorRuntime/Private/SceneSyncWorldApplier.cpp`)と `PrefabInstantiator` の「Spawn → 部品 upsert → 値 → Ready」を
   `EntityAssembly` の同じ関数列にする(どちらかが独自に持つ処理 = 参照解決・可視フラグ・親子の順序 を比較表にしてから寄せる)。
2. `EntityAssembly.md` の「残り(別件)」を更新。`WorldClone` も同じ関数列を使えるか確かめる(複製は値の往復 = D1 の形式で足りるか)。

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
