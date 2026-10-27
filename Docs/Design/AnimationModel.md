# Zen アニメーションモデル設計

作成: 2026-08-03 / 改訂: 同日(§3-2, 3 実装に伴い §4 の未決定 3 件を §2 へ昇格)。
方針: ゲームプレイロジックを C# に統一し、アニメーション評価を**副作用のないエンジンサービス**として扱う。

---

## 1. 現状(実装済み・これが基準線)

- **AnimClipProduct**(MeshCook/SkinnedMesh.h): 固定レート・**frame-major**([frame][joint])・
  ルートモーションは import 時に in-place 化して `rootMotion` トラックへ分離済み+
  `averageLinearVelocity` 事前計算。bulk チャンク参照。
- **単一クリップ評価**(Engine/Private/Animation/AnimSampling.cpp): サンプリング+
  **Skeleton remap は path hash の部分一致**(不明トラックは無視)+モデルポーズ合成。
- **AnimationComponent**(Components/AnimationComponent.h): シリアライズされた既定値のみ
  (再生 API を持たない。この分離は維持する)。
- **WorldAnimationAttachment**(Engine/Private/Animation): World への評価器の添付。
  Gather(World/RM 参照)/ EvaluateAnimation(純関数)/ Commit へ分離済み(§3-3 実施済み。
  契約型とフェード規則の実体は ZnEngine/Animation/AnimPlayback.h)。

## 2. 決定(設計の核)

