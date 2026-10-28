using System.Runtime.InteropServices;
using System.Text;

namespace ZenManaged;

// C++ 側 Scripting/Private/ScriptHost.cpp の ScriptNativeApi / ScriptManagedApi と
// **レイアウト完全一致**(順序・型を変えたら両方直し、InteropVersion を上げること)。文字列は UTF-8
// null 終端。呼び出しは全てゲームスレッド(呼び出し規約は両側とも既定=x64 の唯一の規約)。
internal static class ScriptInterop
{
    // 表の形(メンバの追加/削除/並び替え/型変更)を変えたら必ずインクリメント。両側の不一致は
    // Boot で検出して安全に失敗する(ズレたまま関数ポインタを呼ぶと即クラッシュ級のため)。
    public const int Version = 48; // v48: Log に文脈(Entity と部品の型名)を足す(GameplayScriptingModel.md §7.7)。
    // v47: ビューが在るか(CameraViewExists)。AnimPollEvents の戻りを「全部で何件あったか」へ(書くのは capacity まで)。AnimGetStatus にブレンドの目標値。
    // v46: main の v41(World の識別 + DebugDraw)と、このブランチの v42〜v45 を合わせた版(並び = v41 → v42 → … → v45)。
    // v45: 親 Entity(EntityGetParent)と球スイープ(PhysicsCastSphere。SpringArm の遮蔽 probe)。
    // v44: 重なりのイベント(PhysicsTakeOverlapEvents / PhysicsCollectOverlaps。Docs/Design/OverlapEvents.md)。
    // v43: 剛体の物理の姿勢(RigidBodyGetPose = 最新の固定ステップの結果)。
    // v42: Entity 階層を合成したワールドの位置・回転(EntityGetWorldTransform)。
    // v41: World の識別(WorldContext)と World を最初に受けるデバッグ描画(GetActiveWorld / GetEntityWorld / DebugDraw)。
    // v40: キャラクターの速度を 3 成分で・状態の読み・テレポート・重力(歩行は C# の Character へ)。
    // v37: 画面フェード + カメラの見え方の先読み(ScreenFadeOut / ScreenFadeIn / ScreenGetFade / CameraPrefetchTarget / CameraGetPrefetchState / CameraCancelPrefetch)。
    // v36: ユーザー設定(SetCVar / GetCVarSetBy / SetWindowMode・ConfigureUserSettings / QueryBootSettings / OnMainWindowCreated)。
    // v35: ブレンドスペース(AnimPlayBlendSpace / AnimSetBlendParameter)。
    // v34: v34: simulation tick(FrameContext.Tick)+ GetGameSeed / CollectEntities / GetEntityStableKey / GetSpawnSerial
}

/// <summary>毎フレーム native から一括で渡されるフレーム文脈(時間+入力スナップショット)。C++ 側と一致。</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FrameContext
{
    public float DeltaSeconds;
    public float TotalSeconds;
    public ulong FrameNumber;
    public float MouseX;
    public float MouseY;
    public float WheelDelta;
    public uint MouseButtons; // bit = MouseButton の値
    public fixed byte Keys[32]; // 256bit キー状態(index = Key の値)
    // アクション入力(native InputSystem のスナップショット。未接続=count 0)。
    // ポインタは Update 呼び出しの間だけ有効=Input.BeginFrame が即コピーする。
    public int ActionCount;
    // v30: デバッグ Pause/Step(Docs/Design/PlayPause.md)。Advancing = このフレームでゲームを進めるか
    // (0 = 止まったフレーム)。PauseRequested = Pause 要求(予約を含む。門が開いた瞬間に止める判定 §5 に使う)。
    public byte Advancing;
    public byte PauseRequested;
    public ushort Padding0;
    // v34: 完了した simulation tick 数(Docs/Design/GameVerificationLoop.md §3)。進めるフレームの Update 中は tick+1 番目を進めている。
    public ulong Tick;
    public ScriptActionState* Actions;
}

