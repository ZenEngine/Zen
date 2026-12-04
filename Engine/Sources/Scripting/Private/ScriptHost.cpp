#include <ZnCore/AssertionMacros.h>
#include <ZnAppCore/PlatformBase/InputReply.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Console/Console.h> // v36: setCVar / getCVarSetBy(ユーザー設定)
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResCurve.h>
#include <ZnEngine/Assets/ResMaterialParameterCollection.h> // v31: materialCollection* // curveEvaluate(v26)
#include <ZnEngine/Assets/ResMaterial.h>      // v33: materialDynamic*(Dynamic Material Instance)
#include <ZnEngine/Assets/ResStaticMesh.h>    // v33: meshGetMaterial(既定マテリアル)
#include <ZnEngine/Assets/ResSkinnedMesh.h>   // v33: 同上
#include <ZnEngine/Components/MeshComponent.h>        // v33: mesh*Material*
#include <ZnEngine/Components/StaticMeshComponent.h>  // v33
#include <ZnEngine/Components/SkinnedMeshComponent.h> // v33
#include <ZnEngine/Assets/ResScriptData.h> // scriptDataGetInfo / scriptDataCopy(v27)
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/EffectComponent.h> // effectSetInput(v25)
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnNavigationIntegration/WorldNavigation.h>     // v39: ナビゲーション(Docs/Design/Navigation.md N3)
#include <ZnEngine/Camera/WorldCameraAttachment.h> // カメラ(CameraDirector)native api
#include <ZnEngine/ViewPresentation.h>           // 画面フェード + 見え方の先読み(v37)
#include <ZnEngine/Entity/ComponentFieldAccess.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Debug/WorldDebugDraw.h> // v41: World を最初に受けるデバッグ描画
#include <ZnEngine/Gameplay/PlayerStart.h> // プレイヤー開始地点の検索(native api)
#include <ZnEngine/Gameplay/WorldGameSettings.h> // 起動構成(native api v28)
#include <ZnEngine/Gameplay/WorldGameplayGate.h> // ゲーム用シミュレーションの門(native api v29)
#include <ZnEngine/Gameplay/WorldGameClock.h>    // ゲーム時計(FrameContext v30: デバッグ Pause/Step)
#include <ZnEngine/Input/WorldInputAttachment.h> // Possess の入力の割り当て(native api v24。調停者 = Input.md)
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnCore/Windows/WindowsWrapper.h>