1. **ロジック=C#、ポーズ評価=エンジン**。AnimBP 型のロジック持ちアニメアセットは作らない。
   理由は Zen 自身の原則(gameplay-scripting-model: engine=契約/C#=ロジック)であり、
   他製品の動向予測を根拠にしない。
2. **アセット語彙は最小**: AnimClip(+クリップに載る ClipMarker)+ Skeleton(既存)+
   **AnimBlendSpace**(2026-09-27 追加。`AnimBlendSpace.md`)。資産はデータ(座標付きのサンプルの集合)に限り、
   ロジックを持たせない。Montage/Composite/グラフのアセット化・Retargeter は需要の実証まで作らない。
3. **C# へ公開するのは Controller/Service 契約**(Component のミューテーションではない):
   ```
   AnimPlaybackHandle Play(Entity entity, in AnimPlayRequest request);
   void Stop(AnimPlaybackHandle handle, float fadeOut);
   void SetRate(AnimPlaybackHandle handle, float rate);
   AnimPlaybackStatus GetStatus(AnimPlaybackHandle handle);
   ```
   `AnimPlayRequest` = { clip, loop, rate, fade, priority, startTime }。
   汎用 `SetParameter(name, value)` はグラフ不在の段階では**作らない**。
4. **実行位相契約(4 段)** — 並列化・純化の土台。TaskSystem/SoA より先にこれ:
   ```
   C# Update            … Play/Stop/SetRate コマンド発行(ハンドル即返し・遅延適用)
     ↓
   Main-thread Gather   … リソース解決・入力スナップショット(EvalInput 構築。World/RM 参照はここまで)
     ↓
   Worker Evaluate      … 純関数評価: EvalInput → { Pose, RootMotionDelta, EventRecords }
     ↓
   Main-thread Commit   … 描画反映(スキニング入力)・イベント配送・ハンドル状態更新
   ```
5. **クロスフェードの割り込み規則**: フェード中に新しい CrossFade が来たら、
   **現在の混合結果を一時 Pose へ snapshot し、snapshot → 新 clip をフェード**する。
   2 スロットの単純差し替えは閾値付近でポップするため不採用。
6. **AnimEvent(ClipMarker)は直接コールバックしない**:
   Evaluator は `AnimEventRecord` をバッファへ出力するだけ。Dispatcher が指定 tick 位相で
   C# へ配送(ギズモ書き戻し・物理書き戻しと同じ「評価→確定位相で配送」パターン)。
   発火条件は実装前に定義: ループ跨ぎ(区間 [prev,cur) をループ展開して判定)・逆再生・
   大 deltaTime(複数マーカーは時系列順に全発火)・seek(発火しない)・ブレンド中
   (weight しきい値、既定=フェードアウト側は発火しない)。
7. **ルートモーションは「記録済み・未消費」**: product に分離済みトラックとして保持。
   M2 では消費しない(in-place + C# が CharacterVirtual の速度を駆動=物理権威)。
   将来消費する場合も Evaluate の出力 `RootMotionDelta` としてシミュレーションへ返し、
   **CharacterController が物理前に消費**する。PreRender で Entity Transform へ直接適用する
   方式(ApplyRootMotion=true 型)は採らない。
8. **Skeleton 互換は暗黙にしない**: 現行の path-hash 部分 remap は既に暗黙の互換機構。
   明文化する — RigSignature(joint path hash 列のハッシュ)をクリップ/メッシュ両方に持ち、
   **通常再生は署名一致で厳密検証**(不一致は fail + 即時ログ。bind pose へは落とさない)。
   部分一致再生・明示的リターゲットは将来の独立した対応表アセット(Skeleton 自体に
   互換義務を負わせない)。
9. **群衆への不変条件**(実装しない・塞がないだけ): 「見えるもの=Entity」を仮定しない/
   render feature の一括インスタンス提出入口を塞がない/Evaluate は EvalInput 駆動の純関数
   (=バッチ駆動可能)を保つ。
10. **AnimPlaybackHandle の世代管理 = slot_map_key64 式**(dod::slot_map。§4 から昇格):
    ハンドル台帳(AnimPlaybackTable: handle → entity)が世代を進め、Stop/置換/entity 破棄で
    旧ハンドルは即 stale(操作は全て no-op)。Entity 破棄時の無効化は WorldAnimationAttachment
    (WorldObserver 購読=binder と同じ RAII 流儀)が該当ハンドルを Unregister する。
11. **priority の意味論は最小**(§4 から昇格): 同一 entity への新規 Play が現行再生を
    置換するかの判定のみ — 現行より低い priority の Play は無視(無効ハンドル)、同等以上は
    置換(旧ハンドル stale)。複数レイヤ合成の前段ではない。レイヤー(slot 1..3)は 2026-10-08 に
    `AnimationLayersIk.md` で足した(priority は slot ごとに同じ最小意味論。ハンドルはこの台帳を共有)。
12. **位相マップ**(§2-4 の TickGroup への割り当て。正本コメント=AnimPlayback.h 冒頭):
    C# コマンド適用=Update / Gather・Evaluate・Commit=PreRender tick(AnimationEvaluate)内で
    直列。描画反映は EngineLoop の UpdateSkinnedFrames(PreRender 後)が pull。
    Worker 化(§3-7)は Evaluate が純関数なので Gather 出力の fan-out だけで足りる。
13. **EvalInput スナップショットの粒度**(§4 から昇格): クリップ参照の解決キャッシュは
    Gather 側の TResourcePtr 保持(PoseState.boundClip が playback の生ポインタの寿命を保証)+
    PlaybackState 内の remap キャッシュ(clip×skeleton の組で再構築)。EvalInput 自体は
    ポインタ+deltaSeconds のみの薄いビュー(コピーしない)。

## 3. 実装順

1. 本文書の合意(済)
2. **AnimPlayRequest / AnimPlaybackHandle / EvalInput / EvalOutput / tick 位相の型設計**
   (§2-3, 4 の契約を型に落とす)— **済**(ZnEngine/Animation/AnimPlayback.h)
3. **純関数 BlendPoses + 割り込み可能な PlaybackState**(snapshot 規則込み)+ユニットテスト
   — 既存 EvaluateState から Gather(World/RM 参照)と純評価を分離するのが最初の手術
   — **済**(BlendPoses=AnimSampling / EvaluateAnimation+PlaybackState=AnimPlayback /
   Gather・Commit=WorldAnimationAttachment。テスト=EngineTests/AnimPlaybackTest.cpp)
4. **C# Controller 境界**(schema/interop 経由。Physics の境界と同じ流儀)
   — **済**(interop v13: ScriptHost の関数表に animPlay/animStop/animSetRate/animGetStatus。
   C# は ZenManaged/Animation.cs の `SkinnedMeshComponent.PlayAnimation(in AnimPlayRequest)` と `AnimPlaybackHandle` のメソッド
   (2026-10-28 に静的サービス `Animation` から移した。GameplayScriptingModel.md §7)。handle は slot_map raw の値型(ホットリロード安全)。
   テスト=ScriptingTests/ScriptAnimationTest.cpp+AnimationProbeScript)
5. **キャラ縦切り**: idle/walk/run の閾値クロスフェード+三人称カメラ(C#)
   — **部分済(スクリプト+ヘッドレス検証まで)**: Samples/Sandbox/Scripts の
   ThirdPersonCharacterScript(WASD カメラ相対移動+位置デルタ由来の速度を閾値分類
   → PlayAnimation(fade) 置換。CharacterVirtual 結線時は物理駆動・未結線は transform
   フォールバック=interop v15 の Character サービス経由)+
   ThirdPersonCameraScript(右ドラッグ orbit+ホイール距離+追従)。
   検証=ScriptingTests/ScriptCharacterSliceTest.cpp(実 Game.dll ロード+カメラ orbit 数値検証)
   +ScriptCharacterPhysicsTest.cpp(物理駆動の実移動・接地検証)。
   旧ブロッカー (b) エディタの SkinnedMesh 配置(MeshSceneSpawner 一般化+ImportIntoLevel
   分岐+ゴーストの skinned 対応)、(c) CharacterVirtual interop(v15)は解消済み。
   **残(ブロッカー)**: (a) リグ付き素材が repo に無い(MSKN/SKEL/ANIM アセット 0 件。
   Fbx2Asset の import 経路は完成済み=idle/walk/run 付き FBX の用意が必要)。
   実機の目視確認(閾値クロスフェード・割込のポップ無し・カメラ操作)は素材投入後。
   (c) CharacterVirtual の C# 境界は**解消済み**(interop v15:
   characterSetMoveVelocity/Jump/GetGroundState → WorldPhysicsAttachment へ 1:1 委譲。
   C#=ZenManaged/Character.cs。ThirdPersonCharacterScript は CharacterController 結線があれば
   物理駆動・無ければ transform 直駆動へ自動フォールバック。
   テスト=ScriptingTests/ScriptCharacterPhysicsTest.cpp)。
6. **ClipMarker → AnimEventRecord → Dispatcher → C#**(§2-6 の発火条件込み)
   — **済**: マーカーは AnimClipProduct(Field 11=AnimClipMarker{hash,time}・time 昇順)+
   AnimClipData.markers(旧 blob は field 欠落=空で読める。schema 変更は ProductSchemaStamp 経由で
   自動再cook)。発火判定=純関数 CollectAnimEvents(AnimPlayback):
   順 [prev,cur)/逆 (cur,prev] をループ展開・大 dt は時系列順全発火・seek 非発火(Play の時刻
   ジャンプは掃引しない)・非 loop 末端は inclusive 単発・フェードアウト側=snapshot は時間進行
   しないので構造的に発火しない(アクティブ側は weight を記録)。
   配送=**pull 型**: WorldAnimationAttachment::PollEvents(handle)(バッファは次評価まで有効)→
   interop v14 animPollEvents → C# `AnimPlaybackHandle.PollEvents(Span<AnimEvent>, out bool truncated)`(v47 から切り捨てを返す)。
   消費は Update 位相=前フレーム評価の発火が見える(評価→確定位相で配送。[Update] ポーリングの
   宣言モデルと整合・コールバック再入なし・async は ZnTask.WaitUntil で待てる)。
   テスト=EngineTests/AnimEventTest.cpp(条件網羅)+ScriptingTests/ScriptAnimEventTest.cpp(往復)。
   マーカー編集 UI は非目標のまま(テスト/ツールは product へ直接合成)。
7. **計測後**に Batch API / TaskSystem 並列化 / 必要なら SoA 化(先に作らない)
8. カーブ共通化は**第 2 の利用者(VFX 等)が現れた時点**で切り出す
9. **レイヤー+ボーンマスク・2 ボーン IK・Look-at・Foot IK**(ポーズの後処理。段の順はエンジンが固定し、C# は入力だけ)
   — **C++ 済(2026-10-08)**: `AnimationLayersIk.md`。Evaluate と Commit の間に「レイヤー → IK Gather → EvaluateIk」。
   C# の interop は同書 §5 の第 2 段

## 4. 未決定(実装前に決める・上記以外)

- (2026-08-03: ハンドル世代管理・priority 意味論・EvalInput スナップショット粒度は
  §2-10〜13 へ昇格済み。現時点で残る未決定はなし — 新規事項はここへ追記する)

## 5. 非目標(明示)

- AnimBP 型グラフアセット/ステートマシンのアセット化(実証まで)
- Montage/Composite の個別アセット型(BlendSpace は `AnimBlendSpace.md` で資産化した)
- Retargeter(必要時は独立対応表として。Skeleton に互換義務を持たせない)
- モーションマッチング
- 先回りの SoA/TaskSystem 並列化(計測が要求してから。§2-4 の位相分離が前提整備)
