#include <ZnEntry/EngineLoop.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/WorldPlacedGenerationAdoption.h>
#include <ZnEngine/Camera/WorldCameraAttachment.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/Debug/EditorIconRegistry.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h>
#include <ZnEngine/Input/WorldInputAttachment.h>
#include <ZnEngine/Terrain/WorldTerrainGenerationAdoption.h>
#include <ZnInput/InputArbiter.h>
#include <ZnNavigationIntegration/WorldNavigation.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnRenderIntegration/DevContent.h>
#include <ZnRenderIntegration/WorldPartitionRenderSink.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnScripting/ScriptHost.h>
#include <ZnWorldPartition/WorldPartitionSubsystem.h>

namespace zen
{
	void EngineLoop::RegisterStandardSets()
	{
		// コンポーネント可視化(配置ギズモ)の標準セットを登録(明示登録。factory と同じ流儀)。
		RegisterEngineVisualizers(*_resourceManager);

		// エディタ開発アイコン(型 → グリフ/色)の標準セットを登録(可視化層と同じ流儀の宣言的登録)。
		RegisterEngineEditorIcons();

		// 描画結線 binder(component 型 → render feature)の標準セットを登録(同じ流儀の明示登録)。
		// World ごとの RenderSceneBinder はこの登録簿から自分用の binder 群を生成する。
		RegisterEngineComponentRenderBinders();

		// World の per-world サブシステム(描画/物理/アニメ)の標準セットを登録する(GameWorld と共通の
		// ヘルパ=二重管理を避ける)。生成/初期化は下の InitializeWorldSubsystems(sink 登録の後)。
		RegisterWorldSubsystems(_worldContext.Editor());
	}

	void EngineLoop::RegisterWorldSubsystems(World& world)
	{
		// 標準 per-world セット。**render を最初に Register**(破棄は登録の逆順=render が最後に死ぬ。
		// physics/anim/script の書き戻しが参照する binding が生存する)。
		// 地形の世代切り替えの採用判断(ResourceGenerationSwap.md)だけはさらに前 = 消費者(描画 binder / 物理)の
		// Unregister が生きている本体へ届く(FrameBegin 位相で描画・物理より前に判断する)。
		world.Subsystems().Register<WorldTerrainGenerationAdoption>(&_tickScheduler, *_resourceManager);
		world.Subsystems().Register<WorldPlacedGenerationAdoption>(&_tickScheduler, *_resourceManager);
		world.Subsystems().Register<WorldRenderAttachment>(*_renderSystem, *_resourceManager);
		world.Subsystems().Register<WorldPhysicsAttachment>(&_tickScheduler);
		// ボディ無しの空間クエリ(床スナップ/配置/静的レイ)。物理の形状登録簿を共有するので physics の後に登録
		// (破棄は逆順=query が先に死ぬ)。編集操作は結果を即座に使うのでメッシュ形状は同期構築(tasks=null)。
		// ナビメッシュ(Docs/Design/Navigation.md N2): `nav.build` で衝突形状から作り直し、`nav.draw 1` で辺を描く。
		world.Subsystems().Register<WorldNavigation>(&_tickScheduler);
		// World Partition(Docs/Design/WorldPartition.md §14): 分割したレベルのセルを source(既定 = メインの描画カメラ)の近くだけ
		// World へ出す。FrameBegin で回る。render の後に登録 = 破棄は render より先(静的ジオメトリの受け手が生きている間に外す)。
		world.Subsystems().Register<WorldPartitionSubsystem>(&_tickScheduler);
		world.Subsystems().Register<WorldAnimationAttachment>(&_tickScheduler, *_resourceManager);
		// 入力: PlayerInputComponent の InputMappingContext を要求として調停者へ宣言し、Play 中だけ積まれる(Docs/Design/Input.md)。
		world.Subsystems().Register<WorldInputAttachment>(_inputArbiter.get(), _resourceManager.get());
		// カメラ: View ごとの CameraDirector(視点の唯一の書き手)。実行側 client / C# / Sequence がここを叩く。
		world.Subsystems().Register<WorldCameraAttachment>();
		// 起動構成(Experience / GameRules の既定。Docs/Design/GameFramework.md §3)。C# の GameSession が Play 開始時に読む。
		world.Subsystems().Register<WorldGameSettings>();
		// ゲーム用シミュレーションの門(GameFramework.md §4)。C# の GameSession が起動中は閉じ、準備完了で開く。
		world.Subsystems().Register<WorldGameplayGate>();
	}

