#include <ZnEditorRuntime/TerrainBrushSubsystem.h>

#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(Register/Send の型キー)
#include <ZnEditorRuntime/SceneSyncSubsystem.h>

#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Components/TerrainSplineComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnEngine/Foliage/FoliageScatter.h> // TerrainHeightSampler(物理高さ = 編集で更新される方を読む)
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/TerrainEditSession.h>
#include <ZnRenderer/TerrainErosionBake.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnTerrainCook/EditLayerCompose.h> // kTerrainEditLayerDefaultHeightUnit
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/StringParse.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h> // Math::Pi / TwoPi(植生ブラシの乱数配置)

#include <algorithm>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTerrainBrush, Info, All);
		constexpr uint32_t kN{ kTerrainSamplesPerNode };
		constexpr size_t kSamples{ static_cast<size_t>(kN) * kN };

		// terrain.probe <x> <z>: 編集後の物理(Jolt HeightField)と CPU 高さ場を同じ点で読み、ログへ出す
		// (実機検証用。要求は次の Update で主スレッドが処理する)。
		bool g_probePending{ false };
		bool g_probeUseLastStamp{ false };
		float g_probeX{ 0.0f };
		float g_probeZ{ 0.0f };
		zen::ConsoleCommand g_cmdTerrainProbe{
			u8"terrain.probe",
			u8"terrain.probe [<x> <z>]: 地形の物理レイキャスト高さと CPU 高さ場を比較出力する(引数省略=直前のブラシ位置)",
			[](Span<const StringView> args)
			{
				g_probeUseLastStamp = args.size() < 2; // 引数省略 = 直前スタンプ位置
				g_probeX = args.size() > 0 ? ParseFloatOr(args[0], 0.0f) : 0.0f;
				g_probeZ = args.size() > 1 ? ParseFloatOr(args[1], 0.0f) : 0.0f;
				g_probePending = true;
			}
		};

		// カーソル UV → ワールドレイ(TAA ジッタ前の viewProj。ViewRayFromUv)。
		void RayFromUv(const Matrix44f& invViewProj, const CameraState& camera, float u, float v, Vector3f& outOrigin, Vector3f& outDir)
		{
			const ViewRay ray{ ViewRayFromUv(invViewProj, camera.position, camera.Forward(),
				camera.projection == CameraProjection::Orthographic, u, v) };
			outOrigin = ray.origin;
			outDir = ray.direction;
		}

		// ブラシ / 侵食の対象になる地形 = Entity の最初の TerrainComponent で、資産がロード済みかつ GPU 実体(FindTerrain)があるもの。
		struct UsableTerrain final
		{
			Entity* entity{ nullptr };
			const TerrainComponent* component{ nullptr };
			const ResTerrain* terrain{ nullptr };
			const TerrainRenderResource* resource{ nullptr };
		};

		// component(entity の最初の TerrainComponent)が使えるなら out を埋めて true。
		// requireAssetId = 資産参照(GUID)が空のコンポーネントを候補にしない(ブラシのセッションの規則。侵食は見ない)。
		bool TryUsableTerrain(RenderResourceBridge& bridge, Entity& entity, const TerrainComponent& component,
			const bool requireAssetId, UsableTerrain& out)
		{
			if (requireAssetId && !component.Terrain().GetResourceId().IsValid())
			{
				return false;
			}
			const ResTerrain* terrain{ component.Terrain().Get() };
			if (terrain == nullptr || !terrain->IsLoaded())
			{
				return false;
			}
			// 参照だけ(生成しない): GPU 実体は地形 binder の Sync が現行世代で作る。まだ無い / 旧世代 = 次のフレームで張る。
			const TerrainRenderResource* resource{ bridge.FindTerrain(*terrain) };
			if (resource == nullptr)
			{
				return false;
			}
			out = UsableTerrain{ &entity, &component, terrain, resource };
			return true;
		}

		// 候補順 = preferred(選択中の地形 → 編集セッションの地形)→ 型索引(ComponentsOf<TerrainComponent>)の順 = 追加順。
		// 対象は Entity 単位(その Entity の最初の TerrainComponent。CurrentTerrainSerial / FinishStroke / FinishErosion が
		// Entity から FindComponentByType で引き直すので、2 個目以降を選ぶと照合が合わない)。見つからなければ entity == nullptr。
		UsableTerrain FindUsableTerrain(World& world, RenderResourceBridge& bridge, const Span<const EntityHandle> preferred,
			const bool requireAssetId)
		{
			UsableTerrain found{};
			for (const EntityHandle id : preferred)
			{
				Entity* entity{ world.GetEntity(id) };
				const TerrainComponent* component{ entity != nullptr ? entity->FindComponentByType<TerrainComponent>() : nullptr };
				if (component != nullptr && TryUsableTerrain(bridge, *entity, *component, requireAssetId, found))
				{
					return found;
				}
			}
			for (TerrainComponent* component : world.ComponentsOf<TerrainComponent>())
			{
				Entity* owner{ world.GetEntity(component->GetOwner()) };
				if (owner == nullptr || component != owner->FindComponentByType<TerrainComponent>())
				{
					continue; // 同じ Entity の 2 個目以降
				}
				if (TryUsableTerrain(bridge, *owner, *component, requireAssetId, found))
				{
					return found;
				}
			}
			return found;
		}
	}

	TerrainBrushSubsystem::TerrainBrushSubsystem(EditorEngine& editor, World& world, ResourceManager& resources,
		RenderSceneBinder& renderBinding, IViewportClient& client, ViewportContextRegistry& viewports,
		TickScheduler& tickScheduler) noexcept
		: EditorSubsystem{ editor }
		, _world{ world }
		, _resources{ resources }
		, _renderBinding{ renderBinding }
		, _client{ client }
		, _viewports{ viewports }
		, _tickScheduler{ tickScheduler }
	{
	}

	TerrainBrushSubsystem::~TerrainBrushSubsystem() = default;

	void TerrainBrushSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>();
		builder.Required<SceneSyncSubsystem>(); // 選択中の地形を対象にする
	}

	bool TerrainBrushSubsystem::CanAdoptTerrainGeneration(const EntityHandle id) const
	{
		if (!_sessionActive || _terrainEntity != id)
		{
			return _erosionEntity != id || !_erosionActive;
		}
		// ストローク中(ドラッグ)/ UploadDelta 後の読み戻し待ち / WorldData ペイント中 / 侵食ベイク中 = 未確定の編集がある。
		return !_wasDragging && _pendingReadbackFrames == 0 && !_paintStroke && !(_erosionActive && _erosionEntity == id);
	}

	void TerrainBrushSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_sceneSync = &collection.GetRequired<SceneSyncSubsystem>();
		_adoption = _world.Subsystems().Get<WorldTerrainGenerationAdoption>();
		if (_adoption != nullptr)
		{
			_adoption->RegisterConsumer(*this);
		}
		EditorMessageDispatcher& messages{ _link->Messages() };
		messages.Register<TerrainBrushToolMsg>(
			[this](const TerrainBrushToolMsg& msg, const ProductView<TerrainBrushToolMsg>&)
			{
				const bool wasEnabled{ _tool.enabled };
				_tool.enabled = msg.enabled != 0;
				_tool.canWrite = msg.canWrite != 0;
				_tool.invert = msg.invert != 0;
				_tool.flattenFromStart = msg.flattenFromStart != 0;
				_tool.layerId = msg.layerId;
				_tool.target = msg.target;
				_tool.penPressure = msg.penPressure;
				_tool.liveSession = msg.liveSession != 0;
				_tool.params.mode = static_cast<TerrainBrushMode>((std::min)(static_cast<uint32_t>(msg.mode), static_cast<uint32_t>(TerrainBrushMode::Count) - 1u));
				// IPC の値は信用しない: 非有限は捨てて直前の値を保つ、有限は安全な範囲へ丸める
				// (巨大半径はスタンプ数/影響セクタの走査が爆発し、NaN は GPU/物理へ伝播する)。
				constexpr float kMaxBrushRadius{ 512.0f };
				constexpr float kMaxBrushMagnitude{ 100000.0f };
				if (std::isfinite(msg.radius))
				{
					_tool.params.radius = std::clamp(msg.radius, 0.01f, kMaxBrushRadius);
				}
				if (std::isfinite(msg.hardness))
				{
					_tool.params.hardness = std::clamp(msg.hardness, 0.0f, 1.0f);
				}
				if (std::isfinite(msg.strength))
				{
					_tool.params.strength = std::clamp(msg.strength, -kMaxBrushMagnitude, kMaxBrushMagnitude);
				}
				if (std::isfinite(msg.targetHeight))
				{
					_tool.params.targetHeight = std::clamp(msg.targetHeight, -kMaxBrushMagnitude, kMaxBrushMagnitude);
				}
				if (std::isfinite(msg.heightAlpha))
				{
					_tool.params.heightAlpha = msg.heightAlpha;
				}
				_tool.params.heightUnit = (std::isfinite(msg.heightUnit) && msg.heightUnit > 0.0f) ? msg.heightUnit : kTerrainEditLayerDefaultHeightUnit;
				// §13.13 選択肢(範囲外は既定へ)。
				_tool.params.falloff = static_cast<TerrainBrushFalloff>((std::min)(static_cast<uint32_t>(msg.falloff), static_cast<uint32_t>(TerrainBrushFalloff::Count) - 1u));
				_tool.params.shape = static_cast<TerrainBrushShape>((std::min)(static_cast<uint32_t>(msg.shape), static_cast<uint32_t>(TerrainBrushShape::Count) - 1u));
				_tool.params.buildup = std::isfinite(msg.buildup) ? std::clamp(msg.buildup, 0.0f, kMaxBrushMagnitude) : 0.0f;
				_tool.params.maskRotation = std::isfinite(msg.maskRotation) ? msg.maskRotation : 0.0f;
				_tool.params.patternScale = (std::isfinite(msg.patternScale) && msg.patternScale > 0.0f) ? (std::min)(msg.patternScale, kMaxBrushRadius * 4.0f) : 16.0f;
				// 層/alpha/単位の変更はここでは適用しない(Update が、ドラッグ・読み戻し待ちが無いときにセッションを張り直す)。
				_client.SetToolCapture(_tool.enabled);
				if (!_tool.enabled && wasEnabled)
				{
					if (_paintStroke) FinishPaintStroke(); else FinishStroke();
				}
			});
		messages.Register<TerrainWorldDataUploadMsg>(
			[this](const TerrainWorldDataUploadMsg& msg, const ProductView<TerrainWorldDataUploadMsg>& view)
			{
				const std::optional<Span<const uint8_t>> bytes{ view.TryResolve(msg.data) };
				if (bytes)
				{
					UploadWorldData(msg.terrainGuid, msg.slot, msg.lod, msg.gridX, msg.gridZ, *bytes);
				}
			});
		messages.Register<TerrainBrushMaskMsg>(
			[this](const TerrainBrushMaskMsg& msg, const ProductView<TerrainBrushMaskMsg>& view)
			{
				// マスク画像(§13.13)。CPU 側の写し = 植生ブラシの受け入れ確率、GPU 側 = 編集セッション(セッションをまたいで保持)。
				const std::optional<Span<const uint8_t>> bytes{ view.TryResolve(msg.data) };
				constexpr uint32_t kMaxMaskSide{ 1024 };
				const bool valid{ bytes && msg.width > 0 && msg.height > 0 && msg.width <= kMaxMaskSide && msg.height <= kMaxMaskSide
					&& bytes->size() >= static_cast<size_t>(msg.width) * msg.height };
				if (valid)
				{
					_maskBytes.assign(bytes->begin(), bytes->begin() + static_cast<size_t>(msg.width) * msg.height);
					_maskWidth = msg.width;
					_maskHeight = msg.height;
				}
				else
				{
					_maskBytes.clear();
					_maskWidth = _maskHeight = 0;
				}
				_renderBinding.Scene().GetTerrainEditSession().SetBrushMask(
					Span<const uint8_t>{ _maskBytes.data(), _maskBytes.size() }, _maskWidth, _maskHeight);
				ZEN_LOG(LogTerrainBrush, Info, u8"ブラシのマスク: {W}x{H}", _maskWidth, _maskHeight);
			});
		messages.Register<TerrainEditUploadDeltaMsg>(
			[this](const TerrainEditUploadDeltaMsg& msg, const ProductView<TerrainEditUploadDeltaMsg>& view)
			{
				// 宛先セッションの照合(0 = 旧送信側で不明 → 受理)。別セッション宛ては捨てる。閉じたセッション宛ての
				// initial も捨てる(EnsureSession で張り直した新しい base へ当てると二重適用になり、自己回復しない)。
				// initial でない上書きはセクタ丸ごとの値なので、張り直し後に当てても次の initial で整合する。
				const bool otherSession{ msg.sessionId != 0 && msg.sessionId != _sessionId };
				const bool closedInitial{ msg.sessionId != 0 && msg.initial != 0 && !_sessionActive };
				if (otherSession || closedInitial)
				{
					ZEN_LOG(LogTerrainBrush, Warning, u8"古いセッション宛ての地形差分を破棄: msg={Msg} current={Current} sector=({SX}, {SZ})",
						msg.sessionId, _sessionId, msg.sectorX, msg.sectorZ);
					return;
				}
				const std::optional<Span<const uint8_t>> bytes{ view.TryResolve(msg.delta) };
				if (bytes)
				{
					UploadDelta(msg.layerId, msg.sectorX, msg.sectorZ, *bytes, msg.initial != 0);
				}
			});
		messages.Register<TerrainEditBaseAdjustMsg>(
			[this](const TerrainEditBaseAdjustMsg& msg, const ProductView<TerrainEditBaseAdjustMsg>& view)
			{
				// 宛先は「今のセッション」だけ(0 = 不明は受けない: base 補正は張り直すと意味を失う)。
				if (msg.sessionId == 0 || msg.sessionId != _sessionId || !_sessionActive)
				{
					ZEN_LOG(LogTerrainBrush, Warning, u8"古いセッション宛ての base 補正を破棄: msg={Msg} current={Current} sector=({SX}, {SZ})",
						msg.sessionId, _sessionId, msg.sectorX, msg.sectorZ);
					return;
				}
				if (_erosionActive)
				{
					ZEN_LOG(LogTerrainBrush, Warning, u8"侵食ベイク {Id} の実行中は base 補正を無視します", _erosionId);
					return;
				}
				const std::optional<Span<const uint8_t>> bytes{ view.TryResolve(msg.offsets) };
				TerrainEditSession& session{ _renderBinding.Scene().GetTerrainEditSession() };
				if (!bytes || bytes->size() < kSamples * sizeof(float) || msg.sectorX >= session.SectorsX() || msg.sectorZ >= session.SectorsZ())
				{
					return;
				}
				std::vector<float> offsets(kSamples);
				std::memcpy(offsets.data(), bytes->data(), kSamples * sizeof(float));
				session.AdjustBase(msg.sectorX, msg.sectorZ, Span<const float>{ offsets.data(), offsets.size() });
				_pendingReadbackFrames = 2; // 物理/CPU 高さへ追従(UploadDelta と同じ 1 フレーム遅らせる規則)
			});
		messages.Register<TerrainErosionBakeMsg>(
			[this](const TerrainErosionBakeMsg& msg, const ProductView<TerrainErosionBakeMsg>&)
			{
				TerrainErosionParams params{};
				params.seed = msg.seed;
				params.dropletCount = msg.dropletCount;
				params.maxLifetime = msg.maxLifetime;
				params.erosionRadius = msg.erosionRadius;
				params.thermalIterations = msg.thermalIterations;
				params.inertia = msg.inertia;
				params.sedimentCapacityFactor = msg.sedimentCapacityFactor;
				params.minSedimentCapacity = msg.minSedimentCapacity;
				params.depositSpeed = msg.depositSpeed;
				params.erodeSpeed = msg.erodeSpeed;
				params.evaporateSpeed = msg.evaporateSpeed;
				params.gravity = msg.gravity;
				params.initialWater = msg.initialWater;
				params.initialSpeed = msg.initialSpeed;
				params.thermalTalusTan = msg.thermalTalusTan;
				params.thermalRate = msg.thermalRate;
				_erosionParams = params;
				_erosionHeightUnit = msg.heightUnit > 0.0f ? msg.heightUnit : kTerrainEditLayerDefaultHeightUnit;
				_erosionRequested = true;
			});
		_updateTick.BindLambda([this](const TickInfo&) { Update(); });
		_updateTick.SetGroup(TickGroup::PreRender);
		_updateTick.SetDebugName(u8"TerrainBrush.Update");
		_tickScheduler.Register(_updateTick);
	}

	void TerrainBrushSubsystem::Deinitialize()
	{
		_tickScheduler.Unregister(_updateTick);
		if (_adoption != nullptr)
		{
			_adoption->UnregisterConsumer(*this);
			_adoption = nullptr;
		}
		if (_erosionActive)
		{
			_renderBinding.Scene().GetTerrainErosionBake().End();
			_erosionActive = false;
		}
		EndSession();
		_client.SetToolCapture(false);
		if (_link != nullptr)
		{
			EditorMessageDispatcher& messages{ _link->Messages() };
			messages.Unregister<TerrainBrushToolMsg>();
			messages.Unregister<TerrainWorldDataUploadMsg>();
			messages.Unregister<TerrainEditUploadDeltaMsg>();
			messages.Unregister<TerrainEditBaseAdjustMsg>();
			messages.Unregister<TerrainErosionBakeMsg>();
			_link = nullptr;
		}
	}

	bool TerrainBrushSubsystem::EnsureSession()
	{
		TerrainEditSession& session{ _renderBinding.Scene().GetTerrainEditSession() };
		if (_sessionActive && session.IsActive())
		{
			return true;
		}
		// 対象 = 選択中の地形 → 無ければ World 内の最初のロード済み TerrainComponent(型索引の順 = 追加順。
		// FoliageScatterBinder と同じ規約)。資産参照が空のコンポーネントは候補にしない。
		const EntityHandle selected{ SelectedTerrainEntity() };
		const UsableTerrain target{ FindUsableTerrain(_world, _renderBinding.Bridge(),
			Span<const EntityHandle>{ &selected, selected.raw != 0 ? 1u : 0u }, true) };
		if (target.entity == nullptr)
		{
			return false;
		}
		const Span<const float> heights{ target.terrain->PhysicsHeights() };
		if (!session.Begin(_renderBinding.Bridge().HoldTerrain(*target.resource), heights, _tool.params.heightAlpha, _tool.params.heightUnit))
		{
			return false;
		}
		_sessionLayerId = _tool.layerId;
		_sessionHeightAlpha = _tool.params.heightAlpha;
		_sessionHeightUnit = _tool.params.heightUnit;
		_terrainEntity = target.entity->GetId();
		_terrainGuid = target.component->Terrain().GetResourceId();
		_sessionTerrainSerial = target.resource->Serial();
		_terrainTranslation = ComputeWorldTransform(_world, _terrainEntity).translation;
		_sampler = std::make_unique<TerrainHeightSampler>(*target.terrain, _terrainTranslation);
		_sessionActive = true;
		++_sessionId;
		if (_sessionId == 0)
		{
			_sessionId = 1; // 0 は「不明」の予約値(折り返しで使わない)
		}
		ZEN_LOG(LogTerrainBrush, Info, u8"地形編集セッション開始: id={Id} sectors={SX}x{SZ}", _sessionId, session.SectorsX(), session.SectorsZ());
		if (_link != nullptr)
		{
			TerrainEditSessionBeganMsg began{};
			began.terrainGuid = _terrainGuid;
			began.layerId = _sessionLayerId;
			began.sectorsX = session.SectorsX();
			began.sectorsZ = session.SectorsZ();
			began.sessionId = _sessionId;
			_link->Send(began);
		}
		return true;
	}

	void TerrainBrushSubsystem::EndSession()
	{
		if (_sessionActive)
		{
			_renderBinding.Scene().GetTerrainEditSession().End();
		}
		_sessionActive = false;
		_wasDragging = false;
		_haveLastStamp = false;
		_strokeBlocked = false;
		_sampler.reset();
		_terrainEntity = EntityHandle{};
		_sessionTerrainSerial = 0;
	}

	uint64_t TerrainBrushSubsystem::CurrentTerrainSerial(const EntityHandle entityId) const
	{
		Entity* entity{ _world.GetEntity(entityId) };
		const TerrainComponent* component{ entity != nullptr ? entity->FindComponentByType<TerrainComponent>() : nullptr };
		const ResTerrain* terrain{ component != nullptr ? component->Terrain().Get() : nullptr };
		if (terrain == nullptr || !terrain->IsLoaded())
		{
			return 0;
		}
		const TerrainRenderResource* resource{ _renderBinding.Bridge().FindTerrain(*terrain) };
		return resource != nullptr ? resource->Serial() : 0;
	}

	void TerrainBrushSubsystem::ValidateTerrainBindings()
	{
		if (_sessionActive)
		{
			TerrainEditSession& session{ _renderBinding.Scene().GetTerrainEditSession() };
			const uint64_t current{ CurrentTerrainSerial(_terrainEntity) };
			if (!session.IsActive() || current == 0 || current != _sessionTerrainSerial)
			{
				ZEN_LOG(LogTerrainBrush, Info, u8"地形の GPU 実体が差し替わったので編集セッションを閉じます(次の操作で張り直す)");
				if (session.IsActive())
				{
					// 触ったセクタの差分をエディタへ返してから閉じる(黙って End すると保存/Undo の正本へ届かない)。
					// 差分/合成テクスチャはセッション所有なので、旧 GPU 実体が消えていても読める。物理高さは
					// 新しい実体の物なので書かない。
					FinishStroke(false);
				}
				else if (!session.TouchedSectors().empty())
				{
					ZEN_LOG(LogTerrainBrush, Warning, u8"編集セッションが外部で閉じられ、未送信の {Count} セクタの差分を失いました",
						static_cast<uint32_t>(session.TouchedSectors().size()));
					session.ClearTouched();
				}
				_wasDragging = false;
				_pendingReadbackFrames = 0;
				EndSession();
			}
		}
		if (_erosionActive)
		{
			const uint64_t current{ CurrentTerrainSerial(_erosionEntity) };
			if (current == 0 || current != _erosionTerrainSerial)
			{
				ZEN_LOG(LogTerrainBrush, Warning, u8"侵食ベイク {Id} を中断: 地形の GPU 実体が差し替わりました", _erosionId);
				_renderBinding.Scene().GetTerrainErosionBake().End();
				_erosionActive = false;
				_erosionTerrainSerial = 0;
				SendErosionStatus(3u, 0.0f);
			}
		}
	}

	bool TerrainBrushSubsystem::IntersectTerrain(const float px, const float py, Vector3f& outHit) const
	{
		ViewportContext* context{ _viewports.get(_client.Viewport()) };
		if (context == nullptr || _sampler == nullptr || !_sampler->IsValid())
		{
			return false;
		}
		const uint32_t width{ context->GetViewport().Width() };
		const uint32_t height{ context->GetViewport().Height() };
		const CameraState* camera{ context->Camera() };
		if (camera == nullptr || width == 0 || height == 0)
		{
			return false;
		}
		const RenderView view{ BuildRenderView(*camera, width, height) };
		const Matrix44f invViewProj{ view.GetViewProj().InverseFast() };
		Vector3f origin{}, dir{};
		RayFromUv(invViewProj, *camera, px / static_cast<float>(width), py / static_cast<float>(height), origin, dir);
		// ハイトフィールドのレイマーチ(固定歩幅 → 符号反転で二分)。編集中の高さは物理高さ(ストローク終了ごとに更新)。
		constexpr float kStep{ 0.5f };
		constexpr float kMaxDistance{ 4000.0f };
		float prevT{ 0.0f };
		float prevDiff{ 0.0f };
		bool havePrev{ false };
		for (float t = 0.0f; t < kMaxDistance; t += kStep)
		{
			const Vector3f p{ origin + dir * t };
			float h{};
			if (!_sampler->Height(p.GetX(), p.GetZ(), h))
			{
				havePrev = false;
				continue;
			}
			const float diff{ p.GetY() - h };
			if (havePrev && prevDiff > 0.0f && diff <= 0.0f)
			{
				float lo{ prevT }, hi{ t };
				for (int i = 0; i < 12; ++i)
				{
					const float mid{ (lo + hi) * 0.5f };
					const Vector3f q{ origin + dir * mid };
					float hm{};
					if (!_sampler->Height(q.GetX(), q.GetZ(), hm)) { break; }
					if (q.GetY() - hm > 0.0f) lo = mid; else hi = mid;
				}
				const Vector3f q{ origin + dir * ((lo + hi) * 0.5f) };
				float hq{};
				(void)_sampler->Height(q.GetX(), q.GetZ(), hq);
				outHit = Vector3f{ q.GetX(), hq, q.GetZ() };
				return true;
			}
			prevT = t;
			prevDiff = diff;
			havePrev = true;
		}
		return false;
	}

	void TerrainBrushSubsystem::ServiceProbe()
	{
		if (!g_probePending)
		{
			return;
		}
		g_probePending = false;
		const float x{ g_probeUseLastStamp ? _lastStamp.GetX() : g_probeX };
		const float z{ g_probeUseLastStamp ? _lastStamp.GetZ() : g_probeZ };
		float physicsY{ 0.0f };
		bool physicsHit{ false };
		if (const WorldPhysicsAttachment* physics{ _world.Subsystems().Get<WorldPhysicsAttachment>() })
		{
			PhysicsRayHit hit{};
			constexpr float kTop{ 8192.0f };
			physicsHit = physics->Physics().CastRay(Vector3f{ x, kTop, z }, Vector3f{ 0.0f, -1.0f, 0.0f }, kTop * 2.0f, hit);
			physicsY = hit.position.GetY();
		}
		float cpuY{ 0.0f };
		bool cpuHit{ false };
		if (_sampler != nullptr && _sampler->IsValid())
		{
			Vector3f normal{};
			cpuHit = _sampler->Sample(x, z, cpuY, normal);
		}
		else
		{
			// セッションが無ければ最初のロード済み地形(型索引の順 = 追加順)で読む。個体単位(同じ Entity の 2 個目以降も候補。
			// 診断の読み取りだけで Entity キーの状態を持たないので、FindUsableTerrain のような Entity 単位の判定は要らない)。
			for (TerrainComponent* component : _world.ComponentsOf<TerrainComponent>())
			{
				const ResTerrain* terrain{ component->Terrain().Get() };
				if (terrain == nullptr || !terrain->IsLoaded())
				{
					continue;
				}
				const TerrainHeightSampler sampler{ *terrain, ComputeWorldTransform(_world, component->GetOwner()).translation };
				Vector3f normal{};
				cpuHit = sampler.IsValid() && sampler.Sample(x, z, cpuY, normal);
				break;
			}
		}
		ZEN_LOG(LogTerrainBrush, Info, u8"terrain.probe ({X}, {Z}): physics hit={PH} y={PY} / cpu hit={CH} y={CY}",
			x, z, static_cast<int>(physicsHit), physicsY, static_cast<int>(cpuHit), cpuY);
	}

	void TerrainBrushSubsystem::SendErosionStatus(const uint32_t state, const float progress)
	{
		if (_link == nullptr)
		{
			return;
		}
		TerrainErosionStatusMsg status{};
		status.terrainGuid = _erosionTerrainGuid;
		status.bakeId = _erosionId;
		status.state = state;
		status.progress = progress;
		_link->Send(status);
	}

	void TerrainBrushSubsystem::ServiceErosion()
	{
		TerrainErosionBake& bake{ _renderBinding.Scene().GetTerrainErosionBake() };
		// Undo/Redo 上書きの読み戻し待ちがある間は始めない(物理高さ = 侵食の入力に反映されてから)。
		if (_erosionRequested && !_erosionActive && _pendingReadbackFrames == 0)
		{
			_erosionRequested = false;
			++_erosionId;
			_erosionBlockLogged = false;
			if (_wasDragging)
			{
				FinishStroke(); // 途中のストロークを確定してから(物理高さ = 侵食の入力)
			}
			bool started{ false };
			// 対象 = ブラシと同じ規約(選択中の地形 → 編集セッションの地形 → 最初のロード済み地形 = 型索引の順)。入力 = 物理高さ。
			EntityHandle preferred[2]{};
			uint32_t preferredCount{ 0 };
			if (const EntityHandle selected{ SelectedTerrainEntity() }; selected.raw != 0)
			{
				preferred[preferredCount++] = selected;
			}
			if (_sessionActive && _terrainEntity.raw != 0)
			{
				preferred[preferredCount++] = _terrainEntity;
			}
			const UsableTerrain target{ FindUsableTerrain(_world, _renderBinding.Bridge(),
				Span<const EntityHandle>{ preferred, preferredCount }, false) };
			if (target.entity != nullptr)
			{
				_erosionEntity = target.entity->GetId();
				_erosionTerrainGuid = target.component->Terrain().GetResourceId();
				_erosionTerrainSerial = target.resource->Serial();
				started = bake.Begin(_renderBinding.Bridge().HoldTerrain(*target.resource), target.terrain->PhysicsHeights(), _erosionParams, _erosionHeightUnit);
			}
			if (!started)
			{
				ZEN_LOG(LogTerrainBrush, Warning, u8"侵食ベイクを開始できません(ロード済みの地形が無い、または高さが不足)");
				SendErosionStatus(3u, 0.0f);
				return;
			}
			_erosionActive = true;
			_erosionWaitFrames = 0;
			_erosionLastProgress = 0.0f;
			ZEN_LOG(LogTerrainBrush, Info, u8"侵食ベイク {Id} 開始: droplets={D} thermal={T}", _erosionId, _erosionParams.dropletCount, _erosionParams.thermalIterations);
			SendErosionStatus(0u, 0.0f);
			return;
		}
		if (!_erosionActive)
		{
			return;
		}
		if (!bake.IsActive())
		{
			// 地形が消えた等で外から End された。
			_erosionActive = false;
			SendErosionStatus(3u, 0.0f);
			return;
		}
		if (!bake.IsComplete())
		{
			const float progress{ bake.Progress() };
			if (progress - _erosionLastProgress >= 0.05f)
			{
				_erosionLastProgress = progress;
				SendErosionStatus(1u, progress);
			}
			return;
		}
		// Complete へ入ったフレームの最終パス(熱侵食・差分化)はそのフレームの描画で実行される。読み戻しは数フレーム置く。
		if (_erosionWaitFrames == 0)
		{
			_erosionWaitFrames = 3;
		}
		if (--_erosionWaitFrames > 0)
		{
			return;
		}
		FinishErosion();
	}

	void TerrainBrushSubsystem::FinishErosion()
	{
		// ベイク中はブラシ/Undo 上書きを受けない(Update/UploadDelta)ので通常は空だが、張り直し(EndSession)の前に
		// 残りの差分を確定してエディタへ返す。物理はこの後の侵食結果が上書きする(侵食の入力 = 開始時の物理高さ)。
		if (_sessionActive)
		{
			FinishStroke();
		}
		TerrainErosionBake& bake{ _renderBinding.Scene().GetTerrainErosionBake() };
		const uint32_t sectorsX{ bake.SectorsX() }, sectorsZ{ bake.SectorsZ() };
		const uint32_t sectorCount{ sectorsX * sectorsZ };
		Entity* entity{ _world.GetEntity(_erosionEntity) };
		const TerrainComponent* component{ entity != nullptr ? entity->FindComponentByType<TerrainComponent>() : nullptr };
		// 物理高さは Resource の可変キャッシュ(cooked bulk は不変 = 保存 → 再 cook が正本)。
		ResTerrain* terrain{ component != nullptr ? const_cast<ResTerrain*>(component->Terrain().Get()) : nullptr };
		WorldPhysicsAttachment* physics{ _world.Subsystems().Get<WorldPhysicsAttachment>() };
		std::vector<int16_t> delta{};
		std::vector<float> after{};
		uint32_t sectorIndex{ 0 };
		uint32_t rebuilt{ 0 };
		for (uint32_t sz = 0; sz < sectorsZ; ++sz)
		{
			for (uint32_t sx = 0; sx < sectorsX; ++sx)
			{
				// (1) エディタへ: Procedural 層 "Erosion" に足すセクタ差分(layerId = 空 = 層の決定はエディタ)。
				const bool haveDelta{ bake.ReadbackSectorDelta(sx, sz, delta) && delta.size() >= kSamples };
				if (_link != nullptr && haveDelta)
				{
					_link->Send<TerrainEditSectorDeltaMsg>([&](ProductBlobBuilder<TerrainEditSectorDeltaMsg>& builder)
					{
						builder.Root().terrainGuid = _erosionTerrainGuid;
						builder.Root().strokeId = kTerrainErosionStrokeIdBit | _erosionId;
						builder.Root().sectorX = sx;
						builder.Root().sectorZ = sz;
						builder.Root().sectorsX = sectorsX;
						builder.Root().sectorsZ = sectorsZ;
						builder.Root().sectorCount = sectorCount;
						builder.Root().sectorIndex = sectorIndex;
						builder.Root().delta = builder.Append(Span<const uint8_t>{
							reinterpret_cast<const uint8_t*>(delta.data()), delta.size() * sizeof(int16_t) });
					});
				}
				++sectorIndex;
				// (2) 物理: 侵食後の高さを書き戻し、セクタの Body を作り直す。書くのは**保存される値**
				//     = 侵食前 + 単位 × 丸めた差分(丸める前の高さを書くと、表示とアセットが丸め分だけ食い違い、
				//     侵食の Undo 後に最大 ±半単位ずれて残る)。差分が読めないときだけ丸める前の高さ。
				const bool haveAfter{ !haveDelta && bake.ReadbackSectorHeights(sx, sz, after) && after.size() >= kSamples };
				if (terrain != nullptr && (haveDelta || haveAfter))
				{
					const Span<float> heights{ terrain->MutablePhysicsHeights() };
					const size_t ordinal{ static_cast<size_t>(sz) * sectorsX + sx };
					if ((ordinal + 1) * kSamples <= heights.size())
					{
						float* const sector{ heights.data() + ordinal * kSamples };
						if (haveDelta)
						{
							for (size_t i = 0; i < kSamples; ++i)
							{
								if (sector[i] < 3.0e38f) // 穴は穴のまま
								{
									sector[i] = sector[i] + _erosionHeightUnit * static_cast<float>(delta[i]);
								}
							}
						}
						else
						{
							std::memcpy(sector, after.data(), kSamples * sizeof(float));
						}
						if (physics != nullptr && physics->RebuildTerrainSector(_erosionEntity, static_cast<uint32_t>(ordinal)))
						{
							++rebuilt;
						}
					}
				}
			}
		}
		bake.End();
		_erosionActive = false;
		_erosionTerrainSerial = 0;
		ZEN_LOG(LogTerrainBrush, Info, u8"侵食ベイク {Id} 完了: {Count} セクタを送信・物理 {Rebuilt} セクタ再構築", _erosionId, sectorCount, rebuilt);
		SendErosionStatus(2u, 1.0f);
		NotifyRiversTerrainChanged();
		// (3) 表示: 編集セッションを侵食後の物理高さで張り直し、全セクタを再合成する(ノード高さ → 頂点/地表/WorldData)。
		// エディタは SessionBegan を受けて Paint 層の差分を initial で返す = base := 侵食後 − Paint 差分(二重適用なし)。
		EndSession();
		if (EnsureSession())
		{
			TerrainEditSession& session{ _renderBinding.Scene().GetTerrainEditSession() };
			for (uint32_t sz = 0; sz < session.SectorsZ(); ++sz)
			{
				for (uint32_t sx = 0; sx < session.SectorsX(); ++sx)
				{
					session.MarkSectorDirty(sx, sz);
				}
			}
		}
	}

	void TerrainBrushSubsystem::Update()
	{
		ValidateTerrainBindings();
		ServiceProbe();
		// Undo/Redo 上書きの読み戻し(ツールの有効/無効に依らず物理/エディタへ反映する。ドラッグ中は release 側が拾う)。
		if (_pendingReadbackFrames > 0 && !_wasDragging && --_pendingReadbackFrames == 0)
		{
			FinishStroke();
		}
		ServiceErosion();
		if (!_tool.enabled)
		{
			ClearBrushPreview();
			// ブラシ OFF でも、エディタが地形をアタッチしている間はセッションを張っておく(§13.10: 地形スプラインの
			// 変更は base 補正で届く = 宛先セッションが要る)。張れないとき(地形未ロード)は少し置いて再試行。
			if (_tool.liveSession && !_erosionActive && !_sessionActive)
			{
				if (_liveSessionRetryFrames > 0)
				{
					--_liveSessionRetryFrames;
				}
				else if (!EnsureSession())
				{
					_liveSessionRetryFrames = 30;
				}
			}
			return;
		}
		if (_erosionActive)
		{
			// ベイク中の編集は受けない: 侵食結果の書き戻し(FinishErosion)が同じセクタの物理高さを上書きし、
			// 張り直しでベイク中のストロークが失われるため。
			if (!_erosionBlockLogged)
			{
				ZEN_LOG(LogTerrainBrush, Warning, u8"侵食ベイク {Id} の実行中はブラシ入力を無視します", _erosionId);
				_erosionBlockLogged = true;
			}
			return;
		}
		if (!EnsureSession())
		{
			return;
		}
		// 書き込み先の変更(ProceduralLandscape.md §8.2 (c)): ドラッグ中・読み戻し待ちの間は保留し、今のストロークは
		// 開始時の層のまま終える。待ちが無くなったら張り直す(base = 物理高さ − 新しい層の寄与。物理高さはそれまでの
		// 全ストロークの合成結果を含むので、張り直しても表示は変わらない。侵食完了時の張り直しと同じ経路)。
		const EntityHandle selectedTerrain{ SelectedTerrainEntity() };
		const bool terrainChanged{ selectedTerrain.raw != 0 && selectedTerrain != _terrainEntity };
		if (!_wasDragging && _pendingReadbackFrames == 0 && (!SessionMatchesTool() || terrainChanged))
		{
			if (terrainChanged)
			{
				ZEN_LOG(LogTerrainBrush, Info, u8"選択中の地形が変わったので編集セッションを張り直します");
			}
			else
			{
				ZEN_LOG(LogTerrainBrush, Info, u8"ブラシの書き込み先が変わったので編集セッションを張り直します");
			}
			EndSession();
			if (!EnsureSession())
			{
				return;
			}
		}
		float px{}, py{};
		bool dragging{ false };
		if (!_client.GetToolPointer(px, py, dragging))
		{
			ClearBrushPreview();
			return;
		}
		Vector3f hit{};
		const bool haveHit{ IntersectTerrain(px, py, hit) };
		if (dragging)
		{
			if (!_wasDragging)
			{
				// 押した時点で書けるかを決め、離すまで変えない(途中で書けるようになっても途中から彫り始めない)。
				_strokeBlocked = !CanStartStroke();
				// 反転 = 押下中の Shift XOR ブラシの「反転」(パネルの「消す」道具)。押した時点で決めて離すまで変えない。
				_strokeInvert = _client.IsToolInvertHeld() != _tool.invert;
				// WorldData ペイント(§13.5): 押した時点の target/ブラシ値で 1 ストローク。彫らずにスタンプをエディタへ返す。
				_paintStroke = _tool.target != 0 && !_strokeBlocked;
				if (_paintStroke)
				{
					++_strokeId;
					_paintTarget = _tool.target;
					_paintParams = _tool.params;
				}
				else if (_sessionActive && !_strokeBlocked)
				{
					// 蓄積上限の基準(ストローク開始時の差分)を取り直す(§13.13)。
					_renderBinding.Scene().GetTerrainEditSession().BeginStroke();
				}
				// 均すの目標(地形ローカル): 開始地点の地表 / 指定のワールド Y。合成(base + α·u·d)は地形ローカルの高さ。
				_strokeTargetLocal = (_tool.flattenFromStart && haveHit ? hit.GetY() : _tool.params.targetHeight)
					- _terrainTranslation.GetY();
				if (_strokeBlocked && !_blockedLogged)
				{
					ZEN_LOG(LogTerrainBrush, Info, u8"書き込み先が無い/書けない層なのでストロークを始めません");
					_blockedLogged = true;
				}
			}
			if (haveHit && !_strokeBlocked)
			{
				// スタンプ間隔 = 半径の 1/4(連続ストロークの密度。最初のスタンプは必ず置く)。
				const float spacing{ (std::max)(_tool.params.radius * 0.25f, 0.05f) };
				_frameStamps.clear();
				// 筆圧(ペンタブレット): 有効なら 0..1 をスタンプに載せる(GPU/CPU の式は k = w × pressure)。マウスは 1。
				const float pressure{ _tool.penPressure != 0 ? std::clamp(_client.GetToolPressure(), 0.0f, 1.0f) : 1.0f };
				if (!_haveLastStamp)
				{
					_frameStamps.push_back(TerrainBrushStamp{ hit.GetX(), hit.GetZ(), pressure });
					_lastStamp = hit;
					_haveLastStamp = true;
					ZEN_LOG(LogTerrainBrush, Info, u8"ストローク開始: pointer=({PX}, {PY}) hit=({X}, {Y}, {Z})", px, py, hit.GetX(), hit.GetY(), hit.GetZ());
				}
				else
				{
					const float dx{ hit.GetX() - _lastStamp.GetX() }, dz{ hit.GetZ() - _lastStamp.GetZ() };
					const float dist{ std::sqrt(dx * dx + dz * dz) };
					const uint32_t count{ (std::min)(static_cast<uint32_t>(dist / spacing), kTerrainBrushMaxStampsPerDispatch) };
					for (uint32_t i = 1; i <= count; ++i)
					{
						const float t{ static_cast<float>(i) / static_cast<float>(count) };
						_frameStamps.push_back(TerrainBrushStamp{ _lastStamp.GetX() + dx * t, _lastStamp.GetZ() + dz * t, pressure });
					}
					if (count > 0)
					{
						_lastStamp = Vector3f{ _frameStamps.back().x, hit.GetY(), _frameStamps.back().z };
					}
				}
				if (!_frameStamps.empty() && _paintStroke)
				{
					SendPaintStamps(0);
				}
				else if (!_frameStamps.empty())
				{
					// 層の換算(Flatten の目標高さ → 差分)はセッションの層の値で行う(張り直し保留中にツール側が変わっていても)。
					TerrainBrushParams params{ _tool.params };
					if (_strokeInvert && params.mode == TerrainBrushMode::Raise)
					{
						params.mode = TerrainBrushMode::Lower;
					}
					else if (_strokeInvert && params.mode == TerrainBrushMode::Lower)
					{
						params.mode = TerrainBrushMode::Raise;
					}
					params.targetHeight = _strokeTargetLocal;
					params.heightAlpha = _sessionHeightAlpha;
					params.heightUnit = _sessionHeightUnit;
					_renderBinding.Scene().GetTerrainEditSession().ApplyStroke(params,
						Span<const TerrainBrushStamp>{ _frameStamps.data(), _frameStamps.size() }, _terrainTranslation);
				}
				if (!_paintStroke)
				{
					TrackStrokeHeights();
				}
			}
			_wasDragging = true;
		}
		else if (_wasDragging)
		{
			if (_paintStroke) FinishPaintStroke(); else FinishStroke();
		}
		if (haveHit)
		{
			DrawBrushRing(hit, _wasDragging && !_strokeBlocked, _wasDragging ? !_strokeBlocked : CanStartStroke());
		}
		else
		{
			ClearBrushPreview();
		}
	}

	EntityHandle TerrainBrushSubsystem::SelectedTerrainEntity() const
	{
		if (_sceneSync == nullptr)
		{
			return EntityHandle{};
		}
		for (const uint64_t raw : _sceneSync->SelectedEntities())
		{
			if (raw != 0 && IsUsableTerrain(EntityHandle{ raw }))
			{
				return EntityHandle{ raw };
			}
		}
		return EntityHandle{};
	}

	bool TerrainBrushSubsystem::IsUsableTerrain(const EntityHandle entityId) const
	{
		Entity* entity{ _world.GetEntity(entityId) };
		const TerrainComponent* component{ entity != nullptr ? entity->FindComponentByType<TerrainComponent>() : nullptr };
		const ResTerrain* terrain{ component != nullptr ? component->Terrain().Get() : nullptr };
		return terrain != nullptr && terrain->IsLoaded() && _renderBinding.Bridge().FindTerrain(*terrain) != nullptr;
	}

	bool TerrainBrushSubsystem::SessionMatchesTool() const noexcept
	{
		// 束縛の鍵 = 層 + alpha + 単位。base = 物理高さ − α·u·D0 は物理高さに入っている α でしか成り立たないので、
		// エディタは α/単位/可視を変えるとき**先に**寄与の差を TerrainEditBaseAdjustMsg で送る(§8.2 (e) / 段階 3)。
		// 補正は読み戻し待ち(_pendingReadbackFrames)を立てるので、張り直しは物理高さが新しい α に揃ってからになる。
		return _sessionLayerId == _tool.layerId
			&& _sessionHeightAlpha == _tool.params.heightAlpha
			&& _sessionHeightUnit == _tool.params.heightUnit;
	}

	bool TerrainBrushSubsystem::CanStartStroke() const noexcept
	{
		if (_tool.target != 0)
		{
			// WorldData ペイントは層に束縛しない(書けるかはエディタが canWrite で決める。交点計算にセッションの sampler が要る)。
			return _tool.canWrite && _sessionActive;
		}
		return _tool.canWrite && _sessionActive && _sessionLayerId.IsValid() && SessionMatchesTool();
	}

	void TerrainBrushSubsystem::SendPaintStamps(const uint32_t phase)
	{
		if (_link == nullptr)
		{
			return;
		}
		if (_paintTarget == kTerrainBrushTargetFoliage)
		{
			SendFoliageBrush(phase);
			return;
		}
		std::vector<float> packed{};
		if (phase == 0)
		{
			packed.reserve(_frameStamps.size() * 3);
			for (const TerrainBrushStamp& stamp : _frameStamps)
			{
				packed.push_back(stamp.x);
				packed.push_back(stamp.z);
				packed.push_back(stamp.pressure);
			}
		}
		_link->Send<TerrainBrushStampsMsg>([&](ProductBlobBuilder<TerrainBrushStampsMsg>& builder)
		{
			builder.Root().terrainGuid = _terrainGuid;
			builder.Root().strokeId = _strokeId;
			builder.Root().target = _paintTarget;
			builder.Root().phase = phase;
			builder.Root().invert = _strokeInvert ? 1u : 0u;
			builder.Root().radius = _paintParams.radius;
			builder.Root().hardness = _paintParams.hardness;
			builder.Root().strength = _paintParams.strength;
			builder.Root().translationX = _terrainTranslation.GetX();
			builder.Root().translationY = _terrainTranslation.GetY();
			builder.Root().translationZ = _terrainTranslation.GetZ();
			builder.Root().stamps = builder.Append(Span<const uint8_t>{
				reinterpret_cast<const uint8_t*>(packed.data()), packed.size() * sizeof(float) });
		});
	}

	void TerrainBrushSubsystem::SendFoliageBrush(const uint32_t phase)
	{
		std::vector<float> packed{};
		const bool erase{ _strokeInvert };
		if (phase == 0)
		{
			if (erase)
			{
				packed.reserve(_frameStamps.size() * 2);
				for (const TerrainBrushStamp& stamp : _frameStamps)
				{
					packed.push_back(stamp.x);
					packed.push_back(stamp.z);
				}
			}
			else if (_sampler != nullptr && _sampler->IsValid())
			{
				// 密度 = 強さ(個 / 100 m²)。スタンプ円の面積ぶん、決定的な乱数(ストローク id + スタンプ位置 + 番号のハッシュ)で
				// 一様分布(r = R√u)。高さは地形の CPU 高さ(物理と同じ場)。地形の外は捨てる。
				const float radius{ _paintParams.radius };
				const float area{ Math::Pi * radius * radius };
				const uint32_t count{ (std::min)(64u, static_cast<uint32_t>(std::lround(_paintParams.strength * area / 100.0f))) };
				packed.reserve(_frameStamps.size() * count * 5);
				uint32_t stampIndex{ 0 };
				for (const TerrainBrushStamp& stamp : _frameStamps)
				{
					for (uint32_t i = 0; i < (std::max)(count, 1u); ++i)
					{
						uint32_t h{ _strokeId * 0x9E3779B9u ^ (stampIndex * 0x85EBCA6Bu) ^ (i * 0xC2B2AE35u) };
						const auto next{ [&h]() { h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16; return static_cast<float>(h & 0x00FFFFFFu) / 16777216.0f; } };
						const float u1{ next() }, u2{ next() }, u3{ next() }, u4{ next() };
						// 内側(硬さ)は一様、その外は確率を落として縁をぼかす(ブラシの重み = BrushApply.h の w(d²)・フォールオフ・マスク(§13.13)と同じ形)。
						const float r{ radius * std::sqrt(u1) };
						const float theta{ Math::TwoPi * u2 };
						const float x{ stamp.x + std::cos(theta) * r }, z{ stamp.z + std::sin(theta) * r };
						float w{ TerrainBrushWeightSq(r * r, radius, _paintParams.hardness, _paintParams.falloff) };
						if (w > 0.0f && _paintParams.shape != TerrainBrushShape::Circle)
						{
							const TerrainBrushMask mask{ _maskBytes.data(), _maskWidth, _maskHeight };
							w = w * TerrainBrushMaskWeight(mask, _paintParams.shape, _paintParams.maskRotation, _paintParams.patternScale,
								radius, x - stamp.x, z - stamp.z, x, z);
						}
						if (next() > w) continue;
						float y{};
						if (!_sampler->Height(x, z, y)) continue;
						packed.push_back(x); packed.push_back(y); packed.push_back(z);
						packed.push_back(Math::TwoPi * u3);
						packed.push_back(0.8f + 0.4f * u4);
					}
					++stampIndex;
				}
			}
		}
		_link->Send<FoliageBrushMsg>([&](ProductBlobBuilder<FoliageBrushMsg>& builder)
		{
			builder.Root().strokeId = _strokeId;
			builder.Root().phase = phase;
			builder.Root().erase = erase ? 1u : 0u;
			builder.Root().radius = _paintParams.radius;
			builder.Root().data = builder.Append(Span<const uint8_t>{
				reinterpret_cast<const uint8_t*>(packed.data()), packed.size() * sizeof(float) });
		});
	}

	void TerrainBrushSubsystem::FinishPaintStroke()
	{
		_wasDragging = false;
		_haveLastStamp = false;
		_strokeBlocked = false;
		_blockedLogged = false;
		if (_paintStroke)
		{
			SendPaintStamps(1);
			ZEN_LOG(LogTerrainBrush, Info, u8"WorldData ペイントのストローク {Id} 終了(target={Target})", _strokeId, _paintTarget);
		}
		_paintStroke = false;
	}

	void TerrainBrushSubsystem::UploadWorldData(const Guid& terrainGuid, const uint32_t slot, const uint32_t lod,
		const uint32_t gridX, const uint32_t gridZ, const Span<const uint8_t> data)
	{
		// 宛先 = 資産 GUID が一致する最初のロード済み地形(型索引の順 = 追加順)。個体単位(同じ Entity の 2 個目以降も候補 =
		// GUID で宛先を選ぶので Entity 単位に絞る理由が無い。宛先の GPU 実体は FindTerrain が ResTerrain から引く)。
		for (TerrainComponent* component : _world.ComponentsOf<TerrainComponent>())
		{
			if (component->Terrain().GetResourceId() != terrainGuid)
			{
				continue;
			}
			const ResTerrain* terrain{ component->Terrain().Get() };
			if (terrain == nullptr || !terrain->IsLoaded())
			{
				continue;
			}
			const TerrainRenderResource* resource{ _renderBinding.Bridge().FindTerrain(*terrain) };
			if (resource == nullptr)
			{
				continue;
			}
			const uint32_t nodeIndex{ resource->NodeAt(lod, static_cast<int32_t>(gridX), static_cast<int32_t>(gridZ)) };
			if (nodeIndex == kTerrainRenderInvalidNode)
			{
				ZEN_LOG(LogTerrainBrush, Warning, u8"WorldData 上書き: ノードが無い lod={Lod} grid=({GX}, {GZ})", lod, gridX, gridZ);
				return;
			}
			if (!_renderBinding.Bridge().UploadTerrainWorldData(*resource, nodeIndex, slot, data))
			{
				ZEN_LOG(LogTerrainBrush, Warning, u8"WorldData 上書きに失敗: slot={Slot} lod={Lod} grid=({GX}, {GZ})", slot, lod, gridX, gridZ);
			}
			return;
		}
		ZEN_LOG(LogTerrainBrush, Warning, u8"WorldData 上書き: 対象の地形が World に無い(slot={Slot})", slot);
	}

	void TerrainBrushSubsystem::DrawBrushRing(const Vector3f& center, const bool painting, const bool writable) const
	{
		// 円はスタンプと同じ値から出す(ProceduralLandscape.md §8.2 (f)): 中心 = IntersectTerrain の交点(XZ)、
		// 外周 = 半径(重み 0)、内周 = 半径×硬さ(重み 1 の平坦部の端)。値は IPC を丸めた後の _tool.params。
		// 描画は GPU(SceneOverlay の TerrainBrushRingPass)が深度から地表の画素だけへ描く = 今フレームの地表に沿う
		// (ドラッグ中に盛った面にも乗る・読み戻し不要)。高さは使わない。
		TerrainBrushPreview preview{};
		preview.enabled = true;
		preview.centerX = center.GetX();
		preview.centerZ = center.GetZ();
		preview.radius = _tool.params.radius;
		preview.innerRadius = _tool.params.radius * _tool.params.hardness;
		const float white[4]{ 0.92f, 0.92f, 0.92f, 1.0f };
		const float amber[4]{ 1.0f, 0.78f, 0.25f, 1.0f };
		const float red[4]{ 1.0f, 0.25f, 0.2f, 1.0f };
		const float* color{ !writable ? red : painting ? amber : white };
		for (int i = 0; i < 4; ++i)
		{
			preview.color[i] = color[i];
		}
		preview.translation = _terrainTranslation;
		_renderBinding.Scene().GetTerrainEditSession().SetBrushPreview(preview);
	}

	void TerrainBrushSubsystem::ClearBrushPreview() const
	{
		TerrainEditSession& session{ _renderBinding.Scene().GetTerrainEditSession() };
		if (session.BrushPreview().enabled)
		{
			session.SetBrushPreview(TerrainBrushPreview{});
		}
	}

	void TerrainBrushSubsystem::TrackStrokeHeights()
	{
		TerrainEditSession& session{ _renderBinding.Scene().GetTerrainEditSession() };
		Entity* entity{ _world.GetEntity(_terrainEntity) };
		const TerrainComponent* component{ entity != nullptr ? entity->FindComponentByType<TerrainComponent>() : nullptr };
		// 物理高さの配列は Resource の可変キャッシュ(FinishStroke と同じ書き口)。Body は配列を複製して持つので、
		// ここで書いても当たり判定(物理)は変わらない = ドラッグ中は CPU のレイマーチだけが新しい面を見る。
		ResTerrain* terrain{ component != nullptr ? const_cast<ResTerrain*>(component->Terrain().Get()) : nullptr };
		_asyncHeights.clear();
		session.CollectComposedReadbacks(_asyncHeights);
		if (terrain != nullptr)
		{
			const Span<float> heights{ terrain->MutablePhysicsHeights() };
			for (const TerrainComposedReadback& result : _asyncHeights)
			{
				// physics bulk の順 = lod0 record の採番順 = z 外側 x 内側 = sz * sectorsX + sx。
				const size_t ordinal{ static_cast<size_t>(result.sectorZ) * session.SectorsX() + result.sectorX };
				if ((ordinal + 1) * kSamples <= heights.size() && result.heights.size() >= kSamples)
				{
					std::memcpy(heights.data() + ordinal * kSamples, result.heights.data(), kSamples * sizeof(float));
				}
			}
		}
		// 次の分を出す(1 セクタ 1 本まで。GPU の遅延ぶん = 1〜数フレーム遅れで追従する)。
		for (const uint32_t s : session.TouchedSectors())
		{
			(void)session.RequestComposedReadbackAsync(s % session.SectorsX(), s / session.SectorsX());
		}
	}

	void TerrainBrushSubsystem::FinishStroke(const bool writePhysics)
	{
		_wasDragging = false;
		// ドラッグ中に出した非同期の読み戻しは捨てる(この後の同期読み戻しが確定値を書く。遅れて届いた古い高さで戻さない)。
		if (_sessionActive)
		{
			_renderBinding.Scene().GetTerrainEditSession().DiscardComposedReadbacks();
		}
		_haveLastStamp = false;
		_strokeBlocked = false;
		_blockedLogged = false;
		if (!_sessionActive)
		{
			return;
		}
		TerrainEditSession& session{ _renderBinding.Scene().GetTerrainEditSession() };
		const Span<const uint32_t> touched{ session.TouchedSectors() };
		if (touched.empty())
		{
			return;
		}
		++_strokeId;
		Entity* entity{ _world.GetEntity(_terrainEntity) };
		const TerrainComponent* component{ entity != nullptr ? entity->FindComponentByType<TerrainComponent>() : nullptr };
		// 物理高さは Resource の可変キャッシュ(cooked bulk は不変)。const 参照経由の Get なので書き口だけ外す。
		ResTerrain* terrain{ component != nullptr ? const_cast<ResTerrain*>(component->Terrain().Get()) : nullptr };
		WorldPhysicsAttachment* physics{ _world.Subsystems().Get<WorldPhysicsAttachment>() };
		std::vector<int16_t> delta{};
		std::vector<float> composed{};
		uint32_t sectorIndex{ 0 };
		for (const uint32_t s : touched)
		{
			const uint32_t sx{ s % session.SectorsX() }, sz{ s / session.SectorsX() };
			// (1) エディタへ差分(保存/Undo の正本)。書き込み先なしのセッション(layerId 空 = ライブ反映専用)は
			//     delta が常に 0 なので送らない(エディタ側で「層が見つからない」警告になるだけ)。
			if (_link != nullptr && _sessionLayerId.IsValid() && session.ReadbackDelta(sx, sz, delta))
			{
				const uint32_t sectorsX{ session.SectorsX() }, sectorsZ{ session.SectorsZ() };
				_link->Send<TerrainEditSectorDeltaMsg>([&](ProductBlobBuilder<TerrainEditSectorDeltaMsg>& builder)
				{
					builder.Root().terrainGuid = _terrainGuid;
					builder.Root().strokeId = _strokeId;
					builder.Root().layerId = _sessionLayerId; // セッションの層(ツールの現在値ではない)
					builder.Root().sectorX = sx;
					builder.Root().sectorZ = sz;
					builder.Root().sectorsX = sectorsX;
					builder.Root().sectorsZ = sectorsZ;
					builder.Root().sectorCount = static_cast<uint32_t>(touched.size());
					builder.Root().sectorIndex = sectorIndex;
					builder.Root().delta = builder.Append(Span<const uint8_t>{
						reinterpret_cast<const uint8_t*>(delta.data()), delta.size() * sizeof(int16_t) });
				});
			}
			++sectorIndex;
			// (2) 物理: 合成済み高さを ResTerrain の物理高さへ書き戻し、セクタの Body を作り直す。
			if (writePhysics && terrain != nullptr && session.ReadbackComposed(sx, sz, composed))
			{
				const Span<float> heights{ terrain->MutablePhysicsHeights() };
				// physics bulk の順 = lod0 record の採番順 = z 外側 x 内側 = sz * sectorsX + sx。
				const size_t ordinal{ static_cast<size_t>(sz) * session.SectorsX() + sx };
				if ((ordinal + 1) * kSamples <= heights.size())
				{
					std::memcpy(heights.data() + ordinal * kSamples, composed.data(), kSamples * sizeof(float));
					if (physics != nullptr)
					{
						(void)physics->RebuildTerrainSector(_terrainEntity, static_cast<uint32_t>(ordinal));
					}
				}
			}
		}
		session.ClearTouched();
		ZEN_LOG(LogTerrainBrush, Info, u8"ストローク {Id}: {Count} セクタを更新", _strokeId, static_cast<uint32_t>(touched.size()));
		if (writePhysics)
		{
			NotifyRiversTerrainChanged();
		}
	}

	void TerrainBrushSubsystem::NotifyRiversTerrainChanged()
	{
		// 川の水面(River.md §2-2)と道路メッシュ(§13.14)= どちらも物理高さから帯を作る = 高さが変わったら binder に
		// 作り直させる。対象は World 内の全 TerrainSplineComponent(派生型も含む。型索引で引く)。
		for (TerrainSplineComponent* terrainSpline : _world.ComponentsOf<TerrainSplineComponent>())
		{
			if (terrainSpline->Kind() == TerrainSplineKind::River || terrainSpline->Kind() == TerrainSplineKind::Road)
			{
				terrainSpline->NotifyTerrainHeightsChanged();
			}
		}
	}

	void TerrainBrushSubsystem::UploadDelta(const Guid& layerId, const uint32_t sectorX, const uint32_t sectorZ, const Span<const uint8_t> bytes, const bool initial)
	{
		if (!initial && _erosionActive)
		{
			// ベイク中の上書きは受けない(FinishErosion が侵食結果で物理高さを上書きし、張り直しで失われる)。
			if (!_erosionBlockLogged)
			{
				ZEN_LOG(LogTerrainBrush, Warning, u8"侵食ベイク {Id} の実行中は地形差分の上書き(Undo/Redo)を無視します", _erosionId);
				_erosionBlockLogged = true;
			}
			return;
		}
		if (!EnsureSession() || bytes.size() < kSamples * sizeof(int16_t))
		{
			return;
		}
		if (layerId != _sessionLayerId)
		{
			// セッションの delta は 1 層ぶん。別層の値を当てると表示が狂う(選択の切替直後に届いた旧層宛て等)。
			ZEN_LOG(LogTerrainBrush, Warning, u8"セッションの層と違う層宛ての地形差分を破棄: sector=({SX}, {SZ})", sectorX, sectorZ);
			return;
		}
		TerrainEditSession& session{ _renderBinding.Scene().GetTerrainEditSession() };
		if (sectorX >= session.SectorsX() || sectorZ >= session.SectorsZ())
		{
			ZEN_LOG(LogTerrainBrush, Warning, u8"範囲外のセクタへの地形差分を破棄: ({SX}, {SZ}) / sectors={NX}x{NZ}",
				sectorX, sectorZ, session.SectorsX(), session.SectorsZ());
			return;
		}
		std::vector<int16_t> delta(kSamples);
		std::memcpy(delta.data(), bytes.data(), kSamples * sizeof(int16_t));
		if (initial)
		{
			session.SetInitialDelta(sectorX, sectorZ, Span<const int16_t>{ delta.data(), delta.size() });
			return; // cooked と同じ絵に戻すだけ = 物理/エディタへの書き戻しは不要
		}
		session.UploadDelta(sectorX, sectorZ, Span<const int16_t>{ delta.data(), delta.size() });
		// 物理も追従させる。upload と合成はこのフレームの描画で走るので、読み戻しは 1 フレーム置いてから
		// (同フレームの Update で読むと古い delta/composed を掴み、エディタへ古い差分を返して Undo 段を汚す)。
		_pendingReadbackFrames = 2;
	}
}
