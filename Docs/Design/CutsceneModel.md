# Zen カットシーンモデル設計(Sequence)

作成: 2026-08-22。
方針: UE Sequencer / Unity Timeline の 10 年分の失敗(バインディング同一性・状態所有権・
float 時間・評価器の公開拡張面・責務肥大)を初日から構造的に回避する。
Zen の既存原則 —— **編集=C#、評価=エンジン純関数、書き込みは確定位相で一元化、
参照は安定 ID** —— をカットシーンに射影しただけの設計にする(新原則は増やさない)。

---

## 0. 他エンジンの失敗 → 本設計の対応(要約)

| 失敗(UE/Unity 共通含む) | 本設計の回避 |
|---|---|
| Possessable GUID / ExposedReference の自動解決が脆い | 明示コンポーネントの永続 Guid+Play 時の明示上書き(§2-3)。自動名前解決は作らない |
| Restore State / Timeline⇔Animator の状態取り合い | 書き込みは Commit 位相一元+write manifest×中央 channel table による決定的復元(§2-5, 6) |
| float 秒 → FFrameNumber へ全面改修 | 初日から int64 tick+有理レート(§2-2) |
| カスタムトラックのボイラープレート地獄・評価器内部が公開 API | トラック語彙は固定 6 種・拡張点は EventTrack→C# のみ(§2-4) |
| シネマ+スクリプティング+VP の何でも屋化 | カットシーン専用。時系列ゲームプレイは C#/ZnTask の領分(§5) |

## 1. 現状(実装済みの土台・これに乗る)

- **ComponentFieldAccess**(Entity/ComponentFieldAccess.h): typeId+fieldId+生バイトの
  型消去フィールド書き込み単一入口。MarkChanged→binder の PreRender flush で描画反映まで自動。
  PropertyTrack はこれをそのまま使う(新しい書き込み経路を作らない)。
- **AnimPlayback**(Animation/AnimPlayback.h): Play/Stop/SetRate+slot_map 世代ハンドル+
  4 段位相+ClipMarker pull 配送。AnimClipTrack はこのサービスへ**委譲**する(再実装しない)。
- **SpawnPrefab**(Entity/PrefabInstantiator.h): cooked Prefab→World 実体化+NotifyEntityReady
  で描画 binding 自動追従。Spawnable はこれで生成する。
- **CameraDirector**(ZnEngine/Camera。旧 ResolveActiveCamera を吸収): 自動=最初の CameraComponent。CameraCut は
  ここに override slot を足す(§2-7)。
- **エディタ基盤**: EditorTabWindow/IEditorTabDocument・宣言的 IPC(EditorLinkMessages.h)・
  ZTFS v2 編集シリアライズ・cook=C# cooker(MaterialCooker 流の「編集表現→フラット product」)。

## 2. 決定(設計の核)