#include <ZnCore/Misc/ThirdPartyWarnings.h>
ZEN_THIRD_PARTY_INCLUDES_START
#include <nethost.h>
#include <hostfxr.h>
#include <coreclr_delegates.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <cstdint>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <unordered_map>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogScripting, Info, All);

		/**
		* C++⇔C# の関数ポインタ表(interop 契約)。**C# 側 ZenManaged/Interop.cs の struct とレイアウト完全一致**
		* (順序・型を変えたら両方直し、kScriptInteropVersion を上げること)。文字列は UTF-8・null 終端、
		* 呼び出しは log を除いて全てゲームスレッド(log はどのスレッドからでもよい)。ズレは Boot 時の version 照合で検出して安全に失敗する。
		*/
		constexpr int32_t kScriptInteropVersion{ 46 }; // v46: main の v41(World の識別 + DebugDraw)とこのブランチの v42〜v45 を合わせた版(並び = v41 → v42 → … → v45)
		// v45: 親 Entity(entityGetParent)と球スイープ(physicsCastSphere。SpringArm の probe)
		// v44: 重なりのイベント(physicsTakeOverlapEvents / physicsCollectOverlaps)
		// v41: World の識別(WorldContext)と World を最初に受けるデバッグ描画(DebugDraw.md)
		// v40: キャラクターの速度を 3 成分で・状態の読み・テレポート・重力(歩行は C# へ。CharacterPhysics.md)
		// v37: 画面フェード + カメラの見え方の先読み(screenFade* / cameraPrefetch*。VideoMemoryBudget.md §8.2 段階 5)
		// v36: ユーザー設定(setCVar / getCVarSetBy / setWindowMode・configureUserSettings / queryBootSettings / onMainWindowCreated。UserSettings.md §4)
		// v35: ブレンドスペースの再生(animPlayBlendSpace / animSetBlendParameter。AnimBlendSpace.md §5)
		// v34: simulation tick(FrameContext.tick)+ getGameSeed / collectEntities / getEntityStableKey(GameVerificationLoop.md)

		/**
		* 毎フレーム managed へ一括で渡すフレーム文脈(時間+入力スナップショット)。C# 側 FrameContext と
		* レイアウト完全一致。スクリプトの入力読みは managed 内のこのコピー読み=境界横断ゼロ。
		* keys の index は zen::Key の値(InputTypes.h。Count < 256 前提)。
		*/
		struct ScriptFrameContext final
		{
			float deltaSeconds;
			float totalSeconds;
			uint64_t frameNumber;
			float mouseX;
			float mouseY;
			float wheelDelta;      // このフレームの累積(update 後にリセット)
			uint32_t mouseButtons; // bit = MouseButton の値
			uint8_t keys[32];      // 256bit のキー押下状態
			// アクション入力(InputSystem のスナップショット。未接続=count 0)。ポインタは
			// update 呼び出しの間だけ有効(managed 側は BeginFrame でコピーする契約)。
			int32_t actionCount;
			// v30: デバッグ Pause/Step(Docs/Design/PlayPause.md)。advancing = このフレームでゲームを進めるか
			// (0 = 止まったフレーム。managed は止める入口を呼ばない)。pauseRequested = Pause 要求(予約を含む)。
			// 門が開いた瞬間に予約を実効へ切り替える判定(§5)に使う。
			uint8_t advancing;
			uint8_t pauseRequested;
			uint16_t padding0;
			// v34: 完了した simulation tick 数(WorldGameClock::Tick。Docs/Design/GameVerificationLoop.md §3)。
			// 進めるフレームの Update 中は「いま tick+1 番目を進めている」。時計の無い World は 0。
			uint64_t tick;
			const ScriptHost::ScriptActionState* actions;
		};
		static_assert(sizeof(ScriptFrameContext) == 88);

		/** 重なりのイベント 1 件(C# の OverlapEventNative とレイアウト完全一致。v44。Docs/Design/OverlapEvents.md §4)。 */
		struct ScriptOverlapEvent final
		{
			uint64_t receiverEntity;
			uint64_t receiverComponent; // 受け手の Collider の serial
			uint64_t otherEntity;
			uint64_t otherComponent;    // 相手の Collider / CharacterController の serial
			uint8_t begin;              // 1 = Begin / 0 = End
			uint8_t initial;
			uint8_t passedThrough;
			uint8_t otherIsCharacter;
			uint8_t endReason;          // WorldPhysicsAttachment::OverlapEndReason
			uint8_t padding[3];
		};
		static_assert(sizeof(ScriptOverlapEvent) == 40);

		struct ScriptNativeApi final
		{
			int32_t interopVersion; // kScriptInteropVersion(C# ScriptInterop.Version と一致必須)
			// level: 0=Info / 1=Warning / 2=Error / 3=Error を出して書き切ってから戻る(この後プロセスが落ちる)。どのスレッドからでもよい
			void (*log)(int32_t level, const char* utf8Message);
			// rotation は quaternion (x,y,z,w)。TransformComponent が無いエンティティは 0 を返す。
			int32_t (*getLocalTransform)(uint64_t entityId, float* outPositionXyz, float* outRotationXyzw, float* outScaleXyz);
			int32_t (*setLocalTransform)(uint64_t entityId, const float* positionXyz, const float* rotationXyzw, const float* scaleXyz);
			//--- World 操作。destroy/component 削除は WorldObserver が binding/スクリプトを自動追従させる ---
			uint64_t (*createEntity)(const char* nameUtf8);                              // TransformComponent 付きで生成
			void (*destroyEntity)(uint64_t entityId);
			int32_t (*setParent)(uint64_t childId, uint64_t parentId);                   // parent=0 → ルートへ
			uint64_t (*findEntityByName)(const char* nameUtf8);                          // 0 = 見つからず(深さ優先で最初の一致)
			uint64_t (*addScriptComponent)(uint64_t entityId, const char* typeNameUtf8); // アンカー追加(observer が managed attach)。戻り=アンカーの serial(0=失敗)
			int32_t (*removeScriptComponent)(uint64_t entityId, const char* typeNameUtf8);
			uint64_t (*addComponentByTypeName)(uint64_t entityId, const char* typeNameUtf8); // native component(reflection 経由)。戻り=serial(0=失敗)
			//--- アセット(AssetSystemV2 N3e。ResourceManager 未接続=ヘッドレスでは失敗/Unknown)---
			void (*loadAsset)(uint64_t guidLow, uint64_t guidHigh);        // 非同期ロード依頼(冪等=RequestRoots)
			int32_t (*getAssetState)(uint64_t guidLow, uint64_t guidHigh); // ResourceState(C# ZAssetState と一致)
			//--- コンポーネントフィールドアクセス(reflection 経由の型消去 get/set。C# 側は schema から生成した
			//    型付きアクセサが呼ぶ。id は FNV-1a32=TypeInfo::GetTypeId()/HashReflectedName)。
			//    componentSerial = 個体(ComponentHandle::serial)。0 = その型の最初の 1 個 ---
			int32_t (*hasComponent)(uint64_t entityId, uint32_t componentTypeId);
			int32_t (*componentGetField)(
				uint64_t entityId, uint32_t componentTypeId, uint64_t componentSerial, uint32_t fieldId, void* outValue, int32_t valueSize);
			int32_t (*componentSetField)(
				uint64_t entityId, uint32_t componentTypeId, uint64_t componentSerial, uint32_t fieldId, const void* value, int32_t valueSize);
			// ResourceRef(TResourcePtr)専用(所有ハンドルのため生バイト書き込み禁止=assign フック経由)。
			int32_t (*componentGetAssetRef)(
				uint64_t entityId, uint32_t componentTypeId, uint64_t componentSerial, uint32_t fieldId, uint64_t* outGuidLow, uint64_t* outGuidHigh);
			int32_t (*componentSetAssetRef)(
				uint64_t entityId, uint32_t componentTypeId, uint64_t componentSerial, uint32_t fieldId, uint64_t guidLow, uint64_t guidHigh);
			//--- Prefab spawn(cooked ZPFB を World へ実体化。戻り値=ルート EntityHandle、0=失敗)---
			uint64_t (*spawnPrefab)(uint64_t guidLow, uint64_t guidHigh, uint64_t parentId,
				const float* positionXyz, const float* rotationXyzw, const float* scaleXyz);
			//--- プロファイリング(per-script の Tracy/PIX ゾーン。無効ビルドは isProfilerActive=0 で
			//    managed 側が呼び出し自体を省く)---
			int32_t (*isProfilerActive)();
			void (*profileScriptBegin)(const char* nameUtf8, int32_t nameLength);
			void (*profileScriptEnd)();
			//--- 統一 GetComponents(): エンティティの全コンポーネントの実型 TypeId と個体 serial を列挙(戻り値=実個数)---
			int32_t (*getComponentTypeIds)(uint64_t entityId, uint32_t* outTypeIds, uint64_t* outSerials, int32_t capacity);
			//--- アニメーション再生(AnimationModel.md §2-3 Controller 契約。WorldAnimationAttachment へ委譲)---
			// handle = 世代付き slot_map key の raw(0=無効)。コマンドはハンドル即返し・適用は Gather
			// (PreRender)=§2-12 の位相どおり。clip は ResourceId(guid)で渡し、解決/Prefetch は Gather 側。
			uint64_t (*animPlay)(uint64_t entityId, uint64_t clipGuidLow, uint64_t clipGuidHigh,
				int32_t loop, float rate, float fade, int32_t priority, float startTime);
			void (*animStop)(uint64_t handleRaw, float fadeOutSeconds);
			void (*animSetRate)(uint64_t handleRaw, float rate);
			// 戻り値=playing。stale ハンドルは 0(out は既定値のまま触らない)。
			int32_t (*animGetStatus)(uint64_t handleRaw, float* outTime, float* outRate, int32_t* outFading);
			// ClipMarker イベントの pull(§3-6 Dispatcher)。直近評価(前フレーム PreRender)の
			// AnimEventRecord を SoA で書き、実個数を返す(capacity 超過分は切り捨て)。stale=0。
			// 消費は C# Update 位相=「評価→確定位相で配送」(ギズモ/物理書き戻しと同じ流儀)。
			int32_t (*animPollEvents)(uint64_t handleRaw,
				uint64_t* outMarkerHashes, float* outClipTimes, float* outWeights, int32_t capacity);
			//--- キャラクター(CharacterVirtual。Docs/Design/CharacterPhysics.md)。エンジンは移動のロジックを持たない:
			//    C# が固定ステップごとに速度(3 成分)を決め、エンジンはその速度で解くだけ。未結線=0。 ---
			int32_t (*characterSetVelocity)(uint64_t entityId, float vx, float vy, float vz); // 次の固定ステップから・次に設定するまで保持
			// out12 = 位置 3・実効速度 3・接地の法線 3・接地相手の速度 3。outGroundState = PhysicsGroundState の値
			int32_t (*characterGetState)(uint64_t entityId, float* out12, int32_t* outGroundState);
			int32_t (*characterGetGroundState)(uint64_t entityId, int32_t* outState); // PhysicsGroundState の値
			//--- 可視性(Docs/Design/EntityVisibility.md)。永続 Visible の読み書きと階層合成値の読み。
			//    EditorHidden(エディタの一時非表示)は公開しない。戻り=entity 有効(0=無効 id)。 ---
			int32_t (*setEntityVisible)(uint64_t entityId, int32_t visible);
			int32_t (*getEntityVisibility)(uint64_t entityId, int32_t* outVisible, int32_t* outVisibleInHierarchy);
			//--- 入力(Docs/Design/Input.md)。評価とバインド定義は C++(InputSystem+Input.json)、C# は
			//    アクションを読む(FrameContext のスナップショット)+コンテキストを名前で積み降ろしするだけ。
			//    戻り=名前が見つかったか(未結線=0)。 ---
			int32_t (*inputSetContextActive)(int32_t playerIndex, const char* nameUtf8, int32_t active);
			int32_t (*inputSetContextActiveById)(int32_t playerIndex, uint64_t guidLow, uint64_t guidHigh, int32_t active);
			//--- コンポーネント個体(v20)---
			uint64_t (*findComponent)(uint64_t entityId, uint32_t componentTypeId);       // その型(多相)の最初の 1 個の serial(0=無し)
			uint32_t (*getComponentTypeId)(uint64_t entityId, uint64_t componentSerial);  // 個体の実型 TypeId(0=もう付いていない)
			int32_t (*removeComponent)(uint64_t entityId, uint64_t componentSerial);      // 個体を外す(遅延破棄。native もスクリプトのアンカーも)
			//--- カメラ(v21。Docs/Design/CameraModel.md §12: 本体は薄い Director、Rig/選択器は上位)。
			//    view = WorldCameraAttachment の View 番号(0=メイン)。C# は「どれを映すか」を指示するだけで、
			//    ブレンド・不連続・source 消失の扱いは Director の契約。戻り=View が存在したか(未結線=0)。 ---
			int32_t (*cameraSetTarget)(int32_t view, uint64_t entityId, float blendSeconds, int32_t curve); // curve=CameraBlendCurve
			int32_t (*cameraClearTarget)(int32_t view, float blendSeconds, int32_t curve);               // 自動選択へ戻す
			int32_t (*cameraCut)(int32_t view);                                                          // 明示の不連続
			//--- プレイヤー開始地点(v22。PlayerStartComponent = 位置と番号だけのマーカで、engine は
			//    そこへ**何も湧かさない**)。湧かすのは C# 側の責務で、ここは「どこから始めるか」を引くだけ。
			//    playerIndex = -1(kAnyPlayerStartIndex)は番号を問わない。戻り=見つかったか。 ---
			int32_t (*findPlayerStart)(int32_t playerIndex, uint64_t* outEntityId,
				float* outPositionXyz, float* outRotationXyzw);
			//--- エフェクト(v23。EffectSystem.md §7)。Input の上書き = ゲーム → Effect の唯一の口。
			//    nameHash = Input 名の FNV-1a 32(C# がキャッシュして渡す)。戻り=EffectComponent があったか。 ---
			// kind = EffectInputKind(0 float / 1 int / 2 uint / 3 bool)。x..w は値のビット列(float は bit_cast、整数はそのまま)。
			int32_t (*effectSetInput)(uint64_t entityId, uint32_t nameHash, uint32_t kind, uint32_t x, uint32_t y, uint32_t z, uint32_t w);
			//--- ゲームフレームワーク(v24。Docs/Design/GameFramework.md)。Possess が Body 単位で入力を結線する口と、
			//    Body の消失検出・Body 内のカメラ探索。操作権の判断(誰がどの Body か)は C# GameSession が持つ。 ---
			int32_t (*inputBindEntity)(uint64_t entityId, int32_t playerIndex); // InputBindResult(-1 失敗 / 0 入力無し / 1 結線)
			int32_t (*inputUnbindEntity)(uint64_t entityId);                    // 結線があったか(破棄済みでも通る)
			int32_t (*isEntityAlive)(uint64_t entityId);                        // 破棄要求中は同期点まで生存扱い
			uint64_t (*findComponentInSubtree)(uint64_t entityId, uint32_t componentTypeId); // 自分→子孫(深さ優先)で最初に持つ entity(0=無し)
			//--- アセット参照の値(v26)。hard 参照 = 無印マーカー型のフィールド(`ResCurveFloat Curve;`)。
			//    setScriptHardRefs: スクリプト個体(アンカー serial)の hard 参照の全 guid(low,high の組 × count)を渡す
			//    = 自動ロード + ピン(値を適用するたびに差し替え。count 0 で外す)。戻り=アンカーが見つかったか。
			//    curveEvaluate: カーブ資産を秒で評価して out[count] へ書く(count = 型のチャンネル数 1/3/4)。
			//    戻り 1=評価した / 0=未ロード(読み込みを要求済み。out は触らない)/ -1=型違い・チャンネル数違い。 ---
			int32_t (*setScriptHardRefs)(uint64_t entityId, uint64_t anchorSerial, const uint64_t* guidPairs, int32_t count);
			int32_t (*curveEvaluate)(uint64_t guidLow, uint64_t guidHigh, uint32_t typeId, float seconds, float* out, int32_t count);
			//--- ScriptData(v27。Docs/Design/ScriptData.md §4)。C++ は型名と値を渡すだけで、インスタンス化は C#。
			//    getInfo: Ready の ResScriptData の型名 / 値のバイト数(未ロード・型違いは 0)。copy: 呼び出し側のバッファへ写す。 ---
			int32_t (*scriptDataGetInfo)(uint64_t guidLow, uint64_t guidHigh, int32_t* outTypeNameLength, int32_t* outValuesLength);
			int32_t (*scriptDataCopy)(uint64_t guidLow, uint64_t guidHigh, uint8_t* outTypeName, int32_t typeNameCapacity,
				uint8_t* outValues, int32_t valuesCapacity);
			//--- ゲームフレームワーク v1(v28。Docs/Design/GameFramework.md §2・§5)。
			//    getGameSettings: active world の WorldGameSettings(層 3 つ = 起動時の指定・レベル・プロジェクトの指定
			//      [ExperienceChoice の数値] と Experience の Guid)と、プロジェクトの既定の GameRules の型名。
			//      戻り = 型名のバイト数(-1 = 設定が無い World)。v29 で指定を追加。
			//    collectPlayerStarts: 有効な開始地点(番号の突き合わせ済み)を entity・位置・回転・受け入れ番号で返す。戻り = 実個数。 ---
			int32_t (*getGameSettings)(uint8_t* outChoices, uint64_t* outExperienceGuids, uint8_t* outRulesUtf8, int32_t rulesCapacity);
			int32_t (*collectPlayerStarts)(int32_t playerIndex, uint64_t* outEntities, float* outPositionsXyz,
				float* outRotationsXyzw, int32_t* outPlayerIndices, int32_t capacity);
			//--- v29: active world のゲーム用シミュレーションの門(WorldGameplayGate。GameFramework.md §4)を開閉する。
			//    GameSession が起動中は閉じ、準備完了で開く。門の無い World では何もしない。 ---
			void (*setGameplayOpen)(int32_t open);
			//--- v31: Material Parameter Collection(Docs/Design/MaterialParameterCollection.md)。名前で値を読み書きする。
			//    戻り 1 = 成功 / 0 = 資産が未ロード(読み込みを要求済み)/ -1 = パラメータ名が無い。値は次フレームの描画から効く。 ---
			int32_t (*materialCollectionSetScalar)(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float value);
			int32_t (*materialCollectionSetVector)(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float x, float y, float z, float w);
			int32_t (*materialCollectionGet)(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float* outXyzw);
			//--- v32: 物理クエリ(Docs/Design/CollisionChannels.md §0 のフィルタ)。全てゲームスレッド。
			//    outHit = float[7](位置 xyz / 法線 xyz / fraction)、outEntity = 当たったボディの結線元 Entity(不明 = 0)、
			//    outObjectChannel = 相手の種別チャネル。戻り 1 = ヒット / 0 = ミス / -1 = 物理(クエリ層)が World に無い。
			//    physicsCastRay: シミュレーションのボディ(WorldPhysicsAttachment)へのレイ。
			//    queryCastRay / queryCastBox: 面の意味論(壁にめり込んだ点から落としても床に当たる)+ 表示 / 非表示のレイヤ(layerMask = 表示 1 /
			//    非表示 2)で、編集中も立っている静的ボディへ(Collision.md §3-8。2026-10-26 までは別のボディ無しクエリ層だった)。 ---
			int32_t (*physicsCastRay)(const float* originXyz, const float* directionXyz, float maxDistance,
				int32_t traceChannel, uint32_t objectTypeMask, float* outHit, uint64_t* outEntity, int32_t* outObjectChannel);
			int32_t (*queryCastRay)(const float* originXyz, const float* directionXyz, float maxDistance, uint32_t layerMask,
				int32_t traceChannel, uint32_t objectTypeMask, float* outHit, uint64_t* outEntity, int32_t* outObjectChannel);
			int32_t (*queryCastBox)(const float* halfExtentsXyz, const float* positionXyz, const float* rotationXyzw,
				const float* directionXyz, float maxDistance, uint32_t layerMask, int32_t traceChannel, uint32_t objectTypeMask,
				float* outHit, uint64_t* outEntity, int32_t* outObjectChannel);
			//--- v33: Dynamic Material Instance(Docs/Design/DynamicMaterialInstance.md。UE の UMaterialInstanceDynamic と同じ API 面)。
			//    materialDynamicCreate: 親(cook 済み ResMaterial。Ready であること)から動的インスタンスを作り合成 Guid を返す。
			//      戻り 1 = 成功 / 0 = 親が未ロード(読み込みを要求済み) / -1 = 親 Guid が無効。
			//    materialDynamicSet*/Get*: 戻り 1 = 成功 / 0 = インスタンスが無い / -1 = パラメータ名が無い(Set* は動的でない資産も -1)。
			//    materialDynamicGetParent: 戻り 1 = 動的インスタンス(out に親)/ 0 = 無い / -1 = 動的でない。
			//    materialDynamicCopy / Interpolate: 戻り 1 = 成功 / 0 = どれかが無い / -1 = 親(グラフ構造)が違う。
			//    mesh*: MeshComponent の slot 上書き(UE の UPrimitiveComponent::SetMaterial/GetMaterial/GetNumMaterials)。
			//      componentSerial = 個体(0 = その Entity の最初の MeshComponent)。meshGetMaterial は上書きが無ければメッシュの既定
			//      マテリアル(ロード済みなら)。戻り 1 = あり / 0 = 無し / -1 = MeshComponent が無い。meshGetNumMaterials は個数(-1 = 無い)。 ---
			int32_t (*materialDynamicCreate)(uint64_t parentLow, uint64_t parentHigh, uint64_t* outLow, uint64_t* outHigh);
			int32_t (*materialDynamicGetParent)(uint64_t guidLow, uint64_t guidHigh, uint64_t* outLow, uint64_t* outHigh);
			int32_t (*materialDynamicSetScalar)(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float value);
			int32_t (*materialDynamicSetVector)(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float r, float g, float b, float a);
			int32_t (*materialDynamicSetTexture)(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, uint64_t textureLow, uint64_t textureHigh);
			int32_t (*materialDynamicGetScalar)(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float* outValue);
			int32_t (*materialDynamicGetVector)(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float* outRgba);
			int32_t (*materialDynamicGetTexture)(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, uint64_t* outLow, uint64_t* outHigh);
			int32_t (*materialDynamicClear)(uint64_t guidLow, uint64_t guidHigh);
			int32_t (*materialDynamicCopy)(uint64_t dstLow, uint64_t dstHigh, uint64_t srcLow, uint64_t srcHigh);
			int32_t (*materialDynamicInterpolate)(uint64_t dstLow, uint64_t dstHigh, uint64_t aLow, uint64_t aHigh, uint64_t bLow, uint64_t bHigh, float alpha);
			int32_t (*meshSetMaterial)(uint64_t entityId, uint64_t componentSerial, int32_t index, uint64_t guidLow, uint64_t guidHigh);
			int32_t (*meshGetMaterial)(uint64_t entityId, uint64_t componentSerial, int32_t index, uint64_t* outLow, uint64_t* outHigh);
			int32_t (*meshGetNumMaterials)(uint64_t entityId, uint64_t componentSerial);
			//--- v34: 検証ループ(Docs/Design/GameVerificationLoop.md)。
			//    getGameSeed: active world の起動構成の seed(WorldGameSettings::seed。無ければ 0)。
			//    collectEntities: active world の全 Entity のハンドルを書き出す(戻り = 実個数。capacity 超過分は書かない)。
			//    getEntityStableKey: 安定キー(outKind 0 = Spawned / 1 = Level、outValue)。戻り 1 = あり / 0 = Entity が無い。
			//    getSpawnSerial: World の実行時生成の通し番号の現在値(ハッシュ対象)。 ---
			uint64_t (*getGameSeed)();
			int32_t (*collectEntities)(uint64_t* outEntities, int32_t capacity);
			int32_t (*getEntityStableKey)(uint64_t entityId, uint8_t* outKind, uint64_t* outValue);
			uint64_t (*getSpawnSerial)();
			//    inputInject: アクション状態の注入(§4)。戻り 1 = 注入 / 0 = プレイヤーかアクションが無い。
			//    runtimeOperationReply: C# のランタイム operation ハンドラの応答(requestId 相関。ok=0 のとき errorUtf8)。
			int32_t (*inputInject)(int32_t playerIndex, const char* nameUtf8, float x, float y, float z, uint32_t delayTicks,
				uint32_t holdTicks, int32_t pressedEvent);
			void (*runtimeOperationReply)(uint64_t requestId, int32_t ok, const char* resultJsonUtf8, const char* errorUtf8);
			//    getEntityName: Entity の名前(UTF-8。戻り = バイト数。capacity 未満なら書く。Entity が無い = -1)。
			int32_t (*getEntityName)(uint64_t entityId, uint8_t* outUtf8, int32_t capacity);
			//--- v35: ブレンドスペース(Docs/Design/AnimBlendSpace.md §5)。animPlay と同じハンドル・priority・フェードの契約。
			//    再生源の資産は ResourceId(guid)で渡し、資産とサンプルのクリップの解決は Gather 側(揃うまで現行再生を維持)。 ---
			uint64_t (*animPlayBlendSpace)(uint64_t entityId, uint64_t blendSpaceGuidLow, uint64_t blendSpaceGuidHigh,
				float parameter, int32_t loop, float rate, float fade, int32_t priority);
			void (*animSetBlendParameter)(uint64_t handleRaw, float value);
			//--- v36: ユーザー設定(Docs/Design/UserSettings.md §4)。CVar の設定元は UserSettings(コマンドライン・コンソールより弱い)。 ---
			int32_t (*setCVar)(const char* nameUtf8, const char* valueUtf8);            // 1 設定 / 0 より強い設定元で固定 / -1 無い
			int32_t (*getCVarSetBy)(const char* nameUtf8);                              // 設定元(CVarSetBy の値)/ -1 無い
			int32_t (*setWindowMode)(int32_t windowMode, int32_t width, int32_t height); // 1 変えた / 0 できない
			//--- v37: 画面フェード(暗転 / 暗転明け)とカメラの見え方の先読み(VideoMemoryBudget.md §8.2 段階 5)。
			//    view = 0 がメイン。戻り = 結線あり(1)/ 無し(0)。先読みは次のショットのカメラ Entity の今の姿勢で要求を出し、
			//    チケットで状態を聞く(0=無 1=待 2=揃 3=失敗混在 4=時間切れ 5=打切。maxWaitSeconds で必ず終端 = 待ち続けない)。 ---
			int32_t (*screenFadeOut)(int32_t view, float seconds);
			int32_t (*screenFadeIn)(int32_t view, float seconds, int32_t waitForTextures, float maxWaitSeconds);
			int32_t (*screenGetFade)(int32_t view, float* outAlpha, int32_t* outPhase); // phase = ScreenFade::Phase
			uint32_t (*cameraPrefetchTarget)(int32_t view, uint64_t entityId, float maxWaitSeconds); // チケット(0 = 出せない)
			int32_t (*cameraGetPrefetchState)(uint32_t ticket);
			void (*cameraCancelPrefetch)(uint32_t ticket);
			//--- v39: ナビゲーション(Docs/Design/Navigation.md N3)。全てゲームスレッド。agent = 歩く人の種類の番号(0 = 既定)。
			//    navFindPath: 戻り = NavQueryStatus(0 届いた / 1 途中まで / 2 始点に面が無い / 3 終点に面が無い / 4 失敗)、
			//      -1 = World にナビが無い。outPointsXyz に角の点(xyz × outCount)。capacity を超える点は捨てる(outCount は全点数)。
			//    navFindNearestPoint: 1 あり / 0 無し / -1 ナビが無い。
			//    navRaycast: outHit = float[4](fraction / 法線 xyz)。1 縁に当たった / 0 届いた / -1 ナビが無い / -2 始点に面が無い。
			//    navFindAgentType: 番号 / -1 無い。navRebuild: 1 全種類成功 / 0 どれか失敗 / -1 ナビが無い。 ---
			int32_t (*navFindPath)(const float* startXyz, const float* endXyz, uint32_t agent, float* outPointsXyz, int32_t capacity,
				int32_t* outCount);
			int32_t (*navFindNearestPoint)(const float* pointXyz, uint32_t agent, float* outXyz);
			int32_t (*navRaycast)(const float* startXyz, const float* endXyz, uint32_t agent, float* outHit);
			int32_t (*navFindAgentType)(const char* nameUtf8);
			int32_t (*navRebuild)();
			//--- v40: キャラクターの瞬間移動・ワールドの重力(標準の歩行が使う)。 ---
			int32_t (*characterTeleport)(uint64_t entityId, float x, float y, float z);
			int32_t (*physicsGetGravity)(float* outXyz);
			//--- v41: World の識別(World::RuntimeId。C# の WorldContext)と World を最初に受けるデバッグ描画。 ---
			uint64_t (*getActiveWorld)();                       // スクリプトが今動いている World(0 = 無い)
			uint64_t (*getEntityWorld)(uint64_t entityId);      // entity が居る World(0 = どこにも居ない)
			// (world, shape 0 Line / 1 Sphere / 2 Box / 3 Arrow, params, rgba[4], seconds, depthTest)
			// → 1 積んだ / 0 その World に描画シーンが無い(捨てた)/ -1 知らない World・形 / 引数が不正
			int32_t (*debugDraw)(uint64_t worldId, int32_t shape, const float* params, const float* rgba, float seconds,
				int32_t depthTest);
			//--- v42: Entity 階層を合成したワールドの位置・回転(ComputeWorldTransform)。物理で動く Entity では固定ステップの間を
			//    補間した値(= 画面に出ている位置。PhysicsDisplayInterpolation.md §3.4)。 ---
			int32_t (*entityGetWorldTransform)(uint64_t entityId, float* outPositionXyz, float* outRotationXyzw);
			//--- v43: 剛体(solid)の**物理の**姿勢 = 最新の固定ステップの結果(Transform の補間値ではない)。結線が無ければ 0。 ---
			int32_t (*rigidBodyGetPose)(uint64_t entityId, float* outPositionXyz, float* outRotationXyzw);
			//--- v44: 重なりのイベント(Docs/Design/OverlapEvents.md §4)。固定ステップの C# の最初に引き取る。
			//    physicsTakeOverlapEvents: 配る前のイベントを先頭から最大 capacity 件引き取る(引き取った分は消える)。戻り = 件数 / -1 = 物理が無い。
			//    physicsCollectOverlaps: 今の持続の集合を Initial の Begin として書く(ホットリロードの配り直し)。outTotal = 全件数。 ---
			int32_t (*physicsTakeOverlapEvents)(ScriptOverlapEvent* out, int32_t capacity);
			int32_t (*physicsCollectOverlaps)(ScriptOverlapEvent* out, int32_t capacity, int32_t* outTotal);
			//--- v45: 親 Entity(無ければ 0)と、シミュレーションのボディへの球スイープ(レイと同じチャネルフィルタ。SpringArm の遮蔽 probe)。 ---
			int32_t (*entityGetParent)(uint64_t entityId, uint64_t* outParentId);
			int32_t (*physicsCastSphere)(const float* originXyz, float radius, const float* directionXyz, float maxDistance,
				int32_t traceChannel, uint32_t objectTypeMask, float* outHit, uint64_t* outEntity, int32_t* outObjectChannel);
		};

		struct ScriptManagedApi final
		{
			int32_t interopVersion;
			void (*update)(const ScriptFrameContext* context);
			void (*lateUpdate)(float deltaSeconds); // TickGroup::PreRender(描画発行直前)
			// anchorSerial = スクリプト個体のアンカー(ScriptComponent)の serial。0 = その型の最初の 1 個(アンカーを持たない呼び出し側)。
			void (*onScriptAttached)(uint64_t entityId, const char* typeNameUtf8, const uint8_t* fields, int32_t fieldsLength, uint64_t anchorSerial);
			void (*onScriptDetached)(uint64_t entityId, const char* typeNameUtf8, uint64_t anchorSerial);
			void (*onEntityDestroyed)(uint64_t entityId);
			int32_t (*isScriptType)(const char* typeNameUtf8);
			int32_t (*loadGameAssembly)(const char* pathUtf8);
			int32_t (*writeSchemaJson)(const char* outPathUtf8, int32_t includeSelfTest); // includeSelfTest: 1 = テスト用の組み込み型(ZenManaged.SelfTest*)も出す
			void (*setPlayMode)(int32_t playing); // 0=edit(OnUpdate 停止) 1=play。遷移で OnEnable/OnDisable
			void (*shutdown)();
			void (*dumpTasks)(); // 未完了 ZnTask の一覧をログする(コンソール script.tasks)
			void (*dumpStats)(); // スクリプト処理負荷の集計をログして リセット(コンソール script.stats)
			// 二世界 PIE(item 2)。editor id → game id の対応表でインスタンスを移送/復元する 4 フェーズ
			// (値の真実は managed の ScriptRecord.Fields=保持済み blob。C++ 側は表を渡し world 切替を各段で挟む)。
			void (*detachEditorInstances)(const uint64_t* editorIds, int32_t count);
			// componentSrc / componentDst = コンポーネント個体(serial)の editor → game の対応(スクリプトの個体と、値の中のコンポーネント参照の写像)。
			void (*attachGameInstances)(const uint64_t* editorIds, const uint64_t* gameIds, int32_t count,
				const uint64_t* componentSrc, const uint64_t* componentDst, int32_t componentCount);
			void (*detachGameInstances)();
			void (*restoreEditorInstances)();
			// ゲームアセンブリのロード成功回数(0=未ロード)。ホットリロードが「実際に起きた」ことを
			// C++ 側から観測する唯一の窓(動き続けているだけでは、watcher 不発と区別できない)。
			int32_t (*getAssemblyGeneration)();
			// 固定ステップ。ネイティブのシミュレーション位相(物理)が 1 ステップごとに fixedStep を呼び、
			// setFixedStepDriven(1) で managed 自前のアキュムレータを止める(刻みを 1 本にする)。
			void (*fixedStep)(float deltaSeconds);
			void (*setFixedStepDriven)(int32_t driven);
			// デバッガ導線。launchDebugger=Debugger.Launch(VS の JIT ダイアログ=コンソール script.debugger)、
			// waitForDebugger=起動直後の attach 待ち(--waitManagedDebugger。ゲームスレッドをブロック)。
			void (*launchDebugger)();
			void (*waitForDebugger)(int32_t timeoutSeconds);
			// attach バッチ(v20)。begin〜end の間に取り付いたスクリプトは、値の適用までで止め、ライフサイクル
			// (OnAddedToWorld / OnEnable)は end でまとめて呼ぶ = 初期化コードに「相手がまだ居ない途中の状態」を見せない。入れ子可。
			void (*beginAttachBatch)();
			void (*endAttachBatch)();
			// v34: ランタイム operation(GameVerificationLoop.md §7.1)。戻り 1 = 受け付けた(応答は runtimeOperationReply)/ 0 = 無い名前。
			int32_t (*runtimeOperation)(uint64_t requestId, const char* nameUtf8, const char* paramsJsonUtf8);
			// v36: ユーザー設定。configureUserSettings は Boot の直後・ゲームアセンブリの前に 1 回(flags bit0 = エンジンへ反映)。
			void (*configureUserSettings)(const char* pathUtf8, int32_t flags);
			int32_t (*queryBootSettings)(ScriptBootSettings* outSettings); // 1 = 設定の値 / 0 = 既定の作り方
			void (*onMainWindowCreated)();
		};

		using ScriptBootFn = int32_t (*)(const ScriptNativeApi* nativeApi, ScriptManagedApi* outManagedApi);
	}

	struct ScriptHost::Impl final
	{
		World& editorWorld;     // 編集世界(sink の添付先・二世界 PIE の巻き戻し先)
		World* activeWorld;     // native api の解決先(edit 中=editor / play 中=game のクローン)
		TickScheduler& tickScheduler;
		ResourceManager* resources{ nullptr }; // 非所有(SetResourceManager 注入。null=アセット API 無効)
		InplaceFunction<void(EntityHandle)> onEntityMutated{};
		ScriptNativeApi nativeApi{};
		ScriptManagedApi managed{};
		TickFunction updateTick{};
		TickFunction lateUpdateTick{};
		float totalSeconds{ 0.0f };
		// アクション入力の供給元(SetActionSnapshotProvider 注入。null=アクション API 無し)。
		ScriptHost::ScriptActionSnapshotFn actionSnapshotFn{ nullptr };
		void* actionSnapshotUser{ nullptr };
		ScriptHost::ScriptActionState actionBuffer[128]{};
		// マッピングコンテキスト切替の届け先(SetInputContextHandler 注入。null=常に 0 を返す)。
		ScriptHost::ScriptInputContextFn inputContextFn{ nullptr };
		void* inputContextUser{ nullptr };
		ScriptHost::ScriptInputContextByIdFn inputContextByIdFn{ nullptr };
		void* inputContextByIdUser{ nullptr };
		// 検証ループ(v34): 入力注入の届け先と、C# のランタイム operation の応答の届け先(合成ルートが結線)。
		ScriptHost::ScriptInputInjectFn inputInjectFn{ nullptr };
		void* inputInjectUser{ nullptr };
		ScriptHost::RuntimeOperationReplyFn runtimeOperationReplyFn{ nullptr };
		void* runtimeOperationReplyUser{ nullptr };
		// ユーザー設定(v36): 実行中の窓の画面モードの変更の届け先(合成ルートが結線)。
		ScriptHost::WindowModeFn windowModeFn{ nullptr };
		void* windowModeUser{ nullptr };
		HMODULE hostfxrModule{ nullptr };
		hostfxr_handle hostContext{ nullptr };
		hostfxr_close_fn hostfxrClose{ nullptr };
		bool running{ false };
		// 二世界 PIE の game world の購読(EnterPlay で付け ExitPlay / Shutdown で外す)。編集世界の購読は sink が持つ。
		std::unique_ptr<WorldObserver> playWorldObserver{};
		World* observedPlayWorld{ nullptr };
		// curveEvaluate の最後に評価できた世代(再ロード中 = 新世代がまだ Ready でない間はこれで評価を続ける)。
		struct CurveCacheEntry final
		{
			TResourcePtr<ResCurveFloat> scalar{};
			TResourcePtr<ResCurveVector> vector{};
			TResourcePtr<ResCurveLinearColor> color{};
		};
		std::unordered_map<Guid, CurveCacheEntry> curveCache{};

		Impl(World& worldRef, TickScheduler& scheduler)
			: editorWorld{ worldRef }, activeWorld{ &worldRef }, tickScheduler{ scheduler } {}
	};

	namespace
	{
		// native api コールバックは素の C 関数ポインタ(ユーザーデータ引数なし)のため、ホスト単一前提で
		// プロセス唯一の Impl を指す(Initialize で設定・Shutdown で解除)。
		ScriptHost::Impl* g_scriptHostImpl{ nullptr };
		std::thread::id g_scriptGameThread{}; // Initialize したスレッド=ゲームスレッド(契約の実行時検証用)

		/**
		* native api の共通入口: ホスト実体の取得+「全境界呼び出しはゲームスレッド」契約の実行時検証。
		* managed 側が将来スレッド化(Task/async)しても、誤スレッドの境界越えをここで即検出する。
		*/
		[[nodiscard]] ScriptHost::Impl* GetImplOnGameThread()
		{
			ScriptHost::Impl* impl{ g_scriptHostImpl };
			if (impl != nullptr)
			{
				ZEN_CHECK(std::this_thread::get_id() == g_scriptGameThread);
			}
			return impl;
		}

		/**
		* スクリプト用の入力状態トラッカー(InputRouter の下流リスナー)。イベントを消費せず状態だけ記録し、
		* 毎フレームの FrameContext へスナップショットされる。InputRouter に Remove が無いため
		* **静的寿命**(他の常駐リスナーと同じ規約。ScriptHost 停止中は読む側がいないだけ)。
		* 注: 先に登録されるため、UI が消費した入力も状態には映る(key-up の取りこぼし=スタック防止を優先)。
		*/
		class ScriptInputState final : public IWindowEventListener
		{
		public:
			void OnWindowResized(PlatformBaseWindow&, uint32_t, uint32_t) override {}
			InputReply OnKey(PlatformBaseWindow&, Key key, bool pressed) override
			{
				const auto index{ static_cast<size_t>(key) };
				if (index < 256)
				{
					if (pressed) { _keys[index / 8] |= static_cast<uint8_t>(1u << (index % 8)); }
					else { _keys[index / 8] &= static_cast<uint8_t>(~(1u << (index % 8))); }
				}
				return InputReply::Unhandled();
			}
			InputReply OnMouseMove(PlatformBaseWindow&, float x, float y) override
			{
				_mouseX = x;
				_mouseY = y;
				return InputReply::Unhandled();
			}
			InputReply OnMouseButton(PlatformBaseWindow&, MouseButton button, bool pressed, KeyModifier) override
			{
				const uint32_t bit{ 1u << static_cast<uint32_t>(button) };
				if (pressed) { _buttons |= bit; } else { _buttons &= ~bit; }
				return InputReply::Unhandled();
			}
			InputReply OnMouseWheel(PlatformBaseWindow&, float, float deltaY) override
			{
				_wheelAccum += deltaY;
				return InputReply::Unhandled();
			}

			/** FrameContext の入力欄を埋める(wheel はフレーム累積=呼び出し後にリセット)。 */
			void Snapshot(ScriptFrameContext& context)
			{
				context.mouseX = _mouseX;
				context.mouseY = _mouseY;
				context.wheelDelta = _wheelAccum;
				context.mouseButtons = _buttons;
				std::memcpy(context.keys, _keys, sizeof(_keys));
				_wheelAccum = 0.0f;
			}

		private:
			uint8_t _keys[32]{};
			float _mouseX{ 0.0f };
			float _mouseY{ 0.0f };
			float _wheelAccum{ 0.0f };
			uint32_t _buttons{ 0 };
		};

		ScriptInputState g_scriptInputState{};

		/**
		* .NET の診断の口を閉じる間だけ DOTNET_EnableDiagnostics=0 を立て、壊すときに元の値へ戻す。
		* runtimeconfig では閉じられず、ランタイムは作られる瞬間にプロセスの環境変数を読むため。
		*/
		class ManagedDiagnosticsOverride final
		{
		public:
			explicit ManagedDiagnosticsOverride(const bool disable)
			{
				if (!disable)
				{
					return;
				}
				// presubmit-allow(no-custom-env-var): .NET ランタイムが決めた変数。ランタイムを載せる間だけ立てて戻す
				const DWORD length{ ::GetEnvironmentVariableW(kName, _previous, static_cast<DWORD>(std::size(_previous))) };
				_hadPrevious = length > 0 && length < std::size(_previous);
				// presubmit-allow(no-custom-env-var): 同上
				_active = ::SetEnvironmentVariableW(kName, L"0") != FALSE;
			}

			~ManagedDiagnosticsOverride()
			{
				if (_active)
				{
					// presubmit-allow(no-custom-env-var): 同上
					(void)::SetEnvironmentVariableW(kName, _hadPrevious ? _previous : nullptr);
				}
			}

			ManagedDiagnosticsOverride(const ManagedDiagnosticsOverride&) = delete;
			ManagedDiagnosticsOverride& operator=(const ManagedDiagnosticsOverride&) = delete;

			/** 閉じる指定が環境変数に載ったか(載らなければ口は開いたまま)。 */
			[[nodiscard]] bool IsActive() const { return _active; }

		private:
			static constexpr const wchar_t* kName{ L"DOTNET_EnableDiagnostics" };
			wchar_t _previous[64]{};
			bool _hadPrevious{ false };
			bool _active{ false };
		};

		void NativeLog(int32_t level, const char* utf8Message)
		{
			const StringView message{ reinterpret_cast<const char8_t*>(utf8Message != nullptr ? utf8Message : "") };
			switch (level)
			{
			case 1:  ZEN_LOG(LogScripting, Warning, u8"{Message}", message); break;
			case 2:  ZEN_LOG(LogScripting, Error, u8"{Message}", message); break;
			case 3:
				ZEN_LOG(LogScripting, Error, u8"{Message}", message);
				Logger::Flush();
				break;
			default: ZEN_LOG(LogScripting, Info, u8"{Message}", message); break;
			}
		}

		int32_t NativeGetLocalTransform(uint64_t entityId, float* outPosition, float* outRotation, float* outScale)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr)
			{
				return 0;
			}
			Entity* entity{ (*impl->activeWorld).GetEntity(EntityHandle{ entityId }) };
			TransformComponent* transform{ entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform == nullptr)
			{
				return 0;
			}
			const Vector3f& t{ transform->GetLocalTranslation() };
			const Quaternion& r{ transform->GetLocalRotation() };
			const Vector3f& s{ transform->GetLocalScale() };
			outPosition[0] = t.GetX(); outPosition[1] = t.GetY(); outPosition[2] = t.GetZ();
			outRotation[0] = r.GetX(); outRotation[1] = r.GetY(); outRotation[2] = r.GetZ(); outRotation[3] = r.GetW();
			outScale[0] = s.GetX(); outScale[1] = s.GetY(); outScale[2] = s.GetZ();
			return 1;
		}

		int32_t NativeEntityGetWorldTransform(uint64_t entityId, float* outPosition, float* outRotation)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || outPosition == nullptr || outRotation == nullptr)
			{
				return 0;
			}
			World& world{ *impl->activeWorld };
			if (world.GetEntity(EntityHandle{ entityId }) == nullptr)
			{
				return 0;
			}
			const WorldTransform transform{ ComputeWorldTransform(world, EntityHandle{ entityId }) }; // 親チェーンを合成したワールド TRS
			outPosition[0] = transform.translation.GetX();
			outPosition[1] = transform.translation.GetY();
			outPosition[2] = transform.translation.GetZ();
			outRotation[0] = transform.rotation.GetX();
			outRotation[1] = transform.rotation.GetY();
			outRotation[2] = transform.rotation.GetZ();
			outRotation[3] = transform.rotation.GetW();
			return 1;
		}

		int32_t NativeSetLocalTransform(uint64_t entityId, const float* position, const float* rotation, const float* scale)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr)
			{
				return 0;
			}
			Entity* entity{ (*impl->activeWorld).GetEntity(EntityHandle{ entityId }) };
			TransformComponent* transform{ entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform == nullptr)
			{
				return 0;
			}
			transform->SetLocalTransform(
				Vector3f{ position[0], position[1], position[2] },
				Quaternion{ rotation[0], rotation[1], rotation[2], rotation[3] },
				Vector3f{ scale[0], scale[1], scale[2] });
			if (impl->onEntityMutated)
			{
				impl->onEntityMutated(EntityHandle{ entityId }); // 描画への push(SyncEntity)は合成ルートが結線
			}
			return 1;
		}

		[[nodiscard]] std::string ToUtf8(StringView view)
		{
			return std::string{ reinterpret_cast<const char*>(view.GetData()), view.Len() };
		}

		//--- アセット(native api)。全てゲームスレッド ---

		void NativeLoadAsset(uint64_t guidLow, uint64_t guidHigh)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || impl->resources == nullptr)
			{
				return;
			}
			const ResourceId id{ Guid{ guidLow, guidHigh } };
			impl->resources->RequestRoots(Span<const ResourceId>{ &id, 1 }); // C# の明示要求=ルート境界。冪等(行ベース)。完了はポーリング観測
		}

		int32_t NativeGetAssetState(uint64_t guidLow, uint64_t guidHigh)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || impl->resources == nullptr)
			{
				return 0; // ResourceState::Unknown
			}
			return static_cast<int32_t>(impl->resources->GetState(ResourceId{ Guid{ guidLow, guidHigh } }));
		}

		int32_t NativeSetScriptHardRefs(uint64_t entityId, uint64_t anchorSerial, const uint64_t* guidPairs, int32_t count)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			Entity* entity{ impl != nullptr ? (*impl->activeWorld).GetEntity(EntityHandle{ entityId }) : nullptr };
			if (entity == nullptr || anchorSerial == 0 || count < 0 || (count > 0 && guidPairs == nullptr))
			{
				return 0;
			}
			ScriptComponent* anchor{ nullptr };
			entity->ForEachComponent([&](EntityComponent& component)
				{
					if (ScriptComponent* script{ Cast<ScriptComponent>(&component) };
						script != nullptr && component.GetComponentHandle().serial == anchorSerial)
					{
						anchor = script;
					}
				});
			if (anchor == nullptr)
			{
				return 0;
			}
			if (count == 0 || impl->resources == nullptr)
			{
				anchor->SetHardResourcePins({});
				return 1;
			}
			std::vector<ResourceId> ids{};
			ids.reserve(static_cast<size_t>(count));
			for (int32_t i = 0; i < count; ++i)
			{
				const Guid guid{ guidPairs[i * 2], guidPairs[i * 2 + 1] };
				if (guid.IsValid())
				{
					ids.push_back(ResourceId{ guid });
				}
			}
			// Load = 自動ロード + ピン(要求ハンドルの生存中)。C++ の TResourcePtr フィールドの代入と同じ位置づけ。
			anchor->SetHardResourcePins(ids.empty() ? ResourceLoadRequestPtr{}
				: impl->resources->Load(Span<const ResourceId>{ ids.data(), ids.size() }));
			return 1;
		}

		template<class TCurve>
		[[nodiscard]] int32_t EvaluateCachedCurve(
			ScriptHost::Impl& impl, const ResourceId& id, TResourcePtr<TCurve>& cached, float seconds, float* out, int32_t count)
		{
			if (TResourcePtr<TCurve> current{ impl.resources->TryGet<TCurve>(id) })
			{
				cached = std::move(current); // 再ロード後は新しい世代 = ライブ反映
			}
			if (!cached)
			{
				impl.resources->RequestRoots(Span<const ResourceId>{ &id, 1 }); // 未ロード: 読み込みを始めて今回は評価しない
				return 0;
			}
			if (static_cast<uint32_t>(count) != cached->ChannelCount())
			{
				return -1;
			}
			for (int32_t c = 0; c < count; ++c)
			{
				out[c] = cached->EvaluateChannel(static_cast<uint32_t>(c), seconds);
			}
			return 1;
		}

		int32_t NativeCurveEvaluate(uint64_t guidLow, uint64_t guidHigh, uint32_t typeId, float seconds, float* out, int32_t count)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			const Guid guid{ guidLow, guidHigh };
			if (impl == nullptr || impl->resources == nullptr || out == nullptr || count <= 0 || !guid.IsValid())
			{
				return 0;
			}
			const ResourceId id{ guid };
			ScriptHost::Impl::CurveCacheEntry& entry{ impl->curveCache[guid] };
			if (typeId == ResCurveFloat::kTypeId.value)
			{
				return EvaluateCachedCurve(*impl, id, entry.scalar, seconds, out, count);
			}
			if (typeId == ResCurveVector::kTypeId.value)
			{
				return EvaluateCachedCurve(*impl, id, entry.vector, seconds, out, count);
			}
			if (typeId == ResCurveLinearColor::kTypeId.value)
			{
				return EvaluateCachedCurve(*impl, id, entry.color, seconds, out, count);
			}
			return -1;
		}

		//--- Material Parameter Collection(native api。MaterialParameterCollection.md)。 ---
		// 資産は ResourceManager から Guid で引く。未ロードなら要求を積んで 0(次フレーム以降に再試行してもらう)。
		// 書き込みは Res の値(CPU 正本)へ = 描画側(MaterialCollectionResidency)が世代差分を次フレームで GPU へ写す。
		// TResourcePtr は const 参照なので書き手だけ const_cast(地形編集 TerrainBrushSubsystem と同じ割り切り)。
		[[nodiscard]] ResMaterialParameterCollection* ResolveMaterialCollection(uint64_t guidLow, uint64_t guidHigh, int32_t& outStatus)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			const Guid guid{ guidLow, guidHigh };
			outStatus = 0;
			if (impl == nullptr || impl->resources == nullptr || !guid.IsValid())
			{
				return nullptr;
			}
			const ResourceId id{ guid };
			const TResourcePtr<ResMaterialParameterCollection> collection{ impl->resources->TryGet<ResMaterialParameterCollection>(id) };
			if (!collection || !collection->IsLoaded())
			{
				impl->resources->RequestRoots(Span<const ResourceId>{ &id, 1 }); // 冪等。完了は次回の呼び出しで観測
				return nullptr;
			}
			outStatus = 1;
			return const_cast<ResMaterialParameterCollection*>(collection.Get());
		}

		int32_t NativeMaterialCollectionSetScalar(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float value)
		{
			int32_t status{ 0 };
			ResMaterialParameterCollection* collection{ ResolveMaterialCollection(guidLow, guidHigh, status) };
			if (collection == nullptr || nameUtf8 == nullptr)
			{
				return status;
			}
			return collection->SetScalar(AsUtf8(nameUtf8), value) ? 1 : -1;
		}

		int32_t NativeMaterialCollectionSetVector(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float x, float y, float z, float w)
		{
			int32_t status{ 0 };
			ResMaterialParameterCollection* collection{ ResolveMaterialCollection(guidLow, guidHigh, status) };
			if (collection == nullptr || nameUtf8 == nullptr)
			{
				return status;
			}
			return collection->SetVector(AsUtf8(nameUtf8), x, y, z, w) ? 1 : -1;
		}

		int32_t NativeMaterialCollectionGet(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float* outXyzw)
		{
			int32_t status{ 0 };
			const ResMaterialParameterCollection* collection{ ResolveMaterialCollection(guidLow, guidHigh, status) };
			if (collection == nullptr || nameUtf8 == nullptr || outXyzw == nullptr)
			{
				return status;
			}
			return collection->GetValue(AsUtf8(nameUtf8), outXyzw) ? 1 : -1;
		}

		//--- Dynamic Material Instance(native api。DynamicMaterialInstance.md)。 ---
		// インスタンスは ResourceManager に procedural 登録した ResMaterial(合成 Guid・行は Ready)。値の書き手は
		// Res の CPU 正本 = 描画側(MaterialBindingCache::SyncDynamicMaterials)が世代差分を次フレームで GPU へ写す。
		// TResourcePtr は const 参照なので書き手だけ const_cast(Material Parameter Collection と同じ割り切り)。
		[[nodiscard]] ResMaterial* ResolveMaterialForWrite(uint64_t guidLow, uint64_t guidHigh)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			const Guid guid{ guidLow, guidHigh };
			if (impl == nullptr || impl->resources == nullptr || !guid.IsValid())
			{
				return nullptr;
			}
			const TResourcePtr<ResMaterial> material{ impl->resources->TryGet<ResMaterial>(ResourceId{ guid }) };
			return const_cast<ResMaterial*>(material.Get());
		}

		int32_t NativeMaterialDynamicCreate(uint64_t parentLow, uint64_t parentHigh, uint64_t* outLow, uint64_t* outHigh)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			const Guid parentGuid{ parentLow, parentHigh };
			if (impl == nullptr || impl->resources == nullptr || outLow == nullptr || outHigh == nullptr || !parentGuid.IsValid())
			{
				return -1;
			}
			const ResourceId parentId{ parentGuid };
			const TResourcePtr<ResMaterial> parent{ impl->resources->TryGet<ResMaterial>(parentId) };
			if (!parent)
			{
				impl->resources->RequestRoots(Span<const ResourceId>{ &parentId, 1 }); // 冪等。次フレームに再試行してもらう
				return 0;
			}
			const TResourcePtr<ResMaterial> instance{
				impl->resources->AddProcedural<ResMaterial>(ResMaterial::CreateDynamicInstance(parent.Get(), Guid::Generate())) };
			*outLow = instance.GetResourceId().low;
			*outHigh = instance.GetResourceId().high;
			return 1;
		}

		int32_t NativeMaterialDynamicGetParent(uint64_t guidLow, uint64_t guidHigh, uint64_t* outLow, uint64_t* outHigh)
		{
			const ResMaterial* material{ ResolveMaterialForWrite(guidLow, guidHigh) };
			if (material == nullptr || outLow == nullptr || outHigh == nullptr)
			{
				return 0;
			}
			if (!material->IsDynamicInstance())
			{
				return -1;
			}
			*outLow = material->DynamicParentId().low;
			*outHigh = material->DynamicParentId().high;
			return 1;
		}

		int32_t NativeMaterialDynamicSetScalar(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float value)
		{
			ResMaterial* material{ ResolveMaterialForWrite(guidLow, guidHigh) };
			if (material == nullptr || nameUtf8 == nullptr)
			{
				return 0;
			}
			return material->SetScalarParameterValue(AsUtf8(nameUtf8), value) ? 1 : -1;
		}

		int32_t NativeMaterialDynamicSetVector(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float r, float g, float b, float a)
		{
			ResMaterial* material{ ResolveMaterialForWrite(guidLow, guidHigh) };
			if (material == nullptr || nameUtf8 == nullptr)
			{
				return 0;
			}
			const float rgba[4]{ r, g, b, a };
			return material->SetVectorParameterValue(AsUtf8(nameUtf8), rgba) ? 1 : -1;
		}

		int32_t NativeMaterialDynamicSetTexture(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, uint64_t textureLow, uint64_t textureHigh)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			ResMaterial* material{ ResolveMaterialForWrite(guidLow, guidHigh) };
			if (impl == nullptr || material == nullptr || nameUtf8 == nullptr)
			{
				return 0;
			}
			const Guid texture{ textureLow, textureHigh };
			if (!material->SetTextureParameterValue(AsUtf8(nameUtf8), texture))
			{
				return -1;
			}
			if (texture.IsValid())
			{
				// 上書きテクスチャは親の Hard import に含まれないので、ここで読み込みを要求する(結線側は Ready 後の世代同期で焼く)。
				const ResourceId textureId{ texture };
				impl->resources->RequestRoots(Span<const ResourceId>{ &textureId, 1 });
			}
			return 1;
		}

		int32_t NativeMaterialDynamicGetScalar(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float* outValue)
		{
			const ResMaterial* material{ ResolveMaterialForWrite(guidLow, guidHigh) };
			if (material == nullptr || nameUtf8 == nullptr || outValue == nullptr)
			{
				return 0;
			}
			return material->GetScalarParameterValue(AsUtf8(nameUtf8), *outValue) ? 1 : -1;
		}

		int32_t NativeMaterialDynamicGetVector(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, float* outRgba)
		{
			const ResMaterial* material{ ResolveMaterialForWrite(guidLow, guidHigh) };
			if (material == nullptr || nameUtf8 == nullptr || outRgba == nullptr)
			{
				return 0;
			}
			return material->GetVectorParameterValue(AsUtf8(nameUtf8), outRgba) ? 1 : -1;
		}

		int32_t NativeMaterialDynamicGetTexture(uint64_t guidLow, uint64_t guidHigh, const char* nameUtf8, uint64_t* outLow, uint64_t* outHigh)
		{
			const ResMaterial* material{ ResolveMaterialForWrite(guidLow, guidHigh) };
			if (material == nullptr || nameUtf8 == nullptr || outLow == nullptr || outHigh == nullptr)
			{
				return 0;
			}
			Guid texture{};
			if (!material->GetTextureParameterValue(AsUtf8(nameUtf8), texture))
			{
				return -1;
			}
			*outLow = texture.low;
			*outHigh = texture.high;
			return 1;
		}

		int32_t NativeMaterialDynamicClear(uint64_t guidLow, uint64_t guidHigh)
		{
			ResMaterial* material{ ResolveMaterialForWrite(guidLow, guidHigh) };
			if (material == nullptr)
			{
				return 0;
			}
			return material->ClearParameterValues() ? 1 : -1;
		}

		int32_t NativeMaterialDynamicCopy(uint64_t dstLow, uint64_t dstHigh, uint64_t srcLow, uint64_t srcHigh)
		{
			ResMaterial* dst{ ResolveMaterialForWrite(dstLow, dstHigh) };
			const ResMaterial* src{ ResolveMaterialForWrite(srcLow, srcHigh) };
			if (dst == nullptr || src == nullptr)
			{
				return 0;
			}
			return dst->CopyParameterOverrides(*src) ? 1 : -1;
		}

		int32_t NativeMaterialDynamicInterpolate(uint64_t dstLow, uint64_t dstHigh, uint64_t aLow, uint64_t aHigh, uint64_t bLow, uint64_t bHigh, float alpha)
		{
			ResMaterial* dst{ ResolveMaterialForWrite(dstLow, dstHigh) };
			const ResMaterial* a{ ResolveMaterialForWrite(aLow, aHigh) };
			const ResMaterial* b{ ResolveMaterialForWrite(bLow, bHigh) };
			if (dst == nullptr || a == nullptr || b == nullptr)
			{
				return 0;
			}
			return dst->InterpolateParameters(*a, *b, alpha) ? 1 : -1;
		}

		//--- MeshComponent の slot マテリアル(native api)。個体は serial(0 = その Entity の最初の MeshComponent。多相一致)。 ---
		[[nodiscard]] MeshComponent* FindMeshComponent(uint64_t entityId, uint64_t componentSerial)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			Entity* const entity{ impl != nullptr ? impl->activeWorld->GetEntity(EntityHandle{ entityId }) : nullptr };
			if (entity == nullptr)
			{
				return nullptr;
			}
			MeshComponent* found{ nullptr };
			entity->ForEachComponent([&found, componentSerial](EntityComponent& component)
				{
					if (found != nullptr || (componentSerial != 0 && component.GetComponentHandle().serial != componentSerial))
					{
						return;
					}
					found = Cast<MeshComponent>(&component);
				});
			return found;
		}

		/** メッシュ資産の既定マテリアル表(ロード済みのときだけ。StaticMesh/SkinnedMesh の両方に同じ口が無いので型で分ける)。 */
		[[nodiscard]] const std::vector<ResourceId>* MeshDefaultMaterials(const MeshComponent& mesh)
		{
			if (const auto* staticMesh{ Cast<StaticMeshComponent>(&mesh) }; staticMesh != nullptr && staticMesh->Mesh().Get() != nullptr)
			{
				return &staticMesh->Mesh()->DefaultMaterials();
			}
			if (const auto* skinned{ Cast<SkinnedMeshComponent>(&mesh) }; skinned != nullptr && skinned->Mesh().Get() != nullptr)
			{
				return &skinned->Mesh()->DefaultMaterials();
			}
			return nullptr;
		}

		int32_t NativeMeshSetMaterial(uint64_t entityId, uint64_t componentSerial, int32_t index, uint64_t guidLow, uint64_t guidHigh)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			MeshComponent* const mesh{ FindMeshComponent(entityId, componentSerial) };
			if (impl == nullptr || mesh == nullptr)
			{
				return -1;
			}
			if (index < 0 || index >= 256)
			{
				return 0;
			}
			TArray<TResourcePtr<ResMaterial>>& overrides{ mesh->OverrideMaterials() };
			while (static_cast<int32_t>(overrides.Num()) <= index)
			{
				overrides.Add(TResourcePtr<ResMaterial>{});
			}
			const Guid guid{ guidLow, guidHigh };
			// ロード済み(動的インスタンスは常に Ready)なら typed ピンで持つ = 個体が生きている間は資産も生きる。未ロードなら id だけ。
			const TResourcePtr<ResMaterial> pinned{ impl->resources != nullptr && guid.IsValid()
				? impl->resources->TryGet<ResMaterial>(ResourceId{ guid }) : TResourcePtr<ResMaterial>{} };
			overrides[index] = pinned ? pinned : TResourcePtr<ResMaterial>{ guid };
			mesh->MarkChanged();
			if (impl->onEntityMutated)
			{
				impl->onEntityMutated(EntityHandle{ entityId });
			}
			return 1;
		}

		int32_t NativeMeshGetMaterial(uint64_t entityId, uint64_t componentSerial, int32_t index, uint64_t* outLow, uint64_t* outHigh)
		{
			const MeshComponent* const mesh{ FindMeshComponent(entityId, componentSerial) };
			if (mesh == nullptr || outLow == nullptr || outHigh == nullptr)
			{
				return -1;
			}
			if (index < 0)
			{
				return 0;
			}
			const TArray<TResourcePtr<ResMaterial>>& overrides{ mesh->OverrideMaterials() };
			Guid guid{};
			if (static_cast<size_t>(index) < overrides.Num())
			{
				guid = overrides[index].GetResourceId();
			}
			if (!guid.IsValid())
			{
				const std::vector<ResourceId>* defaults{ MeshDefaultMaterials(*mesh) };
				if (defaults != nullptr && static_cast<size_t>(index) < defaults->size())
				{
					guid = (*defaults)[index].value;
				}
			}
			if (!guid.IsValid())
			{
				return 0;
			}
			*outLow = guid.low;
			*outHigh = guid.high;
			return 1;
		}

		int32_t NativeMeshGetNumMaterials(uint64_t entityId, uint64_t componentSerial)
		{
			const MeshComponent* const mesh{ FindMeshComponent(entityId, componentSerial) };
			if (mesh == nullptr)
			{
				return -1;
			}
			const std::vector<ResourceId>* defaults{ MeshDefaultMaterials(*mesh) };
			const size_t defaultCount{ defaults != nullptr ? defaults->size() : 0 };
			const size_t overrideCount{ mesh->OverrideMaterials().Num() };
			return static_cast<int32_t>(defaultCount > overrideCount ? defaultCount : overrideCount);
		}

		//--- World 操作(native api)。全てゲームスレッド(managed の Update/ライフサイクル中から呼ばれる)---

		uint64_t NativeCreateEntity(const char* nameUtf8)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr)
			{
				return 0;
			}
			const EntityHandle id{ (*impl->activeWorld).CreateEntity(std::string{ nameUtf8 != nullptr ? nameUtf8 : "" }) };
			// スクリプト生成のエンティティは transform を既定装備する(Unity の GameObject 同様)。
			(*impl->activeWorld).GetEntity(id)->AddComponent(new TransformComponent());
			// 作った時点で完成(Unity の new GameObject と同じ = 部品は生きている Entity へ後から足す)。以後の AddComponent は
			// 「完成後の追加」として各層の結線要求になる(物理・アニメ・描画。EntityCreationAndValues.md §3。#88)。
			(*impl->activeWorld).NotifyEntityReady(id);
			return static_cast<uint64_t>(id);
		}

		void NativeDestroyEntity(uint64_t entityId)
		{
			if (ScriptHost::Impl* impl{ GetImplOnGameThread() })
			{
				// 遅延破棄(スクリプトの Update 中に呼ばれる=その場で壊すと managed 側の走査と手元の参照を壊す)。
				// 実行は同期点 World::FlushPendingDestroys。そこで WorldObserver が binding/スクリプトを追従させる。
				(*impl->activeWorld).DestroyEntity(EntityHandle{ entityId });
			}
		}

		int32_t NativeSetEntityVisible(uint64_t entityId, int32_t visible)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || (*impl->activeWorld).GetEntity(EntityHandle{ entityId }) == nullptr)
			{
				return 0;
			}
			// 階層合成と描画追従(変更リスト → binder の flush)は World が行う。
			(*impl->activeWorld).SetVisible(EntityHandle{ entityId }, visible != 0);
			return 1;
		}

		int32_t NativeGetEntityVisibility(uint64_t entityId, int32_t* outVisible, int32_t* outVisibleInHierarchy)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			const Entity* entity{ impl != nullptr ? (*impl->activeWorld).GetEntity(EntityHandle{ entityId }) : nullptr };
			if (entity == nullptr)
			{
				return 0;
			}
			if (outVisible != nullptr) { *outVisible = entity->IsVisible() ? 1 : 0; }
			if (outVisibleInHierarchy != nullptr) { *outVisibleInHierarchy = entity->IsVisibleInHierarchy() ? 1 : 0; }
			return 1;
		}

		int32_t NativeSetParent(uint64_t childId, uint64_t parentId)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr
				|| !(*impl->activeWorld).SetParent(EntityHandle{ childId }, EntityHandle{ parentId })) // 循環/無効は拒否される
			{
				return 0;
			}
			if (impl->onEntityMutated)
			{
				impl->onEntityMutated(EntityHandle{ childId }); // world transform が変わる=描画へ push(子孫へ再帰)
			}
			return 1;
		}

		[[nodiscard]] EntityHandle FindEntityByNameRecursive(World& world, EntityHandle id, const std::string_view name)
		{
			const Entity* entity{ world.GetEntity(id) };
			if (entity == nullptr)
			{
				return EntityHandle{};
			}
			if (entity->GetName() == name)
			{
				return id;
			}
			for (const EntityHandle child : entity->GetChildren())
			{
				if (const EntityHandle found{ FindEntityByNameRecursive(world, child, name) }; !(found == EntityHandle{}))
				{
					return found;
				}
			}
			return EntityHandle{};
		}

		uint64_t NativeFindEntityByName(const char* nameUtf8)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || nameUtf8 == nullptr)
			{
				return 0;
			}
			const std::string_view name{ nameUtf8 };
			for (const EntityHandle root : (*impl->activeWorld).Roots())
			{
				if (const EntityHandle found{ FindEntityByNameRecursive((*impl->activeWorld), root, name) }; !(found == EntityHandle{}))
				{
					return static_cast<uint64_t>(found);
				}
			}
			return 0;
		}

		uint64_t NativeAddScriptComponent(uint64_t entityId, const char* typeNameUtf8)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			Entity* entity{ impl != nullptr ? (*impl->activeWorld).GetEntity(EntityHandle{ entityId }) : nullptr };
			if (entity == nullptr || typeNameUtf8 == nullptr)
			{
				return 0;
			}
			auto* anchor{ new ScriptComponent() };
			anchor->SetScriptType(std::u8string{ reinterpret_cast<const char8_t*>(typeNameUtf8) });
			entity->AddComponent(anchor); // → WorldObserver(sink)が managed へ attach を通知する
			return anchor->GetComponentHandle().serial;
		}

		int32_t NativeRemoveScriptComponent(uint64_t entityId, const char* typeNameUtf8)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			Entity* entity{ impl != nullptr ? (*impl->activeWorld).GetEntity(EntityHandle{ entityId }) : nullptr };
			if (entity == nullptr || typeNameUtf8 == nullptr)
			{
				return 0;
			}
			const std::u8string_view wanted{ reinterpret_cast<const char8_t*>(typeNameUtf8) };
			ScriptComponent* anchor{ nullptr };
			entity->ForEachComponent([&](EntityComponent& component)
				{
					// その型の**最初の 1 個**(個体を指定して外すのは removeComponent)。
					if (ScriptComponent* script{ Cast<ScriptComponent>(&component) };
						anchor == nullptr && script != nullptr && std::u8string_view{ script->GetScriptType() } == wanted)
					{
						anchor = script;
					}
				});
			if (anchor == nullptr)
			{
				return 0;
			}
			// 遅延破棄。managed への detach 通知(WorldObserver 経由)も同期点 World::FlushPendingDestroys で飛ぶ。
			entity->DestroyComponent(anchor->GetComponentHandle());
			return 1;
		}

		uint64_t NativeAddComponentByTypeName(uint64_t entityId, const char* typeNameUtf8)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			Entity* entity{ impl != nullptr ? (*impl->activeWorld).GetEntity(EntityHandle{ entityId }) : nullptr };
			if (entity == nullptr || typeNameUtf8 == nullptr)
			{
				return 0;
			}
			const TypeInfo* type{ TypeRegistry::Get().FindByName(reinterpret_cast<const char8_t*>(typeNameUtf8)) };
			EntityComponent* created{ type != nullptr ? entity->CreateComponent(type) : nullptr };
			if (created == nullptr)
			{
				return 0;
			}
			if (impl->onEntityMutated)
			{
				impl->onEntityMutated(EntityHandle{ entityId }); // 描画へ push(SyncEntity。フィールドは既定値)
			}
			return created->GetComponentHandle().serial;
		}

		//--- コンポーネントフィールドアクセス(native api)。実体は Engine の ComponentFieldAccess(reflection 解決)---

		int32_t NativeHasComponent(uint64_t entityId, uint32_t componentTypeId)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr && HasComponentByTypeId((*impl->activeWorld), EntityHandle{ entityId }, componentTypeId) ? 1 : 0;
		}

		uint64_t NativeFindComponent(uint64_t entityId, uint32_t componentTypeId)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr ? FindComponentSerialByTypeId((*impl->activeWorld), EntityHandle{ entityId }, componentTypeId) : 0;
		}

		uint32_t NativeGetComponentTypeId(uint64_t entityId, uint64_t componentSerial)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr ? GetComponentTypeIdBySerial((*impl->activeWorld), EntityHandle{ entityId }, componentSerial) : 0;
		}

		int32_t NativeRemoveComponent(uint64_t entityId, uint64_t componentSerial)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			Entity* entity{ impl != nullptr ? (*impl->activeWorld).GetEntity(EntityHandle{ entityId }) : nullptr };
			if (entity == nullptr || GetComponentTypeIdBySerial((*impl->activeWorld), EntityHandle{ entityId }, componentSerial) == 0)
			{
				return 0;
			}
			// 遅延破棄。managed への detach 通知(アンカーの場合。WorldObserver 経由)も同期点 World::FlushPendingDestroys で飛ぶ。
			entity->DestroyComponent(ComponentHandle{ componentSerial, EntityHandle{ entityId } });
			return 1;
		}

		int32_t NativeGetComponentTypeIds(uint64_t entityId, uint32_t* outTypeIds, uint64_t* outSerials, int32_t capacity)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || capacity < 0)
			{
				return 0;
			}
			return static_cast<int32_t>(GetComponentTypeIds(
				(*impl->activeWorld), EntityHandle{ entityId }, outTypeIds, static_cast<uint32_t>(capacity), outSerials));
		}

		int32_t NativeComponentGetField(
			uint64_t entityId, uint32_t componentTypeId, uint64_t componentSerial, uint32_t fieldId, void* outValue, int32_t valueSize)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr && valueSize > 0
					&& ReadComponentField((*impl->activeWorld), EntityHandle{ entityId }, componentTypeId, fieldId,
						outValue, static_cast<uint32_t>(valueSize), componentSerial)
				? 1
				: 0;
		}

		int32_t NativeComponentSetField(
			uint64_t entityId, uint32_t componentTypeId, uint64_t componentSerial, uint32_t fieldId, const void* value, int32_t valueSize)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || valueSize <= 0
				|| !WriteComponentField((*impl->activeWorld), EntityHandle{ entityId }, componentTypeId, fieldId,
					value, static_cast<uint32_t>(valueSize), componentSerial))
			{
				return 0;
			}
			if (impl->onEntityMutated)
			{
				impl->onEntityMutated(EntityHandle{ entityId }); // 描画への push(SyncEntity)は合成ルートが結線
			}
			return 1;
		}

		int32_t NativeComponentGetAssetRef(
			uint64_t entityId, uint32_t componentTypeId, uint64_t componentSerial, uint32_t fieldId, uint64_t* outGuidLow, uint64_t* outGuidHigh)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			Guid id{};
			if (impl == nullptr || outGuidLow == nullptr || outGuidHigh == nullptr
				|| !ReadComponentAssetRef((*impl->activeWorld), EntityHandle{ entityId }, componentTypeId, fieldId, id, componentSerial))
			{
				return 0;
			}
			*outGuidLow = id.low;
			*outGuidHigh = id.high;
			return 1;
		}

		int32_t NativeComponentSetAssetRef(
			uint64_t entityId, uint32_t componentTypeId, uint64_t componentSerial, uint32_t fieldId, uint64_t guidLow, uint64_t guidHigh)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr
				|| !WriteComponentAssetRef((*impl->activeWorld), EntityHandle{ entityId }, componentTypeId, fieldId,
					Guid{ guidLow, guidHigh }, componentSerial))
			{
				return 0;
			}
			if (impl->onEntityMutated)
			{
				impl->onEntityMutated(EntityHandle{ entityId });
			}
			return 1;
		}

		//--- Prefab spawn(native api)---

		uint64_t NativeSpawnPrefab(uint64_t guidLow, uint64_t guidHigh, uint64_t parentId,
			const float* position, const float* rotation, const float* scale)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || impl->resources == nullptr)
			{
				return 0;
			}
			// LoadSync はロード済みなら実質即時。未ロードはヒッチしうるので、頻繁な spawn は事前に
			// AssetRef.LoadAsync(Prefetch)で温めておくのがゲーム側の作法(API 契約としては同期成立)。
			const ResourceId id{ Guid{ guidLow, guidHigh } };
			const TResourcePtr<ResPrefab> prefab{ impl->resources->LoadSync<ResPrefab>(id) };
			if (!prefab)
			{
				const String guidText{ Guid{ guidLow, guidHigh }.ToString() };
				ZEN_LOG(LogScripting, Warning, u8"spawnPrefab: prefab のロードに失敗しました({Guid})",
					StringView{ guidText.c_str() });
				return 0;
			}
			WorldTransform transform{};
			if (position != nullptr)
			{
				transform.translation = Vector3f{ position[0], position[1], position[2] };
			}
			if (rotation != nullptr)
			{
				transform.rotation = Quaternion{ rotation[0], rotation[1], rotation[2], rotation[3] };
			}
			if (scale != nullptr)
			{
				transform.scale = Vector3f{ scale[0], scale[1], scale[2] };
			}
			const PrefabSpawnResult result{
				SpawnPrefab((*impl->activeWorld), *impl->resources, *prefab, EntityHandle{ parentId }, transform) };
			return static_cast<uint64_t>(result.root);
		}

		//--- プレイヤー開始地点(native api)。engine は地点を返すだけ = 実体化は C# 側 ---

		int32_t NativeFindPlayerStart(int32_t playerIndex, uint64_t* outEntityId,
			float* outPosition, float* outRotation)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr)
			{
				return 0;
			}
			PlayerStartPoint point{};
			if (!FindPlayerStart((*impl->activeWorld), playerIndex, point))
			{
				return 0;
			}
			if (outEntityId != nullptr)
			{
				*outEntityId = static_cast<uint64_t>(point.entity);
			}
			if (outPosition != nullptr)
			{
				outPosition[0] = point.transform.translation.GetX();
				outPosition[1] = point.transform.translation.GetY();
				outPosition[2] = point.transform.translation.GetZ();
			}
			if (outRotation != nullptr)
			{
				outRotation[0] = point.transform.rotation.GetX();
				outRotation[1] = point.transform.rotation.GetY();
				outRotation[2] = point.transform.rotation.GetZ();
				outRotation[3] = point.transform.rotation.GetW();
			}
			return 1;
		}

		int32_t NativeEffectSetInput(uint64_t entityId, uint32_t nameHash, uint32_t kind, uint32_t x, uint32_t y, uint32_t z, uint32_t w)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			Entity* entity{ impl != nullptr ? impl->activeWorld->GetEntity(EntityHandle{ entityId }) : nullptr };
			EffectComponent* effect{ entity != nullptr ? entity->FindComponentByType<EffectComponent>() : nullptr };
			if (effect == nullptr)
			{
				return 0;
			}
			if (kind > static_cast<uint32_t>(EffectInputKind::Bool))
			{
				return 0;
			}
			const uint32_t bits[4]{ x, y, z, w };
			effect->SetInputBits(nameHash, static_cast<EffectInputKind>(kind), bits); // MarkChanged → 描画側の Sync が反映する
			if (impl->onEntityMutated)
			{
				impl->onEntityMutated(EntityHandle{ entityId });
			}
			return 1;
		}

		//--- ゲームフレームワーク v1(native api。v28) ---

		int32_t NativeGetGameSettings(uint8_t* outChoices, uint64_t* outExperienceGuids, uint8_t* outRulesUtf8, const int32_t rulesCapacity)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			const WorldGameSettings* const settings{
				impl != nullptr ? impl->activeWorld->Subsystems().Get<WorldGameSettings>() : nullptr };
			if (settings == nullptr || outExperienceGuids == nullptr)
			{
				return -1;
			}
			const Guid guids[3]{ settings->launchExperience, settings->levelExperience, settings->projectExperience };
			// プロジェクトは最下層: 有効な id = 指定、無ければ構成なし(継承先が無い)。
			const ExperienceChoice choices[3]{
				settings->launchChoice,
				settings->levelChoice,
				settings->projectExperience.IsValid() ? ExperienceChoice::Use : ExperienceChoice::None,
			};
			for (int32_t i = 0; i < 3; ++i)
			{
				outExperienceGuids[i * 2] = guids[i].low;
				outExperienceGuids[i * 2 + 1] = guids[i].high;
				if (outChoices != nullptr)
				{
					outChoices[i] = static_cast<uint8_t>(choices[i]);
				}
			}
			const std::string rules{ ToUtf8(settings->projectDefaultRules.ToView()) };
			if (outRulesUtf8 != nullptr && static_cast<size_t>(rulesCapacity) >= rules.size() && !rules.empty())
			{
				std::memcpy(outRulesUtf8, rules.data(), rules.size());
			}
			return static_cast<int32_t>(rules.size());
		}

		//--- 検証ループ(v34。Docs/Design/GameVerificationLoop.md) ---

		uint64_t NativeGetGameSeed()
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			const WorldGameSettings* const settings{
				impl != nullptr ? impl->activeWorld->Subsystems().Get<WorldGameSettings>() : nullptr };
			return settings != nullptr ? settings->seed : 0u;
		}

		int32_t NativeCollectEntities(uint64_t* outEntities, const int32_t capacity)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr)
			{
				return 0;
			}
			int32_t count{ 0 };
			// 走査順は slot_map の格納順(決定的だが安定キー順ではない)。並び順は managed 側が安定キーで揃える(§5.1)。
			for (const Entity& entity : impl->activeWorld->Entities())
			{
				if (outEntities != nullptr && count < capacity)
				{
					outEntities[count] = entity.GetId().raw;
				}
				++count;
			}
			return count;
		}

		int32_t NativeGetEntityStableKey(const uint64_t entityId, uint8_t* outKind, uint64_t* outValue)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			const Entity* const entity{ impl != nullptr ? impl->activeWorld->GetEntity(EntityHandle{ entityId }) : nullptr };
			if (entity == nullptr)
			{
				return 0;
			}
			if (outKind != nullptr)
			{
				*outKind = static_cast<uint8_t>(entity->GetStableKeyKind());
			}
			if (outValue != nullptr)
			{
				*outValue = entity->GetStableKeyValue();
			}
			return 1;
		}

		uint64_t NativeGetSpawnSerial()
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr ? impl->activeWorld->SpawnSerial() : 0u;
		}

		int32_t NativeInputInject(const int32_t playerIndex, const char* nameUtf8, const float x, const float y, const float z,
			const uint32_t delayTicks, const uint32_t holdTicks, const int32_t pressedEvent)
		{
			ScriptHost::Impl* const impl{ g_scriptHostImpl };
			if (impl == nullptr || impl->inputInjectFn == nullptr || nameUtf8 == nullptr)
			{
				return 0;
			}
			return impl->inputInjectFn(impl->inputInjectUser, playerIndex, nameUtf8, x, y, z, delayTicks, holdTicks, pressedEvent);
		}

		int32_t NativeGetEntityName(const uint64_t entityId, uint8_t* outUtf8, const int32_t capacity)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			const Entity* const entity{ impl != nullptr ? impl->activeWorld->GetEntity(EntityHandle{ entityId }) : nullptr };
			if (entity == nullptr)
			{
				return -1;
			}
			const std::string& name{ entity->GetName() };
			if (outUtf8 != nullptr && static_cast<size_t>(capacity) >= name.size() && !name.empty())
			{
				std::memcpy(outUtf8, name.data(), name.size());
			}
			return static_cast<int32_t>(name.size());
		}

		void NativeRuntimeOperationReply(const uint64_t requestId, const int32_t ok, const char* resultJsonUtf8, const char* errorUtf8)
		{
			ScriptHost::Impl* const impl{ g_scriptHostImpl };
			if (impl == nullptr || impl->runtimeOperationReplyFn == nullptr)
			{
				return;
			}
			impl->runtimeOperationReplyFn(impl->runtimeOperationReplyUser, requestId, ok,
				resultJsonUtf8 != nullptr ? resultJsonUtf8 : "{}", errorUtf8 != nullptr ? errorUtf8 : "");
		}

		void NativeSetGameplayOpen(const int32_t open)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr)
			{
				return;
			}
			if (WorldGameplayGate* const gate{ impl->activeWorld->Subsystems().Get<WorldGameplayGate>() })
			{
				gate->SetOpen(open != 0);
			}
		}

		int32_t NativeCollectPlayerStarts(const int32_t playerIndex, uint64_t* outEntities, float* outPositionsXyz,
			float* outRotationsXyzw, int32_t* outPlayerIndices, const int32_t capacity)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr)
			{
				return 0;
			}
			TArray<PlayerStartPoint> points{};
			CollectPlayerStarts(*impl->activeWorld, playerIndex, points);
			const int32_t count{ static_cast<int32_t>(points.Num()) };
			for (int32_t i = 0; i < count && i < capacity; ++i)
			{
				const PlayerStartPoint& point{ points[static_cast<size_t>(i)] };
				if (outEntities != nullptr) { outEntities[i] = static_cast<uint64_t>(point.entity); }
				if (outPositionsXyz != nullptr)
				{
					outPositionsXyz[i * 3] = point.transform.translation.GetX();
					outPositionsXyz[i * 3 + 1] = point.transform.translation.GetY();
					outPositionsXyz[i * 3 + 2] = point.transform.translation.GetZ();
				}
				if (outRotationsXyzw != nullptr)
				{
					outRotationsXyzw[i * 4] = point.transform.rotation.GetX();
					outRotationsXyzw[i * 4 + 1] = point.transform.rotation.GetY();
					outRotationsXyzw[i * 4 + 2] = point.transform.rotation.GetZ();
					outRotationsXyzw[i * 4 + 3] = point.transform.rotation.GetW();
				}
				if (outPlayerIndices != nullptr) { outPlayerIndices[i] = point.playerIndex; }
			}
			return count;
		}

		//--- ScriptData(native api。v27)。Ready の資産だけを返す(ロードは C# が LoadAsync で起こす) ---

		[[nodiscard]] TResourcePtr<ResScriptData> FindReadyScriptData(const uint64_t guidLow, const uint64_t guidHigh)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || impl->resources == nullptr)
			{
				return {};
			}
			return impl->resources->TryGet<ResScriptData>(ResourceId{ Guid{ guidLow, guidHigh } });
		}

		int32_t NativeScriptDataGetInfo(const uint64_t guidLow, const uint64_t guidHigh, int32_t* outTypeNameLength, int32_t* outValuesLength)
		{
			const TResourcePtr<ResScriptData> data{ FindReadyScriptData(guidLow, guidHigh) };
			if (!data || outTypeNameLength == nullptr || outValuesLength == nullptr)
			{
				return 0;
			}
			*outTypeNameLength = static_cast<int32_t>(data->TypeName().size());
			*outValuesLength = static_cast<int32_t>(data->Values().size());
			return 1;
		}

		int32_t NativeScriptDataCopy(const uint64_t guidLow, const uint64_t guidHigh, uint8_t* outTypeName, const int32_t typeNameCapacity,
			uint8_t* outValues, const int32_t valuesCapacity)
		{
			const TResourcePtr<ResScriptData> data{ FindReadyScriptData(guidLow, guidHigh) };
			if (!data || static_cast<size_t>(typeNameCapacity) < data->TypeName().size()
				|| static_cast<size_t>(valuesCapacity) < data->Values().size())
			{
				return 0;
			}
			if (!data->TypeName().empty())
			{
				std::memcpy(outTypeName, data->TypeName().data(), data->TypeName().size());
			}
			if (!data->Values().empty())
			{
				std::memcpy(outValues, data->Values().data(), data->Values().size());
			}
			return 1;
		}

		//--- ゲームフレームワーク(native api。v24)。入力は active world の WorldInputAttachment の要求へ持ち主を割り当てる
		//    (inputBindEntity = AssignPlayer / inputUnbindEntity = ReleasePlayer。interop の名前は据え置き)---

		int32_t NativeInputBindEntity(const uint64_t entityId, const int32_t playerIndex)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			WorldInputAttachment* const input{
				impl != nullptr ? impl->activeWorld->Subsystems().Get<WorldInputAttachment>() : nullptr };
			return input != nullptr
				? static_cast<int32_t>(input->AssignPlayer(EntityHandle{ entityId }, playerIndex))
				: static_cast<int32_t>(InputBindResult::Failed);
		}

		int32_t NativeInputUnbindEntity(const uint64_t entityId)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			WorldInputAttachment* const input{
				impl != nullptr ? impl->activeWorld->Subsystems().Get<WorldInputAttachment>() : nullptr };
			return input != nullptr && input->ReleasePlayer(EntityHandle{ entityId }) ? 1 : 0;
		}

		int32_t NativeIsEntityAlive(const uint64_t entityId)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr && impl->activeWorld->GetEntity(EntityHandle{ entityId }) != nullptr ? 1 : 0;
		}

		[[nodiscard]] uint64_t FindComponentInSubtree(World& world, const EntityHandle id, const uint32_t componentTypeId)
		{
			const Entity* const entity{ world.GetEntity(id) };
			if (entity == nullptr)
			{
				return 0;
			}
			if (HasComponentByTypeId(world, id, componentTypeId))
			{
				return static_cast<uint64_t>(id);
			}
			for (const EntityHandle child : entity->GetChildren())
			{
				if (const uint64_t found{ FindComponentInSubtree(world, child, componentTypeId) }; found != 0)
				{
					return found;
				}
			}
			return 0;
		}

		uint64_t NativeFindComponentInSubtree(const uint64_t entityId, const uint32_t componentTypeId)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr ? FindComponentInSubtree(*impl->activeWorld, EntityHandle{ entityId }, componentTypeId) : 0;
		}

		//--- アニメーション再生(native api)。実体は active world の WorldAnimationAttachment ---

		/** active world のアニメーションアスペクト(未添付=null。ヘッドレステストでは登録が無いことがある)。 */
		[[nodiscard]] WorldAnimationAttachment* GetAnimationAttachment()
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr ? impl->activeWorld->Subsystems().Get<WorldAnimationAttachment>() : nullptr;
		}

		uint64_t NativeAnimPlay(uint64_t entityId, uint64_t clipGuidLow, uint64_t clipGuidHigh,
			int32_t loop, float rate, float fade, int32_t priority, float startTime)
		{
			WorldAnimationAttachment* const animation{ GetAnimationAttachment() };
			if (animation == nullptr)
			{
				return 0;
			}
			AnimPlayRequest request{};
			request.clip = TResourcePtr<ResAnimClip>{ Guid{ clipGuidLow, clipGuidHigh } }; // 未解決参照(Gather が解決)
			request.loop = loop != 0;
			request.rate = rate;
			request.fade = fade;
			request.priority = priority;
			request.startTime = startTime;
			return static_cast<uint64_t>(animation->Play(EntityHandle{ entityId }, request).key);
		}

		uint64_t NativeAnimPlayBlendSpace(uint64_t entityId, uint64_t blendSpaceGuidLow, uint64_t blendSpaceGuidHigh,
			float parameter, int32_t loop, float rate, float fade, int32_t priority)
		{
			WorldAnimationAttachment* const animation{ GetAnimationAttachment() };
			if (animation == nullptr)
			{
				return 0;
			}
			AnimPlayRequest request{};
			request.blendSpace = TResourcePtr<ResAnimBlendSpace>{ Guid{ blendSpaceGuidLow, blendSpaceGuidHigh } }; // 未解決参照(Gather が解決)
			request.blendParameter = parameter;
			request.loop = loop != 0;
			request.rate = rate;
			request.fade = fade;
			request.priority = priority;
			return static_cast<uint64_t>(animation->Play(EntityHandle{ entityId }, request).key);
		}

		// ===== v36: ユーザー設定(Docs/Design/UserSettings.md §4) =====

		int32_t NativeSetCVar(const char* nameUtf8, const char* valueUtf8)
		{
			if (nameUtf8 == nullptr || valueUtf8 == nullptr)
			{
				return -1;
			}
			ICVar* const cvar{ ConsoleRegistry::Get().FindCVar(StringView{ reinterpret_cast<const char8_t*>(nameUtf8) }) };
			if (cvar == nullptr)
			{
				return -1;
			}
			return cvar->SetFromString(StringView{ reinterpret_cast<const char8_t*>(valueUtf8) }, CVarSetBy::UserSettings) ? 1 : 0;
		}

		int32_t NativeGetCVarSetBy(const char* nameUtf8)
		{
			if (nameUtf8 == nullptr)
			{
				return -1;
			}
			const ICVar* const cvar{ ConsoleRegistry::Get().FindCVar(StringView{ reinterpret_cast<const char8_t*>(nameUtf8) }) };
			return cvar != nullptr ? static_cast<int32_t>(cvar->GetSetBy()) : -1;
		}

		int32_t NativeSetWindowMode(int32_t windowMode, int32_t width, int32_t height)
		{
			ScriptHost::Impl* const impl{ g_scriptHostImpl };
			if (impl == nullptr || impl->windowModeFn == nullptr)
			{
				return 0;
			}
			return impl->windowModeFn(impl->windowModeUser, windowMode, width, height);
		}

		void NativeAnimSetBlendParameter(uint64_t handleRaw, float value)
		{
			if (WorldAnimationAttachment* const animation{ GetAnimationAttachment() })
			{
				animation->SetBlendParameter(AnimPlaybackHandle{ AnimPlaybackKey{ handleRaw } }, value);
			}
		}

		void NativeAnimStop(uint64_t handleRaw, float fadeOutSeconds)
		{
			if (WorldAnimationAttachment* const animation{ GetAnimationAttachment() })
			{
				animation->Stop(AnimPlaybackHandle{ AnimPlaybackKey{ handleRaw } }, fadeOutSeconds);
			}
		}

		void NativeAnimSetRate(uint64_t handleRaw, float rate)
		{
			if (WorldAnimationAttachment* const animation{ GetAnimationAttachment() })
			{
				animation->SetRate(AnimPlaybackHandle{ AnimPlaybackKey{ handleRaw } }, rate);
			}
		}

		int32_t NativeAnimGetStatus(uint64_t handleRaw, float* outTime, float* outRate, int32_t* outFading)
		{
			WorldAnimationAttachment* const animation{ GetAnimationAttachment() };
			if (animation == nullptr)
			{
				return 0;
			}
			const AnimPlaybackStatus status{ animation->GetStatus(AnimPlaybackHandle{ AnimPlaybackKey{ handleRaw } }) };
			if (!status.playing)
			{
				return 0;
			}
			if (outTime != nullptr) { *outTime = status.time; }
			if (outRate != nullptr) { *outRate = status.rate; }
			if (outFading != nullptr) { *outFading = status.fading ? 1 : 0; }
			return 1;
		}

		int32_t NativeAnimPollEvents(uint64_t handleRaw,
			uint64_t* outMarkerHashes, float* outClipTimes, float* outWeights, int32_t capacity)
		{
			WorldAnimationAttachment* const animation{ GetAnimationAttachment() };
			if (animation == nullptr || capacity <= 0
				|| outMarkerHashes == nullptr || outClipTimes == nullptr || outWeights == nullptr)
			{
				return 0;
			}
			const Span<const AnimEventRecord> events{
				animation->PollEvents(AnimPlaybackHandle{ AnimPlaybackKey{ handleRaw } }) };
			const int32_t count{ static_cast<int32_t>(
				events.size() < static_cast<size_t>(capacity) ? events.size() : static_cast<size_t>(capacity)) };
			for (int32_t i = 0; i < count; ++i)
			{
				outMarkerHashes[i] = events[static_cast<size_t>(i)].markerHash;
				outClipTimes[i] = events[static_cast<size_t>(i)].clipTime;
				outWeights[i] = events[static_cast<size_t>(i)].weight;
			}
			return count;
		}

		//--- キャラクター(native api)。実体は active world の WorldPhysicsAttachment ---

		/** active world の物理アスペクト(未添付=null。ヘッドレステストでは登録が無いことがある)。 */
		[[nodiscard]] WorldPhysicsAttachment* GetPhysicsAttachment()
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr ? impl->activeWorld->Subsystems().Get<WorldPhysicsAttachment>() : nullptr;
		}

		int32_t NativeInputSetContextActive(int32_t playerIndex, const char* nameUtf8, int32_t active)
		{
			ScriptHost::Impl* const impl{ g_scriptHostImpl };
			if (impl == nullptr || impl->inputContextFn == nullptr || nameUtf8 == nullptr)
			{
				return 0;
			}
			return impl->inputContextFn(impl->inputContextUser, playerIndex, nameUtf8, active);
		}

		int32_t NativeInputSetContextActiveById(int32_t playerIndex, uint64_t guidLow, uint64_t guidHigh, int32_t active)
		{
			ScriptHost::Impl* const impl{ g_scriptHostImpl };
			if (impl == nullptr || impl->inputContextByIdFn == nullptr)
			{
				return 0;
			}
			return impl->inputContextByIdFn(impl->inputContextByIdUser, playerIndex, guidLow, guidHigh, active);
		}

		int32_t NativeCharacterSetVelocity(uint64_t entityId, float vx, float vy, float vz)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			return physics != nullptr && physics->SetCharacterVelocity(EntityHandle{ entityId }, Vector3f{ vx, vy, vz }) ? 1 : 0;
		}

		int32_t NativeCharacterGetState(uint64_t entityId, float* out12, int32_t* outGroundState)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			WorldPhysicsAttachment::CharacterState state{};
			if (physics == nullptr || out12 == nullptr || outGroundState == nullptr
				|| !physics->TryGetCharacterState(EntityHandle{ entityId }, state))
			{
				return 0;
			}
			const Vector3f values[4]{ state.position, state.velocity, state.groundNormal, state.groundVelocity };
			for (int32_t i{ 0 }; i < 4; ++i)
			{
				out12[i * 3 + 0] = values[i].GetX();
				out12[i * 3 + 1] = values[i].GetY();
				out12[i * 3 + 2] = values[i].GetZ();
			}
			*outGroundState = static_cast<int32_t>(state.groundState);
			return 1;
		}

		int32_t NativeRigidBodyGetPose(uint64_t entityId, float* outPosition, float* outRotation)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			Vector3f position{};
			Quaternion rotation{};
			if (physics == nullptr || outPosition == nullptr || outRotation == nullptr
				|| !physics->TryGetBodyPose(EntityHandle{ entityId }, position, rotation))
			{
				return 0;
			}
			outPosition[0] = position.GetX(); outPosition[1] = position.GetY(); outPosition[2] = position.GetZ();
			outRotation[0] = rotation.GetX(); outRotation[1] = rotation.GetY(); outRotation[2] = rotation.GetZ(); outRotation[3] = rotation.GetW();
			return 1;
		}

		int32_t NativeCharacterTeleport(uint64_t entityId, float x, float y, float z)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			return physics != nullptr && physics->TeleportCharacter(EntityHandle{ entityId }, Vector3f{ x, y, z }) ? 1 : 0;
		}

		int32_t NativePhysicsGetGravity(float* outXyz)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			if (physics == nullptr || outXyz == nullptr)
			{
				return 0;
			}
			const Vector3f gravity{ physics->Physics().Gravity() };
			outXyz[0] = gravity.GetX();
			outXyz[1] = gravity.GetY();
			outXyz[2] = gravity.GetZ();
			return 1;
		}

		//--- World の識別とデバッグ描画(native api。v41。Docs/Design/DebugDraw.md)。 ---

		uint64_t NativeGetActiveWorld()
		{
			ScriptHost::Impl* const impl{ g_scriptHostImpl };
			return impl != nullptr && impl->activeWorld != nullptr ? impl->activeWorld->RuntimeId() : 0;
		}

		uint64_t NativeGetEntityWorld(const uint64_t entityId)
		{
			// Entity のハンドルは World ごとの番号空間。スクリプトが触れる Entity は解決先(active world)のものだけ。
			ScriptHost::Impl* const impl{ g_scriptHostImpl };
			if (impl == nullptr || impl->activeWorld == nullptr || impl->activeWorld->GetEntity(EntityHandle{ entityId }) == nullptr)
			{
				return 0;
			}
			return impl->activeWorld->RuntimeId();
		}

		/** このホストが知っている World(解決先と編集世界)だけを番号から引く。知らない番号 = 壊れた PIE の World 等は null。 */
		[[nodiscard]] World* ResolveScriptWorld(ScriptHost::Impl& impl, const uint64_t worldId) noexcept
		{
			if (worldId == 0)
			{
				return nullptr;
			}
			if (impl.activeWorld != nullptr && impl.activeWorld->RuntimeId() == worldId)
			{
				return impl.activeWorld;
			}
			return impl.editorWorld.RuntimeId() == worldId ? &impl.editorWorld : nullptr;
		}

		int32_t NativeDebugDraw(const uint64_t worldId, const int32_t shape, const float* const params, const float* const rgba,
			const float seconds, const int32_t depthTest)
		{
			ScriptHost::Impl* const impl{ g_scriptHostImpl };
			World* const world{ impl != nullptr ? ResolveScriptWorld(*impl, worldId) : nullptr };
			if (world == nullptr || params == nullptr || rgba == nullptr)
			{
				return -1;
			}
			const LinearColor color{ rgba[0], rgba[1], rgba[2], rgba[3] };
			const float duration{ std::isfinite(seconds) && seconds > 0.0f ? seconds : 0.0f };
			const bool depth{ depthTest != 0 };
			const auto at = [params](const int32_t i) { return Vector3f{ params[i], params[i + 1], params[i + 2] }; };
			switch (shape)
			{
			case 0: DebugDraw::Line(*world, at(0), at(3), color, duration, depth); break;
			case 1: DebugDraw::Sphere(*world, at(0), params[3], color, duration, depth); break;
			case 2:
				DebugDraw::Box(*world, at(0), at(3), Quaternion{ params[6], params[7], params[8], params[9] }, color, duration, depth);
				break;
			case 3: DebugDraw::Arrow(*world, at(0), at(3), color, duration, depth); break;
			default: return -1;
			}
			return world->DebugDrawSink() != nullptr ? 1 : 0;
		}

		//--- 物理クエリ(native api。v32)。 ---

		void WriteQueryHit(float* outHit, const Vector3f& position, const Vector3f& normal, const float fraction) noexcept
		{
			if (outHit == nullptr)
			{
				return;
			}
			outHit[0] = position.GetX(); outHit[1] = position.GetY(); outHit[2] = position.GetZ();
			outHit[3] = normal.GetX(); outHit[4] = normal.GetY(); outHit[5] = normal.GetZ();
			outHit[6] = fraction;
		}

		[[nodiscard]] PhysicsQueryChannelFilter MakeChannelFilter(const int32_t traceChannel, const uint32_t objectTypeMask) noexcept
		{
			PhysicsQueryChannelFilter filter{};
			filter.traceChannel = traceChannel;
			filter.objectTypeMask = objectTypeMask;
			return filter;
		}

		void WriteOverlapEvent(ScriptOverlapEvent& out, const WorldPhysicsAttachment::OverlapEvent& event) noexcept
		{
			out = ScriptOverlapEvent{};
			out.receiverEntity = static_cast<uint64_t>(event.receiver);
			out.receiverComponent = event.receiverCollider;
			out.otherEntity = static_cast<uint64_t>(event.other);
			out.otherComponent = event.otherComponent;
			out.begin = event.begin ? 1 : 0;
			out.initial = event.initial ? 1 : 0;
			out.passedThrough = event.passedThrough ? 1 : 0;
			out.otherIsCharacter = event.otherIsCharacter ? 1 : 0;
			out.endReason = static_cast<uint8_t>(event.endReason);
		}

		int32_t NativePhysicsTakeOverlapEvents(ScriptOverlapEvent* out, const int32_t capacity)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			if (physics == nullptr)
			{
				return -1;
			}
			if (out == nullptr || capacity <= 0)
			{
				return 0;
			}
			std::vector<WorldPhysicsAttachment::OverlapEvent> events(static_cast<size_t>(capacity));
			const uint32_t count{ physics->TakeOverlapEvents(events.data(), static_cast<uint32_t>(capacity)) };
			for (uint32_t i{ 0 }; i < count; ++i)
			{
				WriteOverlapEvent(out[i], events[i]);
			}
			return static_cast<int32_t>(count);
		}

		int32_t NativePhysicsCollectOverlaps(ScriptOverlapEvent* out, const int32_t capacity, int32_t* outTotal)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			if (physics == nullptr)
			{
				return -1;
			}
			std::vector<WorldPhysicsAttachment::OverlapEvent> events{};
			physics->CollectOverlaps(events);
			if (outTotal != nullptr)
			{
				*outTotal = static_cast<int32_t>(events.size());
			}
			const size_t count{ out != nullptr && capacity > 0 ? (std::min)(events.size(), static_cast<size_t>(capacity)) : 0 };
			for (size_t i{ 0 }; i < count; ++i)
			{
				WriteOverlapEvent(out[i], events[i]);
			}
			return static_cast<int32_t>(count);
		}

		int32_t NativePhysicsCastRay(const float* originXyz, const float* directionXyz, const float maxDistance,
			const int32_t traceChannel, const uint32_t objectTypeMask, float* outHit, uint64_t* outEntity, int32_t* outObjectChannel)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			if (physics == nullptr || originXyz == nullptr || directionXyz == nullptr)
			{
				return -1;
			}
			PhysicsRayHit hit{};
			if (!physics->Physics().CastRay(Vector3f{ originXyz[0], originXyz[1], originXyz[2] },
				Vector3f{ directionXyz[0], directionXyz[1], directionXyz[2] }, maxDistance,
				MakeChannelFilter(traceChannel, objectTypeMask), hit))
			{
				return 0;
			}
			WriteQueryHit(outHit, hit.position, hit.normal, hit.fraction);
			if (outEntity != nullptr) { *outEntity = static_cast<uint64_t>(physics->FindEntityByBody(hit.body)); }
			if (outObjectChannel != nullptr) { *outObjectChannel = hit.objectChannel; }
			return 1;
		}

		int32_t NativePhysicsCastSphere(const float* originXyz, const float radius, const float* directionXyz, const float maxDistance,
			const int32_t traceChannel, const uint32_t objectTypeMask, float* outHit, uint64_t* outEntity, int32_t* outObjectChannel)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			if (physics == nullptr || originXyz == nullptr || directionXyz == nullptr)
			{
				return -1;
			}
			PhysicsRayHit hit{};
			if (!physics->Physics().CastSphere(Vector3f{ originXyz[0], originXyz[1], originXyz[2] }, radius,
				Vector3f{ directionXyz[0], directionXyz[1], directionXyz[2] }, maxDistance,
				MakeChannelFilter(traceChannel, objectTypeMask), hit))
			{
				return 0;
			}
			WriteQueryHit(outHit, hit.position, hit.normal, hit.fraction);
			if (outEntity != nullptr) { *outEntity = static_cast<uint64_t>(physics->FindEntityByBody(hit.body)); }
			if (outObjectChannel != nullptr) { *outObjectChannel = hit.objectChannel; }
			return 1;
		}

		int32_t NativeEntityGetParent(const uint64_t entityId, uint64_t* outParentId)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			if (impl == nullptr || outParentId == nullptr)
			{
				return 0;
			}
			const Entity* const entity{ impl->activeWorld->GetEntity(EntityHandle{ entityId }) };
			if (entity == nullptr)
			{
				return 0;
			}
			*outParentId = static_cast<uint64_t>(entity->GetParent()); // ルートは 0(無効ハンドル)
			return 1;
		}

		/** C# の QueryCast*(layerMask = 表示 1 / 非表示 2)を World の物理の条件へ(面の意味論。Collision.md §3-8)。 */
		[[nodiscard]] WorldPhysicsAttachment::QueryFilter MakeWorldQueryFilter(const uint32_t layerMask, const int32_t traceChannel,
			const uint32_t objectTypeMask) noexcept
		{
			return WorldPhysicsAttachment::QueryFilter{
				.includeVisible = (layerMask & 1u) != 0u,
				.includeHidden = (layerMask & 2u) != 0u,
				.channels = MakeChannelFilter(traceChannel, objectTypeMask),
				.surfaces = true,
			};
		}

		int32_t NativeQueryCastRay(const float* originXyz, const float* directionXyz, const float maxDistance, const uint32_t layerMask,
			const int32_t traceChannel, const uint32_t objectTypeMask, float* outHit, uint64_t* outEntity, int32_t* outObjectChannel)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			if (physics == nullptr || originXyz == nullptr || directionXyz == nullptr)
			{
				return -1;
			}
			const WorldPhysicsAttachment::QueryFilter filter{ MakeWorldQueryFilter(layerMask, traceChannel, objectTypeMask) };
			WorldPhysicsAttachment::QueryHit hit{};
			if (!physics->CastRay(Vector3f{ originXyz[0], originXyz[1], originXyz[2] },
				Vector3f{ directionXyz[0], directionXyz[1], directionXyz[2] }, maxDistance, filter, hit))
			{
				return 0;
			}
			WriteQueryHit(outHit, hit.position, hit.normal, hit.fraction);
			if (outEntity != nullptr) { *outEntity = static_cast<uint64_t>(hit.entity); }
			if (outObjectChannel != nullptr) { *outObjectChannel = hit.objectChannel; }
			return 1;
		}

		int32_t NativeQueryCastBox(const float* halfExtentsXyz, const float* positionXyz, const float* rotationXyzw,
			const float* directionXyz, const float maxDistance, const uint32_t layerMask, const int32_t traceChannel,
			const uint32_t objectTypeMask, float* outHit, uint64_t* outEntity, int32_t* outObjectChannel)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			if (physics == nullptr || halfExtentsXyz == nullptr || positionXyz == nullptr || rotationXyzw == nullptr || directionXyz == nullptr)
			{
				return -1;
			}
			const WorldPhysicsAttachment::QueryFilter filter{ MakeWorldQueryFilter(layerMask, traceChannel, objectTypeMask) };
			WorldPhysicsAttachment::QueryHit hit{};
			if (!physics->CastBox(Vector3f{ halfExtentsXyz[0], halfExtentsXyz[1], halfExtentsXyz[2] },
				Vector3f{ positionXyz[0], positionXyz[1], positionXyz[2] },
				Quaternion{ rotationXyzw[0], rotationXyzw[1], rotationXyzw[2], rotationXyzw[3] },
				Vector3f{ directionXyz[0], directionXyz[1], directionXyz[2] }, maxDistance, filter, hit))
			{
				return 0;
			}
			WriteQueryHit(outHit, hit.position, hit.normal, hit.fraction);
			if (outEntity != nullptr) { *outEntity = static_cast<uint64_t>(hit.entity); }
			if (outObjectChannel != nullptr) { *outObjectChannel = hit.objectChannel; }
			return 1;
		}

		//--- カメラ(native api)。実体は active world の WorldCameraAttachment(View ごとの CameraDirector)---

		[[nodiscard]] CameraDirector* GetCameraDirector(const int32_t view)
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			WorldCameraAttachment* const attachment{
				impl != nullptr ? impl->activeWorld->Subsystems().Get<WorldCameraAttachment>() : nullptr };
			return attachment != nullptr && view >= 0 ? attachment->Director(static_cast<CameraViewId>(view)) : nullptr;
		}

		[[nodiscard]] CameraTransitionSpec MakeCameraTransition(const float blendSeconds, const int32_t curve)
		{
			const int32_t clamped{ curve < 0 || curve > static_cast<int32_t>(CameraBlendCurve::EaseOut) ? 0 : curve };
			return CameraTransitionSpec::Blend(blendSeconds, static_cast<CameraBlendCurve>(clamped));
		}

		int32_t NativeCameraSetTarget(const int32_t view, const uint64_t entityId, const float blendSeconds, const int32_t curve)
		{
			CameraDirector* const director{ GetCameraDirector(view) };
			if (director == nullptr)
			{
				return 0;
			}
			director->SetTarget(EntityHandle{ entityId }, MakeCameraTransition(blendSeconds, curve));
			return 1;
		}

		int32_t NativeCameraClearTarget(const int32_t view, const float blendSeconds, const int32_t curve)
		{
			CameraDirector* const director{ GetCameraDirector(view) };
			if (director == nullptr)
			{
				return 0;
			}
			director->ClearTarget(MakeCameraTransition(blendSeconds, curve));
			return 1;
		}

		int32_t NativeCameraCut(const int32_t view)
		{
			CameraDirector* const director{ GetCameraDirector(view) };
			if (director == nullptr)
			{
				return 0;
			}
			director->Cut();
			return 1;
		}

		int32_t NativeScreenFadeOut(const int32_t view, const float seconds)
		{
			IViewPresentation* const presentation{ GetViewPresentation() };
			ScreenFade* const fade{ presentation != nullptr ? presentation->GetScreenFade(view) : nullptr };
			if (fade == nullptr)
			{
				return 0;
			}
			fade->FadeOut(seconds);
			return 1;
		}

		int32_t NativeScreenFadeIn(const int32_t view, const float seconds, const int32_t waitForTextures, const float maxWaitSeconds)
		{
			IViewPresentation* const presentation{ GetViewPresentation() };
			ScreenFade* const fade{ presentation != nullptr ? presentation->GetScreenFade(view) : nullptr };
			if (fade == nullptr)
			{
				return 0;
			}
			fade->FadeIn(seconds, waitForTextures != 0, maxWaitSeconds);
			return 1;
		}

		int32_t NativeScreenGetFade(const int32_t view, float* const outAlpha, int32_t* const outPhase)
		{
			IViewPresentation* const presentation{ GetViewPresentation() };
			const ScreenFade* const fade{ presentation != nullptr ? presentation->GetScreenFade(view) : nullptr };
			if (fade == nullptr)
			{
				return 0;
			}
			if (outAlpha != nullptr) { *outAlpha = fade->Alpha(); }
			if (outPhase != nullptr) { *outPhase = static_cast<int32_t>(fade->GetPhase()); }
			return 1;
		}

		uint32_t NativeCameraPrefetchTarget(const int32_t view, const uint64_t entityId, const float maxWaitSeconds)
		{
			ScriptHost::Impl* const impl{ GetImplOnGameThread() };
			CameraDirector* const director{ GetCameraDirector(view) };
			IViewPresentation* const presentation{ GetViewPresentation() };
			CameraState camera{};
			if (impl == nullptr || director == nullptr || presentation == nullptr
				|| !director->SampleSource(*impl->activeWorld, EntityHandle{ entityId }, camera))
			{
				return 0;
			}
			return presentation->PrefetchCamera(view, camera, maxWaitSeconds);
		}

		int32_t NativeCameraGetPrefetchState(const uint32_t ticket)
		{
			IViewPresentation* const presentation{ GetViewPresentation() };
			return presentation != nullptr ? static_cast<int32_t>(presentation->GetPrefetchStatus(ticket)) : 0;
		}

		void NativeCameraCancelPrefetch(const uint32_t ticket)
		{
			if (IViewPresentation* const presentation{ GetViewPresentation() })
			{
				presentation->CancelPrefetch(ticket);
			}
		}

		[[nodiscard]] WorldNavigation* GetNavigation()
		{
			ScriptHost::Impl* impl{ GetImplOnGameThread() };
			return impl != nullptr ? impl->activeWorld->Subsystems().Get<WorldNavigation>() : nullptr;
		}

		int32_t NativeNavFindPath(const float* startXyz, const float* endXyz, const uint32_t agent, float* outPointsXyz,
			const int32_t capacity, int32_t* outCount)
		{
			WorldNavigation* const navigation{ GetNavigation() };
			if (navigation == nullptr || startXyz == nullptr || endXyz == nullptr)
			{
				return -1;
			}
			const nav::NavPath path{ navigation->FindPath(Vector3f{ startXyz[0], startXyz[1], startXyz[2] },
				Vector3f{ endXyz[0], endXyz[1], endXyz[2] }, agent) };
			const int32_t count{ static_cast<int32_t>(path.points.Num()) };
			if (outCount != nullptr) { *outCount = count; }
			if (outPointsXyz != nullptr)
			{
				for (int32_t i{ 0 }; i < count && i < capacity; ++i)
				{
					const Vector3f& point{ path.points[static_cast<size_t>(i)] };
					outPointsXyz[i * 3 + 0] = point.GetX();
					outPointsXyz[i * 3 + 1] = point.GetY();
					outPointsXyz[i * 3 + 2] = point.GetZ();
				}
			}
			return static_cast<int32_t>(path.status);
		}

		int32_t NativeNavFindNearestPoint(const float* pointXyz, const uint32_t agent, float* outXyz)
		{
			WorldNavigation* const navigation{ GetNavigation() };
			if (navigation == nullptr || pointXyz == nullptr)
			{
				return -1;
			}
			Vector3f nearest{};
			if (!navigation->FindNearestPoint(Vector3f{ pointXyz[0], pointXyz[1], pointXyz[2] }, nearest, agent))
			{
				return 0;
			}
			if (outXyz != nullptr)
			{
				outXyz[0] = nearest.GetX();
				outXyz[1] = nearest.GetY();
				outXyz[2] = nearest.GetZ();
			}
			return 1;
		}

		int32_t NativeNavRaycast(const float* startXyz, const float* endXyz, const uint32_t agent, float* outHit)
		{
			WorldNavigation* const navigation{ GetNavigation() };
			if (navigation == nullptr || startXyz == nullptr || endXyz == nullptr)
			{
				return -1;
			}
			const nav::NavRaycastHit hit{ navigation->Raycast(Vector3f{ startXyz[0], startXyz[1], startXyz[2] },
				Vector3f{ endXyz[0], endXyz[1], endXyz[2] }, agent) };
			if (hit.status != nav::NavQueryStatus::Success)
			{
				return -2;
			}
			if (outHit != nullptr)
			{
				outHit[0] = hit.fraction;
				outHit[1] = hit.normal.GetX();
				outHit[2] = hit.normal.GetY();
				outHit[3] = hit.normal.GetZ();
			}
			return hit.hit ? 1 : 0;
		}

		int32_t NativeNavFindAgentType(const char* nameUtf8)
		{
			WorldNavigation* const navigation{ GetNavigation() };
			if (navigation == nullptr || nameUtf8 == nullptr)
			{
				return -1;
			}
			uint32_t agent{ 0 };
			return navigation->FindAgentType(StringView{ reinterpret_cast<const char8_t*>(nameUtf8) }, agent) ? static_cast<int32_t>(agent) : -1;
		}

		int32_t NativeNavRebuild()
		{
			WorldNavigation* const navigation{ GetNavigation() };
			if (navigation == nullptr)
			{
				return -1;
			}
			return navigation->Rebuild() ? 1 : 0;
		}

		int32_t NativeCharacterGetGroundState(uint64_t entityId, int32_t* outState)
		{
			WorldPhysicsAttachment* const physics{ GetPhysicsAttachment() };
			PhysicsGroundState state{};
			if (physics == nullptr || outState == nullptr
				|| !physics->TryGetCharacterGroundState(EntityHandle{ entityId }, state))
			{
				return 0;
			}
			*outState = static_cast<int32_t>(state);
			return 1;
		}

		//--- プロファイリング(native api)。ゾーンは begin/end 対(managed が RAII を跨げないため)---

		int32_t NativeIsProfilerActive()
		{
			return ZEN_PROFILE_ACTIVE;
		}

		void NativeProfileScriptBegin(const char* nameUtf8, int32_t nameLength)
		{
			Profiler::BeginDynamicZone(nameUtf8, static_cast<size_t>(nameLength));
		}

		void NativeProfileScriptEnd()
		{
			Profiler::EndDynamicZone();
		}

		//--- コンソールコマンド(play mode)。静的自己登録(Scripting は whole-archive 対象) ---
		// 実行モードの開始は二世界 PIE の `play`(PlaySessionSubsystem→EnterPlay)が担う。ここに残す
		// `script.stop` は世界切替を伴わない素の play-mode 落とし(接続時に editor world のスクリプトを凍結する)。

		zen::ConsoleCommand g_cmdScriptStop{
			u8"script.stop",
			u8"C# スクリプトを edit mode にする(OnUpdate 停止。接続時の初期化用=世界切替は伴わない)",
			[](Span<const StringView>)
			{
				if (g_scriptHostImpl != nullptr && g_scriptHostImpl->running)
				{
					g_scriptHostImpl->managed.setPlayMode(0);
				}
			}
		};

		zen::ConsoleCommand g_cmdScriptStats{
			u8"script.stats",
			u8"スクリプト処理負荷の集計を一覧してリセットする(型別の呼び出し回数/合計/最大 ms)",
			[](Span<const StringView>)
			{
				if (g_scriptHostImpl != nullptr && g_scriptHostImpl->running
					&& g_scriptHostImpl->managed.dumpStats != nullptr)
				{
					g_scriptHostImpl->managed.dumpStats();
				}
			}
		};

		zen::ConsoleCommand g_cmdScriptDebugger{
			u8"script.debugger",
			u8"managed デバッガの attach を要求する(Visual Studio の JIT ダイアログ=Debugger.Launch)",
			[](Span<const StringView>)
			{
				if (g_scriptHostImpl != nullptr && g_scriptHostImpl->running
					&& g_scriptHostImpl->managed.launchDebugger != nullptr)
				{
					g_scriptHostImpl->managed.launchDebugger();
				}
			}
		};

		zen::ConsoleCommand g_cmdScriptTasks{
			u8"script.tasks",
			u8"未完了の ZnTask を一覧する(発行元スクリプト・待ち理由・経過フレーム)",
			[](Span<const StringView>)
			{
				if (g_scriptHostImpl != nullptr && g_scriptHostImpl->running
					&& g_scriptHostImpl->managed.dumpTasks != nullptr)
				{
					g_scriptHostImpl->managed.dumpTasks();
				}
			}
		};

		/**
		* 既定の managed ディレクトリ解決 = exe の場所から <binaries>/managed(構成非依存の managed 出力)。
		* 別の場所を読ませるときは ScriptHostDesc::managedDirectory で明示する(環境変数では切り替えない)。
		*/
		[[nodiscard]] std::filesystem::path DefaultManagedDirectory()
		{
			wchar_t exePath[MAX_PATH]{};
			GetModuleFileNameW(nullptr, exePath, MAX_PATH);
			// <binaries>/win64/<config>/Zen-*.exe → <binaries>/managed
			return std::filesystem::path{ exePath }.parent_path().parent_path().parent_path() / L"managed";
		}

		//--- World の構造変更 → managed(編集世界の sink と game world の購読で共有) ---

		void ForwardEntityDestroyed(ScriptHost::Impl& impl, const EntityHandle id)
		{
			if (impl.running)
			{
				impl.managed.onEntityDestroyed(static_cast<uint64_t>(id));
			}
		}

		/**
		* スクリプトのアンカーを managed へ渡す**唯一の関数**(Docs/Design/LevelTransition.md §2.1)。値はアンカーが持つ
		* (ScriptComponent::GetFields)。managed 側は (entity, アンカー) で upsert する = 初回はインスタンス生成、2 回目以降は値の再適用。
		* 編集世界の sink も Play 用の World の購読も、アンカーの追加と値の置き換えはここを通す。
		*/
		void DeliverScript(ScriptHost::Impl& impl, const EntityHandle id, const ScriptComponent& anchor)
		{
			if (!impl.running)
			{
				return;
			}
			const Span<const std::byte> fields{ anchor.GetFields() };
			impl.managed.onScriptAttached(static_cast<uint64_t>(id),
				reinterpret_cast<const char*>(anchor.GetScriptType().c_str()),
				reinterpret_cast<const uint8_t*>(fields.data()), static_cast<int32_t>(fields.size()), anchor.GetComponentHandle().serial);
		}

		void ForwardComponentAdded(ScriptHost::Impl& impl, const EntityHandle id, EntityComponent& component)
		{
			if (const ScriptComponent* script{ Cast<ScriptComponent>(&component) })
			{
				DeliverScript(impl, id, *script);
			}
		}

		void ForwardAttachBatch(ScriptHost::Impl& impl, const bool begin)
		{
			if (impl.running)
			{
				if (begin)
				{
					impl.managed.beginAttachBatch();
				}
				else
				{
					impl.managed.endAttachBatch();
				}
			}
		}

		void ForwardComponentRemoving(ScriptHost::Impl& impl, const EntityHandle id, EntityComponent& component)
		{
			if (const ScriptComponent* script{ Cast<ScriptComponent>(&component) };
				script != nullptr && impl.running)
			{
				impl.managed.onScriptDetached(static_cast<uint64_t>(id),
					reinterpret_cast<const char*>(script->GetScriptType().c_str()), component.GetComponentHandle().serial);
			}
		}

		/**
		* 二世界 PIE の game world の購読(World の変化を managed へ伝える役だけ)。sink の残りの役割
		* (SceneSync の振り分け・play/stop の通知)は持たない — 複製されたスクリプトは EnterPlay の移送で
		* 作られ、play の開始/停止も EnterPlay/ExitPlay が直接通知する。購読は移送の後に付けるので、
		* 複製されたアンカーを二重に生成しない。値・バッチの受け取りは編集世界の sink と同じ(DeliverScript / ForwardAttachBatch)。
		*/
		class ScriptPlayWorldObserver final : public WorldObserver
		{
		public:
			explicit ScriptPlayWorldObserver(ScriptHost::Impl& impl) noexcept : _impl{ impl } {}

			void OnEntityDestroyed(EntityHandle id, Entity& /*entity*/) override { ForwardEntityDestroyed(_impl, id); }
			void OnComponentAdded(EntityHandle id, Entity& /*entity*/, EntityComponent& component) override
			{
				ForwardComponentAdded(_impl, id, component);
			}
			void OnComponentRemoving(EntityHandle id, Entity& /*entity*/, EntityComponent& component) override
			{
				ForwardComponentRemoving(_impl, id, component);
			}
			void OnScriptValuesChanged(EntityHandle id, Entity& /*entity*/, ScriptComponent& anchor) override
			{
				DeliverScript(_impl, id, anchor);
			}
			void OnAttachBatchBegin() override { ForwardAttachBatch(_impl, true); }
			void OnAttachBatchEnd() override { ForwardAttachBatch(_impl, false); }

		private:
			ScriptHost::Impl& _impl;
		};

		/** game world の購読を外す(冪等)。game world はこれより長生きしている前提(World dtor は購読の外し漏れを検査する)。 */
		void DetachPlayWorldObserver(ScriptHost::Impl& impl)
		{
			if (impl.observedPlayWorld != nullptr && impl.playWorldObserver)
			{
				impl.observedPlayWorld->RemoveObserver(*impl.playWorldObserver);
			}
			impl.observedPlayWorld = nullptr;
		}

		void AttachPlayWorldObserver(ScriptHost::Impl& impl, World& gameWorld)
		{
			if (impl.observedPlayWorld == &gameWorld)
			{
				return;
			}
			DetachPlayWorldObserver(impl);
			if (!impl.playWorldObserver)
			{
				impl.playWorldObserver = std::make_unique<ScriptPlayWorldObserver>(impl);
			}
			gameWorld.AddObserver(*impl.playWorldObserver);
			impl.observedPlayWorld = &gameWorld;
		}

		/**
		* World 添付用 sink(ScriptHost への転送だけを行う)。ホストより先に detach される前提。
		* WorldObserver として World を購読する(ctor/dtor の RAII 登録)ため、SceneSync を経ない
		* 直接操作(ScriptComponent の AddComponent/DestroyComponent・World::DestroyEntity)でも
		* managed インスタンスが追従する。
		*/
		class ScriptHostSink final : public ScriptComponentSink
		{
		public:
			explicit ScriptHostSink(ScriptHost::Impl& impl) noexcept
				: ScriptComponentSink{ impl.editorWorld } // World& を基底(WorldSubsystem)へ
				, _impl{ impl }
			{
				_impl.editorWorld.AddObserver(*this);
			}

			~ScriptHostSink() override
			{
				_impl.editorWorld.RemoveObserver(*this);
			}

			// play/stop は per-world サブシステムのライフサイクルで受ける(UE の UWorld::BeginPlay 相当の locus)。
			// この World の Subsystems().BeginPlay()/EndPlay() が呼ばれると、managed の play-mode が切り替わる
			// (OnEnable/OnUpdate ⇄ OnDisable)。EngineLoop 側で ScriptHost を個別に叩く必要はない。
			void BeginPlay() override
			{
				if (_impl.running)
				{
					_impl.managed.setPlayMode(1);
				}
			}

			void EndPlay() override
			{
				if (_impl.running)
				{
					_impl.managed.setPlayMode(0);
				}
			}

			[[nodiscard]] bool IsScriptType(StringView typeName) const override
			{
				return _impl.running && _impl.managed.isScriptType(ToUtf8(typeName).c_str()) != 0;
			}

			void OnScriptAttached(EntityHandle entity, StringView typeName, Span<const std::byte> fields, ComponentHandle anchor) override
			{
				if (_impl.running)
				{
					_impl.managed.onScriptAttached(static_cast<uint64_t>(entity), ToUtf8(typeName).c_str(),
						reinterpret_cast<const uint8_t*>(fields.data()), static_cast<int32_t>(fields.size()), anchor.serial);
				}
			}

			void OnScriptDetached(EntityHandle entity, StringView typeName, ComponentHandle anchor) override
			{
				if (_impl.running)
				{
					_impl.managed.onScriptDetached(static_cast<uint64_t>(entity), ToUtf8(typeName).c_str(), anchor.serial);
				}
			}

			//--- WorldObserver: World の直接操作でも managed 側を追従させる(Play 用の World の購読と同じ関数) ---

			void OnEntityDestroyed(EntityHandle id, Entity& /*entity*/) override { ForwardEntityDestroyed(_impl, id); }

			void OnComponentAdded(EntityHandle id, Entity& /*entity*/, EntityComponent& component) override
			{
				ForwardComponentAdded(_impl, id, component);
			}

			void OnComponentRemoving(EntityHandle id, Entity& /*entity*/, EntityComponent& component) override
			{
				ForwardComponentRemoving(_impl, id, component);
			}

			void OnScriptValuesChanged(EntityHandle id, Entity& /*entity*/, ScriptComponent& anchor) override
			{
				DeliverScript(_impl, id, anchor);
			}

			void OnAttachBatchBegin() override { ForwardAttachBatch(_impl, true); }
			void OnAttachBatchEnd() override { ForwardAttachBatch(_impl, false); }

		private:
			ScriptHost::Impl& _impl;
		};
	}

	ScriptHost::ScriptHost(World& world, TickScheduler& tickScheduler)
		: _impl{ std::make_unique<Impl>(world, tickScheduler) }
	{
	}

	ScriptHost::~ScriptHost()
	{
		Shutdown();
	}

	bool ScriptHost::Initialize(const ScriptHostDesc& desc)
	{
		ZEN_CHECK(!_impl->running);
		ZEN_CHECK(g_scriptHostImpl == nullptr); // ホストはプロセスに 1 つ(native api がグローバル経由のため)

		// ---- パス解決(ZenManaged は構成非依存の <binaries>/managed に置かれる)。 ----
		const std::filesystem::path managedDir{ desc.managedDirectory.empty()
			? DefaultManagedDirectory()
			: std::filesystem::path{ desc.managedDirectory } };
		const std::filesystem::path assemblyPath{ managedDir / L"ZenManaged.dll" };
		const std::filesystem::path configPath{ managedDir / L"ZenManaged.runtimeconfig.json" };
		// self-contained 配布形(publish-selfcontained.ps1 の出力)は hostfxr ごと同梱される。
		// 同梱 hostfxr があればそれを使い、マシンの共有 .NET には一切依存しない(パッケージ配布の形)。
		const std::filesystem::path bundledHostfxr{ managedDir / L"hostfxr.dll" };
		const std::filesystem::path bundleAppPath{ managedDir / L"ZenManagedBundle.dll" };
		const bool selfContained{ std::filesystem::exists(bundledHostfxr) && std::filesystem::exists(bundleAppPath) };
		if (!std::filesystem::exists(assemblyPath) || (!selfContained && !std::filesystem::exists(configPath)))
		{
			ZEN_LOG(LogScripting, Warning,
				u8"ZenManaged.dll が見つかりません(スクリプト無しで続行): {Dir}",
				StringView{ managedDir.u8string().c_str() });
			return false;
		}

		// ---- hostfxr のロード(self-contained=同梱、それ以外=nethost でマシン解決)。 ----
		if (selfContained)
		{
			_impl->hostfxrModule = LoadLibraryW(bundledHostfxr.c_str());
		}
		else
		{
			wchar_t hostfxrPath[MAX_PATH]{};
			size_t hostfxrPathSize{ MAX_PATH };
			if (get_hostfxr_path(hostfxrPath, &hostfxrPathSize, nullptr) != 0)
			{
				ZEN_LOG(LogScripting, Warning, u8".NET ランタイムが見つかりません(hostfxr 解決失敗。スクリプト無しで続行)");
				return false;
			}
			_impl->hostfxrModule = LoadLibraryW(hostfxrPath);
		}
		if (_impl->hostfxrModule == nullptr)
		{
			ZEN_LOG(LogScripting, Warning, u8"hostfxr のロードに失敗しました");
			return false;
		}
		const auto initConfig{ reinterpret_cast<hostfxr_initialize_for_runtime_config_fn>(
			GetProcAddress(_impl->hostfxrModule, "hostfxr_initialize_for_runtime_config")) };
		const auto initCommandLine{ reinterpret_cast<hostfxr_initialize_for_dotnet_command_line_fn>(
			GetProcAddress(_impl->hostfxrModule, "hostfxr_initialize_for_dotnet_command_line")) };
		const auto getDelegate{ reinterpret_cast<hostfxr_get_runtime_delegate_fn>(
			GetProcAddress(_impl->hostfxrModule, "hostfxr_get_runtime_delegate")) };
		_impl->hostfxrClose = reinterpret_cast<hostfxr_close_fn>(GetProcAddress(_impl->hostfxrModule, "hostfxr_close"));
		if (initConfig == nullptr || initCommandLine == nullptr || getDelegate == nullptr || _impl->hostfxrClose == nullptr)
		{
			ZEN_LOG(LogScripting, Warning, u8"hostfxr のエントリポイント解決に失敗しました");
			return false;
		}

		// ---- CoreCLR 初期化 + load_assembly_and_get_function_pointer。
		//      self-contained は runtimeconfig 経由で初期化できない(includedFrameworks 非対応)ため、
		//      同梱アプリ(ZenManagedBundle.dll)を錨に initialize_for_dotnet_command_line を使う公式パターン。
		//      アプリ本体は実行しない(delegate 取得のみ)。 ----
		const ManagedDiagnosticsOverride diagnosticsOverride{ !desc.enableManagedDiagnostics };
		if (!desc.enableManagedDiagnostics && !diagnosticsOverride.IsActive())
		{
			ZEN_LOG(LogScripting, Error, u8".NET の診断の口を閉じる設定ができませんでした(スクリプト無しで続行)");
			return false;
		}
		int32_t initResult{ 0 };
		if (selfContained)
		{
			const wchar_t* argv[]{ bundleAppPath.c_str() };
			initResult = initCommandLine(1, argv, nullptr, &_impl->hostContext);
		}
		else
		{
			initResult = initConfig(configPath.c_str(), nullptr, &_impl->hostContext);
		}
		// hostfxr の成功コードは 3 つある(hostfxr.h の initialize_for_runtime_config の説明を参照)。
		//   0 = Success / 1 = Success_HostAlreadyInitialized / 2 = Success_DifferentRuntimeProperties
		// 2 は「既にランタイムが立っており、要求したプロパティが既存と食い違う」= 初期化としては成功で、
		// 差分を受け入れるかは呼び出し側の判断。Zen は同一プロセスで 1 つのランタイムしか使わない
		// (同梱の ZenManaged を同じ設定で立てるだけ)ので、差分は受理して警告に留める。
		// これを失敗扱いにすると、同一プロセスでホストを立て直す経路(テスト・self-contained 切替)が
		// 2 回目以降ロードできなくなる。
		constexpr int32_t kHostSuccess{ 0 };
		constexpr int32_t kHostAlreadyInitialized{ 1 };
		constexpr int32_t kHostDifferentRuntimeProperties{ 2 };
		if (initResult != kHostSuccess && initResult != kHostAlreadyInitialized
			&& initResult != kHostDifferentRuntimeProperties)
		{
			ZEN_LOG(LogScripting, Warning, u8"CoreCLR の初期化に失敗しました(hr={Result})", initResult);
			return false;
		}
		if (initResult == kHostDifferentRuntimeProperties)
		{
			ZEN_LOG(LogScripting, Warning,
				u8"既存の CoreCLR ランタイムとプロパティが異なります(既存の設定で続行します)");
		}
		if (selfContained)
		{
			ZEN_LOG(LogScripting, Info, u8"self-contained .NET ランタイムで起動します: {Dir}",
				StringView{ managedDir.u8string().c_str() });
		}
		void* loadAssemblyRaw{ nullptr };
		if (getDelegate(_impl->hostContext, hdt_load_assembly_and_get_function_pointer, &loadAssemblyRaw) != 0
			|| loadAssemblyRaw == nullptr)
		{
			ZEN_LOG(LogScripting, Warning, u8"CoreCLR delegate の取得に失敗しました");
			return false;
		}
		const auto loadAssembly{ reinterpret_cast<load_assembly_and_get_function_pointer_fn>(loadAssemblyRaw) };

		ScriptBootFn boot{ nullptr };
		if (loadAssembly(assemblyPath.c_str(), L"ZenManaged.ScriptHost, ZenManaged", L"Boot",
				UNMANAGEDCALLERSONLY_METHOD, nullptr, reinterpret_cast<void**>(&boot)) != 0
			|| boot == nullptr)
		{
			ZEN_LOG(LogScripting, Warning, u8"ZenManaged.ScriptHost.Boot の解決に失敗しました");
			return false;
		}

		// ---- 関数ポインタ表の交換(以後の境界横断はこの表のみ=毎フレームの marshalling ゼロ)。 ----
		_impl->nativeApi.interopVersion = kScriptInteropVersion;
		_impl->nativeApi.log = &NativeLog;
		_impl->nativeApi.getLocalTransform = &NativeGetLocalTransform;
		_impl->nativeApi.setLocalTransform = &NativeSetLocalTransform;
		_impl->nativeApi.createEntity = &NativeCreateEntity;
		_impl->nativeApi.destroyEntity = &NativeDestroyEntity;
		_impl->nativeApi.setParent = &NativeSetParent;
		_impl->nativeApi.findEntityByName = &NativeFindEntityByName;
		_impl->nativeApi.addScriptComponent = &NativeAddScriptComponent;
		_impl->nativeApi.removeScriptComponent = &NativeRemoveScriptComponent;
		_impl->nativeApi.addComponentByTypeName = &NativeAddComponentByTypeName;
		_impl->nativeApi.loadAsset = &NativeLoadAsset;
		_impl->nativeApi.getAssetState = &NativeGetAssetState;
		_impl->nativeApi.hasComponent = &NativeHasComponent;
		_impl->nativeApi.componentGetField = &NativeComponentGetField;
		_impl->nativeApi.componentSetField = &NativeComponentSetField;
		_impl->nativeApi.componentGetAssetRef = &NativeComponentGetAssetRef;
		_impl->nativeApi.componentSetAssetRef = &NativeComponentSetAssetRef;
		_impl->nativeApi.spawnPrefab = &NativeSpawnPrefab;
		_impl->nativeApi.findPlayerStart = &NativeFindPlayerStart;
		_impl->nativeApi.effectSetInput = &NativeEffectSetInput;
		_impl->nativeApi.inputBindEntity = &NativeInputBindEntity;
		_impl->nativeApi.inputUnbindEntity = &NativeInputUnbindEntity;
		_impl->nativeApi.isEntityAlive = &NativeIsEntityAlive;
		_impl->nativeApi.findComponentInSubtree = &NativeFindComponentInSubtree;
		_impl->nativeApi.isProfilerActive = &NativeIsProfilerActive;
		_impl->nativeApi.profileScriptBegin = &NativeProfileScriptBegin;
		_impl->nativeApi.profileScriptEnd = &NativeProfileScriptEnd;
		_impl->nativeApi.getComponentTypeIds = &NativeGetComponentTypeIds;
		_impl->nativeApi.findComponent = &NativeFindComponent;
		_impl->nativeApi.getComponentTypeId = &NativeGetComponentTypeId;
		_impl->nativeApi.removeComponent = &NativeRemoveComponent;
		_impl->nativeApi.animPlay = &NativeAnimPlay;
		_impl->nativeApi.animStop = &NativeAnimStop;
		_impl->nativeApi.animSetRate = &NativeAnimSetRate;
		_impl->nativeApi.animGetStatus = &NativeAnimGetStatus;
		_impl->nativeApi.animPollEvents = &NativeAnimPollEvents;
		_impl->nativeApi.characterSetVelocity = &NativeCharacterSetVelocity;
		_impl->nativeApi.characterGetState = &NativeCharacterGetState;
		_impl->nativeApi.characterGetGroundState = &NativeCharacterGetGroundState;
		_impl->nativeApi.setEntityVisible = &NativeSetEntityVisible;
		_impl->nativeApi.getEntityVisibility = &NativeGetEntityVisibility;
		_impl->nativeApi.inputSetContextActive = &NativeInputSetContextActive;
		_impl->nativeApi.inputSetContextActiveById = &NativeInputSetContextActiveById;
		_impl->nativeApi.cameraSetTarget = &NativeCameraSetTarget;
		_impl->nativeApi.cameraClearTarget = &NativeCameraClearTarget;
		_impl->nativeApi.cameraCut = &NativeCameraCut;
		_impl->nativeApi.setScriptHardRefs = &NativeSetScriptHardRefs;
		_impl->nativeApi.curveEvaluate = &NativeCurveEvaluate;
		_impl->nativeApi.scriptDataGetInfo = &NativeScriptDataGetInfo;
		_impl->nativeApi.scriptDataCopy = &NativeScriptDataCopy;
		_impl->nativeApi.getGameSettings = &NativeGetGameSettings;
		_impl->nativeApi.collectPlayerStarts = &NativeCollectPlayerStarts;
		_impl->nativeApi.setGameplayOpen = &NativeSetGameplayOpen;
		_impl->nativeApi.materialCollectionSetScalar = &NativeMaterialCollectionSetScalar;
		_impl->nativeApi.materialCollectionSetVector = &NativeMaterialCollectionSetVector;
		_impl->nativeApi.materialCollectionGet = &NativeMaterialCollectionGet;
		_impl->nativeApi.physicsCastRay = &NativePhysicsCastRay;
		_impl->nativeApi.queryCastRay = &NativeQueryCastRay;
		_impl->nativeApi.queryCastBox = &NativeQueryCastBox;
		_impl->nativeApi.materialDynamicCreate = &NativeMaterialDynamicCreate;
		_impl->nativeApi.materialDynamicGetParent = &NativeMaterialDynamicGetParent;
		_impl->nativeApi.materialDynamicSetScalar = &NativeMaterialDynamicSetScalar;
		_impl->nativeApi.materialDynamicSetVector = &NativeMaterialDynamicSetVector;
		_impl->nativeApi.materialDynamicSetTexture = &NativeMaterialDynamicSetTexture;
		_impl->nativeApi.materialDynamicGetScalar = &NativeMaterialDynamicGetScalar;
		_impl->nativeApi.materialDynamicGetVector = &NativeMaterialDynamicGetVector;
		_impl->nativeApi.materialDynamicGetTexture = &NativeMaterialDynamicGetTexture;
		_impl->nativeApi.materialDynamicClear = &NativeMaterialDynamicClear;
		_impl->nativeApi.materialDynamicCopy = &NativeMaterialDynamicCopy;
		_impl->nativeApi.materialDynamicInterpolate = &NativeMaterialDynamicInterpolate;
		_impl->nativeApi.meshSetMaterial = &NativeMeshSetMaterial;
		_impl->nativeApi.meshGetMaterial = &NativeMeshGetMaterial;
		_impl->nativeApi.meshGetNumMaterials = &NativeMeshGetNumMaterials;
		_impl->nativeApi.getGameSeed = &NativeGetGameSeed;
		_impl->nativeApi.collectEntities = &NativeCollectEntities;
		_impl->nativeApi.getEntityStableKey = &NativeGetEntityStableKey;
		_impl->nativeApi.getSpawnSerial = &NativeGetSpawnSerial;
		_impl->nativeApi.inputInject = &NativeInputInject;
		_impl->nativeApi.runtimeOperationReply = &NativeRuntimeOperationReply;
		_impl->nativeApi.getEntityName = &NativeGetEntityName;
		_impl->nativeApi.animPlayBlendSpace = &NativeAnimPlayBlendSpace;
		_impl->nativeApi.animSetBlendParameter = &NativeAnimSetBlendParameter;
		_impl->nativeApi.setCVar = &NativeSetCVar;
		_impl->nativeApi.getCVarSetBy = &NativeGetCVarSetBy;
		_impl->nativeApi.setWindowMode = &NativeSetWindowMode;
		_impl->nativeApi.screenFadeOut = &NativeScreenFadeOut;
		_impl->nativeApi.screenFadeIn = &NativeScreenFadeIn;
		_impl->nativeApi.screenGetFade = &NativeScreenGetFade;
		_impl->nativeApi.cameraPrefetchTarget = &NativeCameraPrefetchTarget;
		_impl->nativeApi.cameraGetPrefetchState = &NativeCameraGetPrefetchState;
		_impl->nativeApi.cameraCancelPrefetch = &NativeCameraCancelPrefetch;
		_impl->nativeApi.navFindPath = &NativeNavFindPath;
		_impl->nativeApi.navFindNearestPoint = &NativeNavFindNearestPoint;
		_impl->nativeApi.navRaycast = &NativeNavRaycast;
		_impl->nativeApi.navFindAgentType = &NativeNavFindAgentType;
		_impl->nativeApi.navRebuild = &NativeNavRebuild;
		_impl->nativeApi.characterTeleport = &NativeCharacterTeleport;
		_impl->nativeApi.physicsGetGravity = &NativePhysicsGetGravity;
		_impl->nativeApi.getActiveWorld = &NativeGetActiveWorld;
		_impl->nativeApi.getEntityWorld = &NativeGetEntityWorld;
		_impl->nativeApi.debugDraw = &NativeDebugDraw;
		_impl->nativeApi.entityGetWorldTransform = &NativeEntityGetWorldTransform;
		_impl->nativeApi.rigidBodyGetPose = &NativeRigidBodyGetPose;
		_impl->nativeApi.physicsTakeOverlapEvents = &NativePhysicsTakeOverlapEvents;
		_impl->nativeApi.physicsCollectOverlaps = &NativePhysicsCollectOverlaps;
		_impl->nativeApi.entityGetParent = &NativeEntityGetParent;
		_impl->nativeApi.physicsCastSphere = &NativePhysicsCastSphere;
		g_scriptHostImpl = _impl.get();
		g_scriptGameThread = std::this_thread::get_id(); // 以後の境界呼び出しはこのスレッド限定(契約)
		if (boot(&_impl->nativeApi, &_impl->managed) != 1
			|| _impl->managed.interopVersion != kScriptInteropVersion
			|| _impl->managed.update == nullptr || _impl->managed.shutdown == nullptr)
		{
			g_scriptHostImpl = nullptr;
			ZEN_LOG(LogScripting, Warning,
				u8"ZenManaged のブートに失敗しました(interop version 不一致=C++/C# のビルドずれの可能性)");
			return false;
		}
		_impl->running = true;

		// ---- ユーザー設定(Docs/Design/UserSettings.md §4)。ゲームアセンブリより前(デバイス・窓の作り方はエンジンの設定だけで決まる)。 ----
		if (_impl->managed.configureUserSettings != nullptr)
		{
			const std::string settingsPath{ reinterpret_cast<const char*>(desc.userSettingsPath.c_str()) };
			_impl->managed.configureUserSettings(
				settingsPath.empty() ? nullptr : settingsPath.c_str(), desc.applyUserSettingsToEngine ? 1 : 0);
		}

		// ---- ゲームアセンブリ(任意)。失敗してもホストは生かす(組み込み型のみで続行)。 ----
		if (!desc.gameAssemblyPath.empty())
		{
			(void)LoadGameAssembly(StringView{ desc.gameAssemblyPath.c_str() });
		}

		// ---- 起動シーケンス(OnAddedToWorld 等)へブレークを張るための attach 待ち(--waitManagedDebugger)。
		//      tick 登録より前=最初のスクリプト実行前に必ず attach の機会がある。 ----
		if (desc.waitForDebuggerSeconds > 0 && _impl->managed.waitForDebugger != nullptr)
		{
			_impl->managed.waitForDebugger(desc.waitForDebuggerSeconds);
		}

		// ---- 毎フレームの境界横断は Update(FrameContext 一括渡し)+LateUpdate の 2 回。
		//      スクリプトのディスパッチ・入力読み・fixed step は managed 内で完結する。 ----
		_impl->updateTick.BindLambda([impl = _impl.get()](const TickInfo& info)
			{
				// 時間はアクティブな World の時計から取る(GameWorld = ワールド時間。デバッグ Pause の止まったフレームは 0。
				// 時計の無い EditorWorld は実時間)。「進めるか」と Pause 要求も渡し、止める入口の判定は managed 側が
				// 行う(Docs/Design/PlayPause.md §3.1)。準備完了の瞬間に止める判定(§5)にも Pause 要求が要る。
				const World* const world{ impl->activeWorld };
				const WorldGameClock* const clock{ world != nullptr ? FindGameClock(*world) : nullptr };
				const float deltaSeconds{ world != nullptr ? WorldDeltaSeconds(*world, info.deltaSeconds) : info.deltaSeconds };
				impl->totalSeconds += deltaSeconds;
				ScriptFrameContext context{};
				context.deltaSeconds = deltaSeconds;
				context.totalSeconds = impl->totalSeconds;
				context.frameNumber = info.frameNumber;
				context.advancing = (world == nullptr || IsGameAdvancing(*world)) ? 1u : 0u;
				context.pauseRequested = (clock != nullptr && clock->IsPauseRequested()) ? 1u : 0u;
				context.tick = clock != nullptr ? clock->Tick() : 0u;
				g_scriptInputState.Snapshot(context);
				if (impl->actionSnapshotFn != nullptr)
				{
					context.actionCount = impl->actionSnapshotFn(
						impl->actionSnapshotUser,
						impl->actionBuffer,
						static_cast<int32_t>(std::size(impl->actionBuffer)));
					context.actions = impl->actionBuffer;
				}
				impl->managed.update(&context);
			});
		_impl->updateTick.SetGroup(TickGroup::Update);
		_impl->updateTick.SetDebugName(u8"Script.Update");
		_impl->tickScheduler.Register(_impl->updateTick);

		_impl->lateUpdateTick.BindLambda([impl = _impl.get()](const TickInfo& info)
			{
				// 止めるかどうかは managed 側(Update で確定した停止状態)が判定する。dt はワールド時間。
				const World* const world{ impl->activeWorld };
				impl->managed.lateUpdate(world != nullptr ? WorldDeltaSeconds(*world, info.deltaSeconds) : info.deltaSeconds);
			});
		_impl->lateUpdateTick.SetGroup(TickGroup::PreRender);
		_impl->lateUpdateTick.SetDebugName(u8"Script.LateUpdate");
		_impl->tickScheduler.Register(_impl->lateUpdateTick);

		// PID は managed デバッガの attach 先(VS: プロセスにアタッチ → .NET Core デバッグ)。
		ZEN_LOG(LogScripting, Info, u8"C# スクリプティングホストを起動しました: {Assembly}(attach 先 PID {Pid})",
			StringView{ assemblyPath.u8string().c_str() }, static_cast<uint32_t>(GetCurrentProcessId()));
		return true;
	}

	bool ScriptHost::LoadGameAssembly(const StringView path)
	{
		if (_impl == nullptr || !_impl->running || _impl->managed.loadGameAssembly == nullptr || path.IsEmpty())
		{
			return false;
		}
		const std::string gamePath{ reinterpret_cast<const char*>(path.GetData()), path.Len() };
		if (_impl->managed.loadGameAssembly(gamePath.c_str()) == 0)
		{
			ZEN_LOG(LogScripting, Warning, u8"ゲームアセンブリのロードに失敗しました: {Path}", path);
			return false;
		}
		return true;
	}

	bool ScriptHost::QueryBootSettings(ScriptBootSettings& outSettings) const
	{
		if (_impl == nullptr || !_impl->running || _impl->managed.queryBootSettings == nullptr)
		{
			return false;
		}
		return _impl->managed.queryBootSettings(&outSettings) != 0;
	}

	void ScriptHost::NotifyMainWindowCreated()
	{
		if (_impl != nullptr && _impl->running && _impl->managed.onMainWindowCreated != nullptr)
		{
			_impl->managed.onMainWindowCreated();
		}
	}

	void ScriptHost::SetWindowModeHandler(const WindowModeFn fn, void* user)
	{
		if (_impl != nullptr)
		{
			_impl->windowModeFn = fn;
			_impl->windowModeUser = user;
		}
	}

	void ScriptHost::SetActionSnapshotProvider(const ScriptActionSnapshotFn fn, void* user)
	{
		if (_impl != nullptr)
		{
			_impl->actionSnapshotFn = fn;
			_impl->actionSnapshotUser = user;
		}
	}

	void ScriptHost::SetInputContextHandler(const ScriptInputContextFn fn, void* user)
	{
		if (_impl != nullptr)
		{
			_impl->inputContextFn = fn;
			_impl->inputContextUser = user;
		}
	}

	void ScriptHost::SetInputInjectHandler(const ScriptInputInjectFn fn, void* user)
	{
		if (_impl != nullptr)
		{
			_impl->inputInjectFn = fn;
			_impl->inputInjectUser = user;
		}
	}

	int32_t ScriptHost::InvokeRuntimeOperation(const uint64_t requestId, const char8_t* nameUtf8, const char8_t* paramsJsonUtf8)
	{
		if (_impl == nullptr || !_impl->running || _impl->managed.runtimeOperation == nullptr || nameUtf8 == nullptr)
		{
			return -1;
		}
		// 同期点の tick を params に注入する(`_tick`)。managed の ZTime.Tick は Update 中に写した「進行中の tick − 1」のままなので、
		// EndSimulation の後(operation の同期点)に呼ばれるここで完了 tick を渡し、game.state / game.hash がその値を返す
		// (Docs/Design/GameVerificationLoop.md §2.1・§3)。時計の無い World は 0。
		const World* const world{ _impl->activeWorld };
		const WorldGameClock* const clock{ world != nullptr ? FindGameClock(*world) : nullptr };
		char prefix[48];
		const int prefixLength{ std::snprintf(prefix, sizeof(prefix), "{\"_tick\":%llu",
			static_cast<unsigned long long>(clock != nullptr ? clock->Tick() : 0u)) };
		std::string params{ prefix, static_cast<size_t>(prefixLength) };
		const std::string_view original{ reinterpret_cast<const char*>(paramsJsonUtf8 != nullptr ? paramsJsonUtf8 : u8"{}") };
		const size_t open{ original.find('{') };
		const size_t close{ original.rfind('}') };
		if (open != std::string_view::npos && close != std::string_view::npos && close > open)
		{
			const std::string_view inner{ original.substr(open + 1, close - open - 1) };
			if (inner.find_first_not_of(" \t\r\n") != std::string_view::npos)
			{
				params += ',';
				params += inner;
			}
		}
		params += '}';
		return _impl->managed.runtimeOperation(requestId, reinterpret_cast<const char*>(nameUtf8), params.c_str());
	}

	void ScriptHost::SetRuntimeOperationReplyHandler(const RuntimeOperationReplyFn fn, void* user)
	{
		if (_impl != nullptr)
		{
			_impl->runtimeOperationReplyFn = fn;
			_impl->runtimeOperationReplyUser = user;
		}
	}

	void ScriptHost::SetInputContextByIdHandler(const ScriptInputContextByIdFn fn, void* user)
	{
		if (_impl != nullptr)
		{
			_impl->inputContextByIdFn = fn;
			_impl->inputContextByIdUser = user;
		}
	}

	void ScriptHost::Shutdown()
	{
		if (_impl == nullptr || !_impl->running)
		{
			return;
		}
		_impl->tickScheduler.Unregister(_impl->updateTick);
		_impl->tickScheduler.Unregister(_impl->lateUpdateTick);
		DetachPlayWorldObserver(*_impl); // ExitPlay を経ずに止まる経路(テスト等)でも game world に購読を残さない
		_impl->managed.shutdown(); // watcher 停止+全インスタンス detach(CoreCLR 自体は unload 不可=プロセス終了まで常駐)
		_impl->running = false;
		g_scriptHostImpl = nullptr;
		if (_impl->hostContext != nullptr && _impl->hostfxrClose != nullptr)
		{
			_impl->hostfxrClose(_impl->hostContext);
			_impl->hostContext = nullptr;
		}
	}

	bool ScriptHost::IsRunning() const noexcept
	{
		return _impl != nullptr && _impl->running;
	}

	void ScriptHost::FixedStep(const World& world, float deltaSeconds)
	{
		// アクティブでない世界(PIE 中の EditorWorld 等)からの呼び出しは無視する。物理は世界ごとに
		// 独立して刻むが、スクリプトホストはプロセスに 1 つで、動くのはアクティブな世界の分だけ。
		if (_impl == nullptr || !_impl->running || _impl->managed.fixedStep == nullptr
			|| _impl->activeWorld != &world)
		{
			return;
		}
		_impl->managed.fixedStep(deltaSeconds);
	}

	void ScriptHost::SetFixedStepExternallyDriven(bool driven)
	{
		if (_impl == nullptr || !_impl->running || _impl->managed.setFixedStepDriven == nullptr)
		{
			return;
		}
		_impl->managed.setFixedStepDriven(driven ? 1 : 0);
	}

	int32_t ScriptHost::GetAssemblyGeneration() const
	{
		if (_impl == nullptr || !_impl->running || _impl->managed.getAssemblyGeneration == nullptr)
		{
			return 0;
		}
		return _impl->managed.getAssemblyGeneration();
	}

	std::unique_ptr<ScriptComponentSink> ScriptHost::CreateSink()
	{
		return std::make_unique<ScriptHostSink>(*_impl);
	}

	void ScriptHost::SetEntityMutatedCallback(InplaceFunction<void(EntityHandle)> callback)
	{
		_impl->onEntityMutated = std::move(callback);
	}

	void ScriptHost::SetResourceManager(ResourceManager& resources)
	{
		_impl->resources = &resources;
	}

	bool ScriptHost::WriteSchemaJson(const char8_t* outPath, const bool includeSelfTestTypes)
	{
		if (!IsRunning() || outPath == nullptr)
		{
			return false;
		}
		return _impl->managed.writeSchemaJson(reinterpret_cast<const char*>(outPath), includeSelfTestTypes ? 1 : 0) != 0;
	}

	IWindowEventListener& ScriptHost::InputListener() noexcept
	{
		return g_scriptInputState; // 静的寿命(InputRouter に Remove が無い規約に合わせる)
	}

	void ScriptHost::SetPlayMode(bool playing)
	{
		if (IsRunning())
		{
			_impl->managed.setPlayMode(playing ? 1 : 0);
		}
	}

	void ScriptHost::EnterPlay(World& gameWorld, Span<const EntityHandleRemap> remap, Span<const ComponentHandleRemap> components)
	{
		if (!IsRunning())
		{
			_impl->activeWorld = &gameWorld; // スクリプト無し運転でも解決先は game へ揃える(呼び側の一貫性)
			return;
		}
		// editor id / game id の平坦配列(managed は _instances に在る editor id だけ移送する)。
		std::vector<uint64_t> editorIds{};
		std::vector<uint64_t> gameIds{};
		editorIds.reserve(remap.size());
		gameIds.reserve(remap.size());
		for (const EntityHandleRemap& pair : remap)
		{
			editorIds.push_back(static_cast<uint64_t>(pair.src));
			gameIds.push_back(static_cast<uint64_t>(pair.dst));
		}
		const int32_t count{ static_cast<int32_t>(editorIds.size()) };
		// ① editor インスタンスを退避+detach(active world はまだ editor=OnDisable/OnDetach が editor へ解決)。
		_impl->managed.detachEditorInstances(editorIds.data(), count);
		// ② 解決先を game へ切替えてから game クローンを attach(OnAttach/OnEnable が game world へ解決)。
		_impl->activeWorld = &gameWorld;
		std::vector<uint64_t> componentSrc{};
		std::vector<uint64_t> componentDst{};
		componentSrc.reserve(components.size());
		componentDst.reserve(components.size());
		for (const ComponentHandleRemap& pair : components)
		{
			componentSrc.push_back(pair.src.serial);
			componentDst.push_back(pair.dst.serial);
		}
		_impl->managed.attachGameInstances(editorIds.data(), gameIds.data(), count,
			componentSrc.data(), componentDst.data(), static_cast<int32_t>(componentSrc.size()));
		// ②' game world を購読する(移送の後=複製されたアンカーは移送が扱い、以後の直接操作 — Entity の破棄・
		//     AddScript・スクリプト付き Prefab の生成 — だけが observer 経由で managed に届く)。OnEnable より前に付ける。
		AttachPlayWorldObserver(*_impl, gameWorld);
		// ③ play mode 有効化(game インスタンスの OnEnable/OnUpdate 開始)。
		_impl->managed.setPlayMode(1);
	}

	void ScriptHost::ExitPlay()
	{
		if (IsRunning())
		{
			// ① play 停止(game インスタンスの OnDisable + ZnTask cancel。active world はまだ game)。
			_impl->managed.setPlayMode(0);
			// ② game クローンを破棄(OnDetach が game world へ解決)。
			_impl->managed.detachGameInstances();
			// ②' game world の購読を外す(この後 game world は EndPlay/破棄される。editor へ戻す前に外す)。
			DetachPlayWorldObserver(*_impl);
			// ③ 解決先を editor へ戻してから editor を退避 blob から復元(OnAttach が editor world へ解決)。
			_impl->activeWorld = &_impl->editorWorld;
			_impl->managed.restoreEditorInstances();
		}
		else
		{
			_impl->activeWorld = &_impl->editorWorld;
		}
	}
}