/// <summary>アクション入力 1 件(C++ ScriptHost::ScriptActionState とレイアウト完全一致)。</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct ScriptActionState
{
    public uint NameHash; // FNV-1a32(アクション名 UTF-8)
    public float X;
    public float Y;
    public float Z;
    public byte Event;    // InputActionPhase / C++ InputTriggerEvent の値
    public byte Active;
    public byte Player;   // ローカルプレイヤー番号(評価はプレイヤー単位)
    public byte Padding;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeApiTable
{
    public int InteropVersion; // ScriptInterop.Version(C++ kScriptInteropVersion と一致必須)
    public delegate* unmanaged<int, byte*, ulong, byte*, void> Log; // (level 0=Info 1=Warning 2=Error, message, contextEntity 0=無し, contextLabel null=無し)[v48]
    public delegate* unmanaged<ulong, float*, float*, float*, int> GetLocalTransform; // pos[3], rot[4](xyzw), scale[3]
    public delegate* unmanaged<ulong, float*, float*, float*, int> SetLocalTransform;
    // World 操作。destroy/component 削除は WorldObserver 経由で binding/スクリプトが自動追従する。
    public delegate* unmanaged<byte*, ulong> CreateEntity;
    public delegate* unmanaged<ulong, void> DestroyEntity;
    public delegate* unmanaged<ulong, ulong, int> SetParent;
    public delegate* unmanaged<byte*, ulong> FindEntityByName;
    public delegate* unmanaged<ulong, byte*, ulong> AddScriptComponent;   // 戻り=アンカーの serial(0=失敗)
    public delegate* unmanaged<ulong, byte*, int> RemoveScriptComponent;
    public delegate* unmanaged<ulong, byte*, ulong> AddComponentByTypeName; // 戻り=serial(0=失敗)
    // アセット(AssetSystemV2 N3e)。guid は ResourceRef の Low/High。
    public delegate* unmanaged<ulong, ulong, void> LoadAsset;    // 非同期ロード依頼(冪等)
    public delegate* unmanaged<ulong, ulong, int> GetResourceState; // ResourceState(C++ ResourceState と一致)
    // コンポーネントフィールドアクセス(型消去 get/set。呼び出し側は schema から生成した型付きアクセサ。
    // id は FNV-1a32=C++ TypeInfo::GetTypeId()/HashReflectedName と同一ハッシュ)。
    public delegate* unmanaged<ulong, uint, int> HasComponent;
    // (entity, typeId, componentSerial, fieldId, …)。serial = 個体(0 = その型の最初の 1 個)。
    public delegate* unmanaged<ulong, uint, ulong, uint, void*, int, int> ComponentGetField;
    public delegate* unmanaged<ulong, uint, ulong, uint, void*, int, int> ComponentSetField;
    // ResourceRef(アセット参照)専用(所有ハンドルのため生バイト書き込み禁止=専用経路)。
    public delegate* unmanaged<ulong, uint, ulong, uint, ulong*, ulong*, int> ComponentGetResourceRef;
    public delegate* unmanaged<ulong, uint, ulong, uint, ulong, ulong, int> ComponentSetResourceRef;
    // cooked Prefab を World へ実体化(戻り値=ルート entity。0=失敗)。pos[3]/rot[4](xyzw)/scale[3]。
    public delegate* unmanaged<ulong, ulong, ulong, float*, float*, float*, ulong> SpawnPrefab;
    // プロファイリング(per-script ゾーン)。IsProfilerActive=0 なら managed 側が呼び出し自体を省く。
    public delegate* unmanaged<int> IsProfilerActive;
    public delegate* unmanaged<byte*, int, void> ProfileScriptBegin;
    public delegate* unmanaged<void> ProfileScriptEnd;
    // 統一 EnumerateComponents(): エンティティの全コンポーネントの実型 TypeId を列挙(戻り値=実個数)。
    public delegate* unmanaged<ulong, uint*, ulong*, int, int> GetComponentTypeIds; // (entity, outTypeIds, outSerials, capacity)
    // アニメーション再生(Controller 契約=AnimationModel.md §2-3)。handle=世代付き slot_map key の raw
    // (0=無効)。コマンドはハンドル即返し・適用は native の Gather(PreRender)=遅延適用。
    // AnimPlay(entity, clipGuidLow, clipGuidHigh, loop, rate, fade, priority, startTime) → handle
    public delegate* unmanaged<ulong, ulong, ulong, int, float, float, int, float, ulong> AnimPlay;
    public delegate* unmanaged<ulong, float, void> AnimStop;      // (handle, fadeOutSeconds)
    public delegate* unmanaged<ulong, float, void> AnimSetRate;   // (handle, rate)
    // 戻り値=playing。stale ハンドルは 0(out は書かれない)。
    public delegate* unmanaged<ulong, float*, float*, int*, float*, int> AnimGetStatus; // (handle, outTime, outRate, outFading, outBlendParameter[v47])
    // ClipMarker イベントの pull(直近評価=前フレーム PreRender の AnimEventRecord を SoA で受ける)。
    // (handle, outMarkerHashes, outClipTimes, outWeights, capacity) → 実個数(超過分は切り捨て)。
    public delegate* unmanaged<ulong, ulong*, float*, float*, int, int> AnimPollEvents;
    // キャラクター(CharacterVirtual。Docs/Design/CharacterPhysics.md)。エンジンは移動のロジックを持たない。未結線は 0。
    public delegate* unmanaged<ulong, float, float, float, int> CharacterSetVelocity;    // (entity, vx, vy, vz)。保持・次の固定ステップから
    public delegate* unmanaged<ulong, float*, int*, int> CharacterGetState;              // (entity, out12, outGroundState)
    public delegate* unmanaged<ulong, int*, int> CharacterGetGroundState;                 // (entity, outState)。戻り=結線有無
    // 可視性(Docs/Design/EntityVisibility.md)。永続 Visible の読み書き+階層合成値の読み。戻り=entity 有効。
    public delegate* unmanaged<ulong, int, int> SetEntityVisible;                          // (entity, visible)
    public delegate* unmanaged<ulong, int*, int*, int> GetEntityVisibility;                // (entity, outVisible, outVisibleInHierarchy)
    // 入力: マッピングコンテキストを名前で積み降ろし(name, active)。戻り=名前が見つかったか(未結線=0)
    public delegate* unmanaged<int, byte*, int, int> InputSetContextActive; // (player, name, active)
    public delegate* unmanaged<int, ulong, ulong, int, int> InputSetContextActiveById; // (player, guidLow, guidHigh, active)
    // コンポーネント個体(v20)
    public delegate* unmanaged<ulong, uint, ulong> FindComponent;       // (entity, typeId) → その型(多相)の最初の 1 個の serial(0=無し)
    public delegate* unmanaged<ulong, ulong, uint> GetComponentTypeId;  // (entity, serial) → 実型 TypeId(0=もう付いていない)
    public delegate* unmanaged<ulong, ulong, int> RemoveComponent;      // (entity, serial) 個体を外す(遅延破棄)
    // カメラ(v21)。view=WorldCameraAttachment の View 番号(0=メイン)。戻り=View が存在したか(未結線=0)。
    public delegate* unmanaged<int, ulong, float, int, int> CameraSetTarget;   // (view, entity, blendSeconds, curve)
    public delegate* unmanaged<int, float, int, int> CameraClearTarget;        // (view, blendSeconds, curve)
    public delegate* unmanaged<int, int> CameraCut;                            // (view)
    // プレイヤー開始地点(v22)。マーカを引くだけで、湧かすのは呼び出し側(C#)。
    // (playerIndex, outEntity, outPos[3], outRot[4](xyzw)) → 見つかったか
    public delegate* unmanaged<int, ulong*, float*, float*, int> FindPlayerStart;
    // v23: エフェクトの Input 上書き(entity, nameHash, x, y, z, w)→ EffectComponent があったか。
    // (entity, nameHash, kind 0 float / 1 int / 2 uint / 3 bool, x, y, z, w = 値のビット列)
    public delegate* unmanaged<ulong, uint, uint, uint, uint, uint, uint, int> EffectSetInput;
    // v24: ゲームフレームワーク(Docs/Design/GameFramework.md)。Possess が Body 単位で入力を結線する口など。
    public delegate* unmanaged<ulong, int, int> InputBindEntity;       // (entity, player) → -1 失敗 / 0 入力無し / 1 結線
    public delegate* unmanaged<ulong, int> InputUnbindEntity;          // (entity) → 結線があったか(破棄済みでも通る)
    public delegate* unmanaged<ulong, int> IsEntityAlive;              // 破棄要求中は同期点まで生存扱い
    public delegate* unmanaged<ulong, uint, ulong> FindComponentInSubtree; // (entity, typeId) → 自分→子孫で最初に持つ entity
    // v26: アセット参照の値。hard 参照(無印マーカー型のフィールド)の自動ロード + ピンと、カーブ資産の評価。
    public delegate* unmanaged<ulong, ulong, ulong*, int, int> SetScriptHardRefs;      // (entity, anchorSerial, guid 組[low,high]×n, n) → アンカーがあったか
    public delegate* unmanaged<ulong, ulong, uint, float, float*, int, int> CurveEvaluate; // (low, high, typeId, 秒, out[], n) → 1 評価 / 0 未ロード / -1 型違い
    // v27: ScriptData(Docs/Design/ScriptData.md §4)。Ready の資産の型名と値(ZTFS)を受け取り、C# がインスタンスを作る。
    public delegate* unmanaged<ulong, ulong, int*, int*, int> ScriptDataGetInfo;          // (low, high, outTypeNameLen, outValuesLen) → Ready か
    public delegate* unmanaged<ulong, ulong, byte*, int, byte*, int, int> ScriptDataCopy;  // (low, high, typeName, cap, values, cap) → 写したか
    // v28: ゲームフレームワーク v1(Docs/Design/GameFramework.md §2・§5)。
    // (outChoices[3] = 起動時の指定・レベル・プロジェクトの指定 [0 継承 / 1 指定 / 2 構成なし], outGuids[6] = 各層の Experience の
    //  low/high, rulesUtf8, cap) → 型名のバイト数(-1 = 設定なし)。v29 で指定を追加。
    public delegate* unmanaged<byte*, ulong*, byte*, int, int> GetGameSettings;
    // (playerIndex, outEntities, outPos[3n], outRot[4n], outPlayerIndices, capacity) → 実個数
    public delegate* unmanaged<int, ulong*, float*, float*, int*, int, int> CollectPlayerStarts;
    // v29: active world のゲーム用シミュレーションの門(GameFramework.md §4)。(open 0/1)
    public delegate* unmanaged<int, void> SetGameplayOpen;
    // v31: Material Parameter Collection(Docs/Design/MaterialParameterCollection.md)。名前で値を読み書き。
    // 戻り 1 = 成功 / 0 = 未ロード(要求済み)/ -1 = パラメータ名が無い。
    public delegate* unmanaged<ulong, ulong, byte*, float, int> MaterialCollectionSetScalar;                      // (low, high, nameUtf8, value)
    public delegate* unmanaged<ulong, ulong, byte*, float, float, float, float, int> MaterialCollectionSetVector; // (low, high, nameUtf8, x, y, z, w)
    public delegate* unmanaged<ulong, ulong, byte*, float*, int> MaterialCollectionGet;                          // (low, high, nameUtf8, out[4])
    // v32: 物理クエリ(Docs/Design/CollisionChannels.md のフィルタ)。outHit = float[7](位置 xyz / 法線 xyz / fraction)、
    // outEntity = 結線元 Entity(不明 0)、outObjectChannel = 相手の種別。戻り 1 ヒット / 0 ミス / -1 物理(クエリ層)なし。
    public delegate* unmanaged<float*, float*, float, int, uint, float*, ulong*, int*, int> PhysicsCastRay;                     // (origin, dir, maxDist, traceChannel, objectMask, outHit, outEntity, outChannel)
    public delegate* unmanaged<float*, float*, float, uint, int, uint, float*, ulong*, int*, int> QueryCastRay;                 // (origin, dir, maxDist, layerMask, traceChannel, objectMask, outHit, outEntity, outChannel)
    public delegate* unmanaged<float*, float*, float*, float*, float, uint, int, uint, float*, ulong*, int*, int> QueryCastBox; // (halfExtents, pos, rot xyzw, dir, maxDist, layerMask, traceChannel, objectMask, outHit, outEntity, outChannel)
    // v33: Dynamic Material Instance(Docs/Design/DynamicMaterialInstance.md)。戻り値の意味は C++ ScriptNativeApi のコメント。
    public delegate* unmanaged<ulong, ulong, ulong*, ulong*, int> MaterialDynamicCreate;                       // (parentLow, parentHigh, outLow, outHigh)
    public delegate* unmanaged<ulong, ulong, ulong*, ulong*, int> MaterialDynamicGetParent;                    // (low, high, outLow, outHigh)
    public delegate* unmanaged<ulong, ulong, byte*, float, int> MaterialDynamicSetScalar;                      // (low, high, nameUtf8, value)
    public delegate* unmanaged<ulong, ulong, byte*, float, float, float, float, int> MaterialDynamicSetVector; // (low, high, nameUtf8, r, g, b, a)
    public delegate* unmanaged<ulong, ulong, byte*, ulong, ulong, int> MaterialDynamicSetTexture;             // (low, high, nameUtf8, texLow, texHigh)
    public delegate* unmanaged<ulong, ulong, byte*, float*, int> MaterialDynamicGetScalar;                     // (low, high, nameUtf8, out)
    public delegate* unmanaged<ulong, ulong, byte*, float*, int> MaterialDynamicGetVector;                     // (low, high, nameUtf8, out[4])
    public delegate* unmanaged<ulong, ulong, byte*, ulong*, ulong*, int> MaterialDynamicGetTexture;           // (low, high, nameUtf8, outLow, outHigh)
    public delegate* unmanaged<ulong, ulong, int> MaterialDynamicClear;                                       // (low, high)
    public delegate* unmanaged<ulong, ulong, ulong, ulong, int> MaterialDynamicCopy;                          // (dstLow, dstHigh, srcLow, srcHigh)
    public delegate* unmanaged<ulong, ulong, ulong, ulong, ulong, ulong, float, int> MaterialDynamicInterpolate; // (dst, a, b, alpha)
    public delegate* unmanaged<ulong, ulong, int, ulong, ulong, int> MeshSetMaterial;                         // (entity, serial, index, low, high)
    public delegate* unmanaged<ulong, ulong, int, ulong*, ulong*, int> MeshGetMaterial;                       // (entity, serial, index, outLow, outHigh)
    public delegate* unmanaged<ulong, ulong, int> MeshGetNumMaterials;                                        // (entity, serial)
    // v34: 検証ループ(Docs/Design/GameVerificationLoop.md)。
    public delegate* unmanaged<ulong> GetGameSeed;                              // active world の起動構成の seed(無ければ 0)
    public delegate* unmanaged<ulong*, int, int> CollectEntities;               // (out, capacity) → 実個数
    public delegate* unmanaged<ulong, byte*, ulong*, int> GetEntityStableKey;   // (entity, outKind 0=Spawned/1=Level, outValue) → 1 あり / 0 無し
    public delegate* unmanaged<ulong> GetSpawnSerial;                           // 実行時生成の通し番号の現在値
    public delegate* unmanaged<int, byte*, float, float, float, uint, uint, int, int> InputInject; // (player, nameUtf8, x, y, z, delayTicks, holdTicks, pressedEvent) → 1 注入 / 0 無い
    public delegate* unmanaged<ulong, int, byte*, byte*, void> RuntimeOperationReply; // (requestId, ok, resultJsonUtf8, errorUtf8)
    public delegate* unmanaged<ulong, byte*, int, int> GetEntityName;           // (entity, outUtf8, capacity) → バイト数(-1 = 無い)
    // v35: ブレンドスペース(Docs/Design/AnimBlendSpace.md §5)。
    public delegate* unmanaged<ulong, ulong, ulong, float, int, float, float, int, ulong> AnimPlayBlendSpace; // (entity, low, high, parameter, loop, rate, fade, priority) → handle
    public delegate* unmanaged<ulong, float, void> AnimSetBlendParameter;                                     // (handle, value)
    // v36: ユーザー設定(Docs/Design/UserSettings.md §4)。
    public delegate* unmanaged<byte*, byte*, int> SetCVar;          // (nameUtf8, valueUtf8) → 1 設定 / 0 より強い設定元で固定 / -1 無い(設定元 UserSettings)
    public delegate* unmanaged<byte*, int> GetCVarSetBy;            // (nameUtf8) → 設定元(-1 無い / 0 Constructor / 1 Config / 2 UserSettings / 3 CommandLine / 4 Console)
    public delegate* unmanaged<int, int, int, int> SetWindowMode;   // (mode 0=Windowed 1=Borderless, width, height) → 1 変えた / 0 できない
    // v37: 画面フェード(暗転 / 暗転明け)とカメラの見え方の先読み(VideoMemoryBudget.md §8.2 段階 5)。
    public delegate* unmanaged<int, float, int> ScreenFadeOut;                  // (view, seconds) → 結線あり
    public delegate* unmanaged<int, float, int, float, int> ScreenFadeIn;       // (view, seconds, waitForTextures, maxWaitSeconds) → 結線あり
    public delegate* unmanaged<int, float*, int*, int> ScreenGetFade;           // (view, outAlpha, outPhase) → 結線あり
    public delegate* unmanaged<int, ulong, float, uint> CameraPrefetchTarget;   // (view, entity, maxWaitSeconds) → チケット(0 = 出せない)
    public delegate* unmanaged<uint, int> CameraGetPrefetchState;               // (ticket) → CameraPrefetchState
    public delegate* unmanaged<uint, void> CameraCancelPrefetch;                // (ticket)
    // v39: ナビゲーション(Docs/Design/Navigation.md N3)。agent = 歩く人の種類の番号(0 = 既定)。
    public delegate* unmanaged<float*, float*, uint, float*, int, int*, int> NavFindPath; // (start, end, agent, outPoints, capacity, outCount) → 状態 / -1
    public delegate* unmanaged<float*, uint, float*, int> NavFindNearestPoint;           // (point, agent, out) → 1 / 0 / -1
    public delegate* unmanaged<float*, float*, uint, float*, int> NavRaycast;             // (start, end, agent, outHit[4]) → 1 / 0 / -1 / -2
    public delegate* unmanaged<byte*, int> NavFindAgentType;                             // (name) → 番号 / -1
    public delegate* unmanaged<int> NavRebuild;                                          // → 1 / 0 / -1
    // v40: キャラクターの瞬間移動・ワールドの重力。
    public delegate* unmanaged<ulong, float, float, float, int> CharacterTeleport;       // (entity, x, y, z)
    public delegate* unmanaged<float*, int> PhysicsGetGravity;                           // (outXyz)
    // v41: World の識別(C++ World::RuntimeId。0 = 無い)と World を最初に受けるデバッグ描画(Docs/Design/DebugDraw.md)。
    public delegate* unmanaged<ulong> GetActiveWorld;                                    // スクリプトが今動いている World
    public delegate* unmanaged<ulong, ulong> GetEntityWorld;                             // (entity) → 居る World(0 = どこにも居ない)
    // (world, shape 0 Line / 1 Sphere / 2 Box / 3 Arrow, params, rgba[4], seconds, depthTest)
    // → 1 積んだ / 0 その World に描画シーンが無い(捨てた)/ -1 知らない World・形
    public delegate* unmanaged<ulong, int, float*, float*, float, int, int> DebugDraw;
    // v42: Entity 階層を合成したワールドの位置・回転。戻り=entity 有効。
    public delegate* unmanaged<ulong, float*, float*, int> EntityGetWorldTransform; // (entity, outPos[3], outRot[4])
    // v43: 剛体(solid)の物理の姿勢(Transform の補間値ではない)。戻り=結線あり。
    public delegate* unmanaged<ulong, float*, float*, int> RigidBodyGetPose; // (entity, outPos[3], outRot[4])
    // v44: 重なりのイベント(Docs/Design/OverlapEvents.md §4)。固定ステップの C# の最初に引き取る。
    public delegate* unmanaged<OverlapEventNative*, int, int> PhysicsTakeOverlapEvents;        // (out, capacity) → 件数 / -1 = 物理が無い
    public delegate* unmanaged<OverlapEventNative*, int, int*, int> PhysicsCollectOverlaps;    // (out, capacity, outTotal) → 書いた件数
    // v45: 親 Entity(ルートは 0)と、シミュレーションのボディへの球スイープ(レイと同じフィルタ。SpringArm の遮蔽 probe)。
    public delegate* unmanaged<ulong, ulong*, int> EntityGetParent;                                                        // (entity, outParent) → 1 = entity 有効
    public delegate* unmanaged<float*, float, float*, float, int, uint, float*, ulong*, int*, int> PhysicsCastSphere;     // (origin, radius, dir, maxDist, traceChannel, objectMask, outHit, outEntity, outChannel)
    // v47: ビューが在るか(カメラの添付が作ったビューだけが在る)。
    public delegate* unmanaged<int, int> CameraViewExists; // (view) → 1 = 在る
}

/// <summary>重なりのイベント 1 件(C++ ScriptOverlapEvent とレイアウト完全一致。v44)。</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct OverlapEventNative
{
    public ulong ReceiverEntity;
    public ulong ReceiverComponent;
    public ulong OtherEntity;
    public ulong OtherComponent;
    public byte Begin;
    public byte Initial;
    public byte PassedThrough;
    public byte OtherIsCharacter;
    public byte EndReason;
    public fixed byte Padding[3];
}

/// <summary>起動時の窓の作り方(C++ ScriptBootSettings とレイアウト完全一致。v36)。</summary>
[StructLayout(LayoutKind.Sequential)]
internal struct BootSettings
{
    public int WindowMode; // 0=Windowed 1=Borderless
    public int Width;
    public int Height;
    public int Reserved;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ManagedApiTable
{
    public int InteropVersion;
    public delegate* unmanaged<FrameContext*, void> Update;
    public delegate* unmanaged<float, void> LateUpdate; // TickGroup::PreRender(描画発行直前)
    public delegate* unmanaged<ulong, byte*, byte*, int, ulong, void> OnScriptAttached; // (entity, typeName, ztbsFields, len, anchorSerial)
    public delegate* unmanaged<ulong, byte*, ulong, void> OnScriptDetached;             // (entity, typeName, anchorSerial)
    public delegate* unmanaged<ulong, void> OnEntityDestroyed;
    public delegate* unmanaged<byte*, int> IsScriptType;
    public delegate* unmanaged<byte*, int> LoadGameAssembly;
    public delegate* unmanaged<byte*, int, int> WriteSchemaJson; // (path, includeSelfTest: 1 = テスト用の組み込み型も出す)
    public delegate* unmanaged<int, void> SetPlayMode; // 0=edit(OnUpdate 停止) 1=play。遷移で OnBeginSimulation/OnEndSimulation
    public delegate* unmanaged<void> Shutdown;
    public delegate* unmanaged<void> DumpTasks; // 未完了 ZnTask の一覧ログ(コンソール script.tasks)
    public delegate* unmanaged<void> DumpStats; // スクリプト処理負荷の集計ログ+リセット(script.stats)
    // 二世界 PIE(item 2): editor id → game id の対応表で managed インスタンスを移送する。
    // ScriptComponent は型名アンカーのみで値を持たず、真実は managed の ScriptRecord.Fields(保持済み blob)。
    // よって export 不要=退避 blob から game id で再生成する。native 側が各段の間で active world を切替えるため
    // (editor detach=editor world / game attach=game world)、4 フェーズに分けて世界切替を挟む。
    public delegate* unmanaged<ulong*, int, void> DetachEditorInstances;     // (editorIds, count) 退避+detach
    public delegate* unmanaged<ulong*, ulong*, int, ulong*, ulong*, int, void> AttachGameInstances; // (editorIds, gameIds, count, componentSrc, componentDst, componentCount)
    public delegate* unmanaged<void> DetachGameInstances;                    // game クローンを破棄
    public delegate* unmanaged<void> RestoreEditorInstances;                 // editor を退避 blob から復元

    // ロード成功のたびに増える世代番号(0 = 未ロード)。ホットリロードが実際に起きたことを
    // native / エディタ / テストから観測するための唯一の窓。
    public delegate* unmanaged<int> GetAssemblyGeneration;

    // 固定ステップ。ネイティブのシミュレーション位相(物理)が 1 ステップごとに FixedStep を呼び、
    // SetFixedStepDriven(1) でホスト自前のアキュムレータを止める(刻みを 1 本にする)。
    public delegate* unmanaged<float, void> FixedStep;
    public delegate* unmanaged<int, void> SetFixedStepDriven;

    // デバッガ導線。LaunchDebugger=Debugger.Launch(コンソール script.debugger)、
    // WaitForDebugger=起動直後の attach 待ち(--waitManagedDebugger。ゲームスレッドをブロック)。
    public delegate* unmanaged<void> LaunchDebugger;
    public delegate* unmanaged<int, void> WaitForDebugger;
    // attach バッチ(v20): begin〜end の間に取り付いたスクリプトのライフサイクルを end でまとめて呼ぶ。
    public delegate* unmanaged<void> BeginAttachBatch;
    public delegate* unmanaged<void> EndAttachBatch;
    // v34: ランタイム operation(GameVerificationLoop.md §7.1)。(requestId, nameUtf8, paramsJsonUtf8) → 1 受け付けた / 0 無い名前。
    public delegate* unmanaged<ulong, byte*, byte*, int> RuntimeOperation;
    // v36: ユーザー設定。ConfigureUserSettings(pathUtf8 or null, flags bit0 = エンジンへ反映)は Boot の直後・ゲームのアセンブリの前に 1 回。
    // QueryBootSettings は窓を作る前(1 = 設定の値を使う / 0 = 既定の作り方)。OnMainWindowCreated で実行中の窓の変更を許す。
    public delegate* unmanaged<byte*, int, void> ConfigureUserSettings;
    public delegate* unmanaged<BootSettings*, int> QueryBootSettings;
    public delegate* unmanaged<void> OnMainWindowCreated;
}

/// <summary>native 関数表の保持と、managed から使いやすい形のラッパ。</summary>
internal static unsafe class Native
{
    internal static NativeApiTable Api;

    public static void Log(int level, string message) => Log(level, message, 0, null);

    /// <summary>
    /// ログへ出す。contextEntity / contextLabel = どの物のログか(0 / null = 無し)。native は欄として持ち、本文の前に付けて出す。
    /// </summary>
    public static void Log(int level, string message, ulong contextEntity, string? contextLabel)
    {
        if (Api.Log == null)
        {
            // ホスト無し(managed 単体テスト)。ネイティブのログが無いので標準エラーへ。
            Console.Error.WriteLine(contextEntity != 0 || contextLabel != null
                ? $"[{contextLabel ?? "Entity"} {contextEntity}] {message}"
                : message);
            return;
        }
        int byteCount = Encoding.UTF8.GetByteCount(message);
        Span<byte> buffer = byteCount <= 512 ? stackalloc byte[byteCount + 1] : new byte[byteCount + 1];
        Encoding.UTF8.GetBytes(message, buffer);
        buffer[byteCount] = 0;
        byte[]? label = contextLabel != null ? Encoding.UTF8.GetBytes(contextLabel + "\0") : null;
        fixed (byte* p = buffer)
        fixed (byte* l = label)
        {
            Api.Log(level, p, contextEntity, l);
        }
    }

    public static void LogInfo(string message) => Log(0, message);
    public static void LogWarning(string message) => Log(1, message);
    public static void LogError(string message) => Log(2, message);

    /// <summary>
    /// ホストが関数を渡しているかを確かめる(渡していない = ホストとの取り決めの誤り = 例外。GameplayScriptingModel.md §7.3)。
    /// 呼び方: <c>Native.Require(Native.Api.X != null, "X")</c>。
    /// </summary>
    internal static void Require(bool present, string functionName)
    {
        if (!present)
        {
            throw new InvalidOperationException($"ホストが {functionName} を渡していない(interop の結線漏れ)。");
        }
    }

    internal static string FromUtf8(byte* utf8)
        => utf8 == null ? string.Empty : Marshal.PtrToStringUTF8((nint)utf8) ?? string.Empty;

    /// <summary>エンティティが componentTypeId のコンポーネントを持つか(多相一致)。</summary>
    internal static bool HasComponent(ulong entityId, uint componentTypeId)
        => Api.HasComponent(entityId, componentTypeId) != 0;

    /// <summary>その型(多相一致)の最初の 1 個の serial(無ければ 0)。</summary>
    internal static ulong FindComponent(ulong entityId, uint componentTypeId) => Api.FindComponent(entityId, componentTypeId);

    /// <summary>個体の実型 TypeId(もう付いていなければ 0)。</summary>
    internal static uint GetComponentTypeId(ulong entityId, ulong serial) => serial != 0 ? Api.GetComponentTypeId(entityId, serial) : 0;

    /// <summary>
    /// コンポーネントフィールドの型付き読み(alloc-free)。T のサイズは C++ 側フィールドの実サイズと
    /// 一致必須(不一致・不在は false)。生成アクセサ(NativeComponents.g.cs)から呼ばれる。
    /// 対象は**そのラッパーが指す個体**(<see cref="Component.Serial"/>)。同じ Entity に同型が複数あっても取り違えない。
    /// </summary>
    internal static bool GetField<T>(Component component, uint fieldId, out T value)
        where T : unmanaged
    {
        T local = default;
        bool ok = Api.ComponentGetField(component.Entity.Id, component.NativeTypeId, component.Serial, fieldId, &local, sizeof(T)) != 0;
        value = local;
        return ok;
    }

    /// <summary>コンポーネントフィールドの型付き書き(alloc-free。描画反映は native 側が push)。</summary>
    internal static bool SetField<T>(Component component, uint fieldId, in T value)
        where T : unmanaged
    {
        fixed (T* p = &value)
        {
            return Api.ComponentSetField(component.Entity.Id, component.NativeTypeId, component.Serial, fieldId, p, sizeof(T)) != 0;
        }
    }

    internal static bool GetResourceRef(Component component, uint fieldId, out ResourceRef value)
    {
        ulong low = 0, high = 0;
        bool ok = Api.ComponentGetResourceRef(component.Entity.Id, component.NativeTypeId, component.Serial, fieldId, &low, &high) != 0;
        value = new ResourceRef { Low = low, High = high };
        return ok;
    }

    internal static bool SetResourceRef(Component component, uint fieldId, in ResourceRef value)
        => Api.ComponentSetResourceRef(component.Entity.Id, component.NativeTypeId, component.Serial, fieldId, value.Low, value.High) != 0;

    /// <summary>エンティティの全コンポーネントの実型 TypeId と個体 serial を列挙する(戻り値=実個数。バッファ超過分は書かれない)。</summary>
    internal static int GetComponentTypeIds(ulong entityId, Span<uint> outTypeIds, Span<ulong> outSerials)
    {
        int capacity = outTypeIds.Length < outSerials.Length ? outTypeIds.Length : outSerials.Length;
        fixed (uint* p = outTypeIds)
        fixed (ulong* q = outSerials)
        {
            return Api.GetComponentTypeIds(entityId, p, q, capacity);
        }
    }

    /// <summary>per-script プロファイルゾーン開始(alloc-free。呼び出し側が IsProfilerActive をキャッシュ済み)。</summary>
    internal static void ProfileScriptBegin(string name)
    {
        int byteCount = Encoding.UTF8.GetByteCount(name);
        Span<byte> buffer = byteCount <= 256 ? stackalloc byte[byteCount] : new byte[byteCount];
        Encoding.UTF8.GetBytes(name, buffer);
        fixed (byte* p = buffer)
        {
            Api.ProfileScriptBegin(p, byteCount);
        }
    }

    internal static void ProfileScriptEnd() => Api.ProfileScriptEnd();

    /// <summary>UTF-8 null 終端の一時バッファで native を呼ぶヘルパ(低頻度 API 用)。</summary>
    internal static TResult WithUtf8<TResult>(string text, Func<nint, TResult> call)
    {
        int byteCount = Encoding.UTF8.GetByteCount(text);
        Span<byte> buffer = byteCount <= 512 ? stackalloc byte[byteCount + 1] : new byte[byteCount + 1];
        Encoding.UTF8.GetBytes(text, buffer);
        buffer[byteCount] = 0;
        fixed (byte* p = buffer)
        {
            return call((nint)p);
        }
    }
}