1. **3 層分離**: 編集表現(C# 所有・ZTFS)/ cooked product('SEQP'・ZPRB)/ ランタイム評価
   (エンジン純関数)。**ランタイムにタイムライン VM・グラフ・エディタ概念を持ち込まない**。
   ランタイムが読むのは「バインディング表+tick 昇順キー列の平坦なトラック配列」だけ
   (PrefabInstantiator と同じ「オーサリングの概念はエディタに閉じる」流儀)。
2. **時間は整数 tick+有理レート**。`SequenceRate = { uint32 num, uint32 den }`(例 30/1、
   24000/1001)、キー時刻・シーケンス長・再生ヘッドは **int64 tick(シーケンスのレート基準)**。
   float/double 秒は API 境界(deltaSeconds)で 1 回だけ変換し、蓄積は必ず tick で行う
   (端数は playback 内部に秒残差として保持し、tick 跨ぎでのみ進める)。
3. **バインディングは 2 種のみ・自動解決なし**。product は `BindingSlot[]`(u16 index が
   トラックからの参照キー)を持ち、slot は:
   - **Possessable**: レベル側エンティティが `SequenceBindingComponent { Guid bindingGuid }`
     (シリアライズされる普通のコンポーネント)を持ち、slot はその Guid を指す。
     エディタでエンティティをタイムラインへドラッグした時点でコンポーネントを自動付与。
     ランタイムは WorldSequenceAttachment が WorldObserver 購読(binder と同じ RAII)で
     Guid→EntityId 台帳を維持。リネーム・並べ替えに構造的に不感。
   - **Spawnable**: Prefab の AssetRef。playback が Play で SpawnPrefab・Stop/末端で破棄し
     **寿命を完全所有**する(ゲームプレイと同一性を共有しないので取り合いが起きない)。
   - 加えて **Play 時の明示上書き** `SequencePlayRequest.bindings: (slotIndex → EntityId)[]`
     を許す(動的キャラへの差し替え。C# = ロジックの領分)。
   - 解決失敗は**そのスロットのトラックだけ no-op+即時ログ**(シーケンス全体は止めない。
     bind pose へ落とさない流儀と同じ「黙って壊れない」)。
4. **トラック語彙は固定 6 種**。ユーザー拡張トラック API は作らない(評価器の内部を公開
   拡張面にしない — Playables の失敗)。ゲーム固有の演出は EventTrack→C# で行う:
   - **CameraCutTrack**(シーケンスに 1 本): 区間 → カメラの binding slot。カットのみ
     (ブレンドは需要の実証まで作らない)。
   - **TransformTrack**: TRS カーブ → TransformComponent(ComponentFieldAccess 経由)。
   - **PropertyTrack**: `{ componentTypeId(FNV-1a32), fieldId(HashReflectedName), kind }` +
     カーブ。cook 時に文字列パス→ハッシュへ解決済み(ランタイム文字列検索ゼロ)。
     書ける型は ComponentFieldAccess の blittable 制約に従う(float/Vector3f/bool/enum/Color)。
   - **AnimClipTrack**: 区間 → AnimPlayback へ Play/Stop/Seek を委譲。シーケンスの tick が
     クリップ時刻を**駆動**する(自走させない=Seek 決定性のため。AnimPlayRequest.startTime
     +rate=0 相当の外部駆動モードを AnimPlayback に 1 つ足す)。
   - **EventTrack**: `{ uint32 nameHash, int64 tick }` 列。発火規則は AnimationModel §2-6 を
     そのまま採用(ループ展開・大 dt 全発火・**seek 非発火**)。配送も同じ pull 型
     (`PollEvents(handle, Span<SequenceEvent>)`)。
   - **VisibilityTrack**: 区間 → エンティティの active。
5. **実行位相契約は AnimationModel §2-4 と同一の 4 段**:
   ```
   C# Update            … Play/Stop/Pause/Seek/SetRate コマンド発行(ハンドル即返し)
   Main-thread Gather   … binding 解決スナップショット・product 参照解決(EvalInput 構築)
   Worker 可能 Evaluate … 純関数: (product, tick) → WriteRecord[] + CameraCut + EventRecord[]
   Main-thread Commit   … WriteRecord を ComponentFieldAccess で適用・カメラ override 更新・
                          AnimPlayback への駆動コマンド・イベントバッファ確定
   ```
   位相は Anim と同じ PreRender(SequenceEvaluate を AnimationEvaluate の**前**に置く —
   AnimClipTrack の駆動コマンドが同フレームの Anim 評価に反映されるため)。
6. **状態所有権と復元は「中央 write channel table」で決定的にする**。cook は product に
   **書き込み先マニフェスト**(slot×componentTypeId×fieldId の全組+visibility/camera の
   有無)を平坦に格納する(**評価せずに復元対象が列挙できる** — UE Restore State の
   「実行履歴依存の復元」にしない、という狙いは不変)。
   ただし snapshot/restore の**所有者は playback ではなく WorldSequenceAttachment が持つ
   channel table**。playback 個別の snapshot→restore は重複再生で壊れる
   (A が初期値 0 を保存 → B が A の出力 10 を保存 → A が先に停止 → B の停止が 10 を
   復元し、停止済み A の状態が蘇る)ため採らない。
   - **チャンネルキーは解決後の concrete 書き込み先**:
     ```
     ConcreteWriteKey = EntityId(世代込み) × componentTypeId × fieldId
                      | EntityActive(EntityId)
                      | AnimationChannel(EntityId)
                      | CameraChannel
     ```
     (slot, field) では裁定しない — 別シーケンスの異なる slot や Play 時 override が
     同一 Entity の同一フィールドへ着地し得るため、裁定は必ず解決後のキーで行う。
   - **Play 時**: playback はマニフェスト全項目をバインディング解決し、channel ごとに
     **claim(contribution)** を登録する。**最初の claimant が現れた時だけ** table が
     現在値を baseline として保存する(ReadComponentField)。
   - **毎フレーム**: channel の active contribution から `(priority, playSerial)` で
     winner を 1 つ選ぶ(高 priority 勝ち・同値は後発 — AnimationModel §2-11 と同じ
     tie-break)。Commit が書くのは winner の値だけ。
   - **停止(restore=true・既定)**: contribution を除去し、残る contribution の新 winner の
     値、いなければ baseline を再適用。
   - **停止(restore=false)**: **winner だった場合のみ**最終値を baseline へ bake してから
     除去(「結果を残す」の意味論)。非 winner の停止は bake せず除去のみ(その値は一度も
     画面に出ていない=残す理由がない)。
   - **claimant がゼロになった channel は baseline を破棄**(table は空へ戻る=非再生時の
     常設コストなし)。
   - **CameraChannel は snapshot しない**: claimant ゼロで §2-7 の override が無効になり
     ゲームカメラへ自動で返る(復元処理そのものが不要な構造は不変)。
   - **Spawnable は破棄が復元に優先**(playback が寿命を完全所有する — §2-3。破棄済み
     Entity への restore は世代付き EntityId が stale 化するので構造的に no-op)。
   - **AnimationChannel は v0 では restore 対象外**: AnimPlayback の priority 置換は旧
     ハンドルを stale にする(AnimationModel §2-11)ため、write manifest では「シーケンス前の
     ゲームプレイアニメ」を復元できない。v0 は同一 Entity の同時所有を禁止し、シーケンス
     終了後に必要なら EventTrack→C# が再 Play を発行する(ロジック=C# の原則どおり。§4)。
   ゲームプレイ(C# Update)との裁定は**位相順序そのもの**: 再生中は Commit(PreRender)が
   Update の後に書くので構造的にシーケンスが勝つ。
7. **カメラは override slot 方式**。WorldSequenceAttachment はカット区間の入退で
   `CameraDirector::SetOverride(entity, spec)` / `ClearOverride(spec)`(WorldCameraAttachment のメイン View。
   CameraModel.md §12-0)を呼ぶだけで、Director がそれを最優先で読む(明示ターゲット/自動選択より上)。
   CameraCutTrack が無い/区間外ならば override は無効=ゲームカメラへ自動で返る(復元処理そのものが不要な構造)。
   区間内のカット=`CameraTransitionSpec::Cut()`(不連続番号が進み履歴がリセットされる)。
   (旧 `ResolveActiveCamera` は 2026-09-22 に Director へ吸収済み。)
8. **ハンドル・寿命は AnimPlayback と同形**: `SequencePlaybackHandle` = slot_map_key64、
   Stop/entity 破棄で stale(全操作 no-op)。C# 契約はサービス型(Component ミューテーション
   ではない):
   ```
   SequencePlaybackHandle Play(SequenceRef sequence, in SequencePlayRequest request);
   void Stop(SequencePlaybackHandle handle);      // restore 規則は request で決定済み
   void Pause(SequencePlaybackHandle handle, bool paused);
   void Seek(SequencePlaybackHandle handle, long tick);   // イベント非発火
   void SetRate(SequencePlaybackHandle handle, float rate);
   SequencePlaybackStatus GetStatus(SequencePlaybackHandle handle);
   int PollEvents(SequencePlaybackHandle handle, Span<SequenceEvent> buffer);
   ```
   `SequencePlayRequest` = { loop, rate, priority, startTick, restore, bindings[] }。
9. **カーブ表現**: キー = `{ int64 tick, value, tanIn, tanOut, interp }`、
   interp = Step / Linear / Cubic(Hermite)。cook が tick 昇順・重複除去を保証し、
   ランタイムは二分探索+前回キーのキャッシュ(再生は前進が支配的)。
10. **エディタプレビューは実機再生**。タイムラインエディタ(Avalonia・IEditorTabDocument)は
    編集表現を所有し、スクラブ/再生は宣言的 IPC(EditorLinkMessages に SequencePreview
    メッセージ群: Open/Seek/Play/Stop+編集反映=再cook→hot-reload)でランタイムの
    同一評価器を駆動する。**エディタ専用の第 2 評価器を作らない**(プレビューと実機の
    乖離バグを構造的に排除。アニメプレビュー・マテリアルエディタと同じ流儀)。

## 3. 実装順

**進捗(2026-09-05)**: 2(product 型)・6(cook)・7(エディタ MVP のうち編集 UI)が実装済み。ランタイム側(3〜5・8)は未着手。

**進捗(2026-09-23)**: 手順 3(純関数 EvaluateSequence + 再生状態 + テスト)を実装した。
- `ResSequence`(`Zen.Sequence`)がロード時に評価器の前提を全部検証し、不正ならロード失敗(= 再 cook)にする。
  - curve / key の範囲と並び
  - トラックの slot・カーブ本数
  - カメラカットの並びと重なり
  - 区間とイベントの並び
- `ZnEngine/Sequence/SequenceEvaluation.h`
  - `EvaluateSequence(seq, tick, out)`: Transform = ZXY オイラー角(度)→ クォータニオン。Property の値、カメラの slot、可視、AnimClip の駆動時刻を出す。
  - `CollectSequenceEvents`: AnimPlayback の CollectAnimEvents と同じ規則を tick で書いた。
  - `SequencePlaybackState`: Advance / Seek / ループ / 範囲 / 逆再生。
- カーブはカーブ資産と同じ共有評価器(`curves::Evaluate<SequenceProductKey>`)で評価する(§2-10「評価器は一つ」)。
- §2-9 の「前回キーのキャッシュ」は採らず、二分探索だけにした。評価は状態を持たず、seek に対して決定的。
- テスト = EngineTests `SequenceEvaluationTest`(product は ProductBlobBuilder で手組み)。
- 手順 4(WorldSequenceAttachment)以降は未着手。
- product 宣言 = `Engine/Public/ZnEngine/Assets/Products/SequenceProduct.h`(ZNSTRUCT(Product, CsWriter)。本文の 'SEQP' に相当。
  アセット型 ID は `kSequenceAssetTypeId` 'SEQN' で、ソースと product は同じ ID = 封筒の IsProduct で区別)。
  span 要素はネスト span を持てないので、track → curve → key は索引範囲(curveStart / keyStart+keyCount)で平坦化。
- 編集表現 = `ZenEditor.Sequence/SequenceAsset.cs`(ZTFS。固定 6 種のトラックをリストで持つ・バインディング参照は Guid)。
  cook = `SequenceCooker`(名前 → FNV-1a、Guid → u16 slot、キー正規化、カメラカット重なり詰め、write manifest、Import 宣言)。
- エディタ = `ZenEditor.SequenceEditor`(SequenceDocument = 編集表現 ↔ Controls の Tracks/Curves 状態の写し・全体スナップショット Undo、
  VM = 時計/保存/行メニュー、View = 見出し列 + ルーラ + ドープシート + カーブエディタ + 再生バー)。
  Possessable の `BindingGuid` は編集表現側で採番済みだが、レベル側 `SequenceBindingComponent` はランタイム実装時に足す(§2-3)。
  プレビュー IPC(§2-10)は評価器実装後。
- 編集側で埋めた分(2026-09-06): `ZNPROPERTY(Keyable)`(トラック候補の絞り込み)、Property トラックの名前解決
  (alias → 現行名 / 欠落は赤 / 型不一致は黄・cook は落とす)、再生範囲(PlaybackStart/End)と目印(MarkedFrames)、
  バインディング行の解決状態と付け直し、行の並べ替え、オートキー(レベル編集 → 再生ヘッド位置のキー)。

1. 本文書の合意
2. **型設計**: SequenceProduct(ZPRB: rate/duration/BindingSlot[]/Track[]/write manifest)+
   SequencePlayRequest/Handle/EvalInput/EvalOutput/tick 位相(§2 の契約を型に落とす)
3. **純関数 EvaluateSequence + PlaybackState**(tick 前進・ループ・イベント掃引)+
   ユニットテスト(EngineTests。カーブ評価・seek 決定性・イベント条件網羅)
4. **WorldSequenceAttachment**(Gather/Commit・バインディング解決・**channel table
   (baseline/claim/winner 裁定・復元)**・カメラ override)+ Possessable 縦切り
   (手書き product で TransformTrack+CameraCut を実機再生)
5. **C# Controller 境界**(interop vNext: seqPlay/seqStop/seqSeek/…。Animation.cs と同形の
   ZenManaged/Sequence.cs)+ ScriptingTests 往復
6. **cook**: エディタ編集表現(ZTFS)→ SequenceCooker(zen CLI)→ 'SEQP'。
   PropertyTrack のパス→ハッシュ解決・キー正規化・write manifest 生成
7. **タイムラインエディタ MVP**: トラック/キー編集・スクラブ・ドラッグでバインディング付与
   (SequenceBindingComponent 自動付与)・IPC プレビュー
8. **AnimClipTrack**(AnimPlayback の外部駆動モード追加込み)・Spawnable・EventTrack→C#
9. 計測後: Evaluate の Worker 化(Anim §3-7 と同じ fan-out。純関数なので前提は済んでいる)

## 4. 未決定(実装前に決める)

- AnimClipTrack 外部駆動モードの正確な契約(AnimPlayback 側に足す API の形。
  「rate=0+毎フレーム Seek」で済むか、専用 Drive(handle, tick) を切るか)
- AnimClipTrack の所有権・復元の将来形(v0 = 同時所有禁止+restore 対象外は §2-6 で決定済み。
  「contribution 除去で既存ゲームプレイアニメが再浮上する」構造 — AnimPlayback 側の
  contribution 化 — を入れるかは需要の実証まで保留)
- ループ時の Spawnable/channel table 復元の扱い(ループでは復元しない、で良いか)
- SequenceBindingComponent の命名と置き場所(Components/ 直下で良いか)

## 5. 非目標(明示)

- ゲームプレイスクリプティングのタイムライン化(時系列ロジックは C#/ZnTask が正)
- ユーザー拡張トラック API・トラックのプラグイン機構(拡張点は EventTrack のみ)
- ネストシーケンス/サブシーケンス・テイクレコーダ・カメラブレンド(Cinemachine 的合成)・
  カメラシェイク(需要の実証まで)
- Montage 的なゲームプレイ主導ブレンド(それは AnimationModel の領分)
- エディタ内アニメ制作(Control Rig 相当)。カットシーンは**再生する場**であって制作ツールではない