	void EngineLoop::InitializeWorldSubsystems(World& world)
	{
		// 依存順に生成・初期化する(手書き detach は撤廃=Deinitialize が逆順)。
		const bool ok{ world.Subsystems().Initialize() };
		ZEN_ASSERT_MSG(ok, u8"per-world サブシステムの初期化に失敗(依存欠落/循環)");
		(void)ok;

		// 生成後の結線(グローバルサービス/コールバックの注入=インスタンスが存在してから)。
		// DrawPacket 収集の並列化(チャンク分割)に使う TaskSystem を注入する(null なら逐次のまま)。
		WorldRenderAttachment& render{ world.Subsystems().GetRequired<WorldRenderAttachment>() };
		render.Scene().GetMeshFeature().SetTaskSystem(_taskSystem.get());
		render.Scene().GetRiverFeature().SetTaskSystem(_taskSystem.get()); // 川の流れの焼き(LBM)をワーカーへ(River.md §7)
		render.Binding().Bridge().SetTaskSystem(_taskSystem.get()); // 地形の世代切り替え: bulk 読みをワーカーへ(ResourceGenerationSwap.md §2.2)
		// ナビメッシュの部分更新(動く障害物など)をワーカーへ(Docs/Design/Navigation.md §6)。
		world.Subsystems().GetRequired<WorldNavigation>().SetTaskSystem(_taskSystem.get());
		// World Partition: エンティティの塊の spawn に資源、静的ジオメトリ(Entity を作らない個体)を描画へ届ける受け手、
		// 既定の source(メインの描画カメラ)。
		{
			WorldPartitionSubsystem& partition{ world.Subsystems().GetRequired<WorldPartitionSubsystem>() };
			partition.SetResourceManager(_resourceManager.get());
			(void)partition.RegisterStaticGeometrySink(&render.PartitionSink());
			partition.SetViewSourceProvider([this](Vector3f& outPosition)
			{
				const ViewportContext* const context{ _viewports.get(_mainViewportId) };
				const CameraState* const camera{ context != nullptr ? context->Camera() : nullptr };
				if (camera == nullptr)
				{
					return false;
				}
				outPosition = camera->position;
				return true;
			});
		}
		// Dynamic 剛体の transform 書き戻しは TransformComponent::SetLocalTransform(MarkChanged 内蔵)を
		// 通るため、描画への push 結線(旧 SetEntityMovedCallback → SyncEntity)は不要になった。
		// binder の PreRender flush(Tick 内)が変更リストを消費して同期する。
		World* worldPtr{ &world };
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		// メッシュ形状(凸包/トライメッシュ)の構築をワーカーへ(Collision.md §3-3-a。null なら同期構築)。
		physics.SetTaskSystem(_taskSystem.get());
		// 焼き込み配置の衝突体(PlacedInstancesComponent)が product/型メッシュを Guid で観測するため。
		physics.SetResourceManager(_resourceManager.get());
		// 固定ステップの刻みを物理のアキュムレータ 1 本に統一する(スクリプト側の自前アキュムレータは止める)。
		// 各固定ステップは「スクリプトの FixedStep → 物理ステップ」の順で必ず 1:1 に対になる。
		// ScriptHost はプロセスに 1 つなので、アクティブでない世界(PIE 中の EditorWorld)からの
		// 呼び出しは ScriptHost::FixedStep が世界を照合して弾く。
		if (_scriptHost)
		{
			ScriptHost* scriptHost{ _scriptHost.get() };
			physics.SetPreStepCallback(
				[scriptHost, worldPtr](float fixedDeltaSeconds)
				{ scriptHost->FixedStep(*worldPtr, fixedDeltaSeconds); });
			_scriptHost->SetFixedStepExternallyDriven(true);
		}
	}

	void EngineLoop::InitEditorWorld()
	{
		// 全 per-world サブシステムを依存順に生成・初期化し、TaskSystem 注入と physics→描画 push を
		// 結線する(GameWorld と共通のヘルパ)。
		InitializeWorldSubsystems(_worldContext.Editor());

		WorldRenderAttachment& render{ _worldContext.Editor().Subsystems().GetRequired<WorldRenderAttachment>() };
		// dev の既定マテリアル(fallback)を用意(一時的 dev content。GPU 化はブリッジ経由。
		// EditorWorld のみ=global ResourceManager への固定 Guid 登録なので 1 回だけ)。
		CreateDevMaterialContent(*_resourceManager, *_renderSystem, render.Bridge());
	}
}
