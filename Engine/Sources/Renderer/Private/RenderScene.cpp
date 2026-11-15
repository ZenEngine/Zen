#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneUpdate.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <atomic>
#include <ZnRenderer/RenderSystem.h>
#include "RayTracing/GiProbeVolume.h"
#include "VisBuffer/MeshletScene.h"
#include <ZnRenderer/SubsurfaceProfileBuffer.h>
#include <ZnRenderer/HairFeature.h>

namespace zen
{
	namespace
	{
		// scene の世代: 生成ごとに単調増加(1 始まり。0 = 無効/未指定)。破棄済み scene 宛ての packet を弾く。
		uint64_t NextSceneEpoch() noexcept
		{
			static std::atomic<uint64_t> counter{ 0 };
			return counter.fetch_add(1, std::memory_order_relaxed) + 1;
		}
	}

	RenderScene::RenderScene(RenderSystem& system)
		: _meshFeature{ std::make_unique<MeshFeature>(system.GetDevice()) }
		, _skinning{ std::make_unique<SkinningFeature>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _terrain{ std::make_unique<TerrainFeature>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache(),
			system.GetMaterialShaderCache(), *_meshFeature) }
		, _terrainEdit{ std::make_unique<TerrainEditSession>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache(), *_terrain) }
		, _terrainErosion{ std::make_unique<TerrainErosionBake>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _ocean{ std::make_unique<OceanFeature>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache(),
			system.GetMaterialShaderCache(), system.GetMaterialSystem(), *_meshFeature) }
		, _river{ std::make_unique<RiverFeature>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache(),
			system.GetMaterialShaderCache(), system.GetMaterialSystem(), *_meshFeature) }
		, _splineMesh{ std::make_unique<SplineMeshFeature>(system.GetDevice(), system.GetUploads(), *_meshFeature) }
		, _foliage{ std::make_unique<FoliageFeature>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache(),
			&system.GetMaterialShaderCache(), &system.GetMaterialSystem()) }
		, _pointLights{ std::make_unique<PointLightFeature>(system.GetDevice()) }
		, _spotLights{ std::make_unique<SpotLightFeature>(system.GetDevice()) }
		, _directionalLights{ std::make_unique<DirectionalLightFeature>(system.GetDevice()) }
		, _skyAtmosphere{ std::make_unique<SkyAtmosphereFeature>(system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _volumetricClouds{ std::make_unique<VolumetricCloudsFeature>() }
		, _volumetricFog{ std::make_unique<VolumetricFogFeature>() }
		, _postProcessVolumes{ std::make_unique<PostProcessVolumeFeature>() }
		, _skyLight{ std::make_unique<SkyLightFeature>(system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache()) }
	, _reflectionProbe{ std::make_unique<ReflectionProbeFeature>(system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _decals{ std::make_unique<DecalFeature>() }
		, _effects{ std::make_unique<EffectFeature>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _editorIcons{ std::make_unique<EditorIconFeature>(
			system.GetDevice(), system.GetUploads(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _rayTracing{ std::make_unique<RayTracingScene>(system.GetDevice(), system.GetRenderMeshSystem()) }
		, _giProbeVolume{ std::make_unique<GiProbeVolume>(
			system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache()) }
		, _meshletScene{ std::make_unique<MeshletScene>(system.GetDevice(), &system.GetRenderMeshSystem().Streamer()) }
		, _subsurfaceProfiles{ std::make_unique<SubsurfaceProfileBuffer>(system.GetDevice()) }
		, _hair{ std::make_unique<HairFeature>(system.GetDevice(), system.GetUploads()) }
		, _epoch{ NextSceneEpoch() }
		, _system{ system }
		, _materials{ system.GetMaterialSystem() }
		, _materialCollections{ system.GetMaterialCollectionBuffer() }
		, _materialShaders{ system.GetMaterialShaderCache() }
		, _samplers{ system.GetSamplerCache() }
	{
		// 組み込みの draw-packet feature を列挙対象へ(light features は draw packet を出さないので載せない)。
		// EditorIconFeature は **必ず MeshFeature の後**: Picking/SelectionMask リストでアイコン packet
		// (専用 PSO 持ち)がメッシュ packet(PSO 無効 = パス側 set-once)の後に並ぶ前提のため。
		_features.push_back(_meshFeature.get());
		_features.push_back(_editorIcons.get());
		_features.push_back(_effects.get()); // Translucent リストへ DrawIndirect(シミュレーションは AddEffectSimulation)
		// 共有マテリアルバッファは参照で結線(SRV index は feature が record 時に毎フレーム pull する。
		// index をキャッシュするとバッファ再生成=SRV 変化で stale になるため、キャッシュ API は持たない)。
		_meshFeature->SetMaterialSystem(&system.GetMaterialSystem());
		_effects->SetMaterialSystem(&system.GetMaterialSystem()); // 粒をマテリアルで描くときの共有パラメータバッファ
		_rayTracing->SetSurfaceBake(&system.GetRtSurfaceBakeCache()); // ヒット面の焼き(全シーン共有。RtSurfaceBake.md)

		// 型キー登録(Get<T>/Find<T>)。typed getter と同じ実体を指す非所有ビュー。
		RegisterFeature(FeatureKey<MeshFeature>(), _meshFeature.get());
		RegisterFeature(FeatureKey<SkinningFeature>(), _skinning.get());
		RegisterFeature(FeatureKey<TerrainFeature>(), _terrain.get());
		RegisterFeature(FeatureKey<OceanFeature>(), _ocean.get());
		RegisterFeature(FeatureKey<RiverFeature>(), _river.get());
		RegisterFeature(FeatureKey<SplineMeshFeature>(), _splineMesh.get());
		RegisterFeature(FeatureKey<PointLightFeature>(), _pointLights.get());
		RegisterFeature(FeatureKey<SpotLightFeature>(), _spotLights.get());
		RegisterFeature(FeatureKey<DirectionalLightFeature>(), _directionalLights.get());
		RegisterFeature(FeatureKey<SkyAtmosphereFeature>(), _skyAtmosphere.get());
		RegisterFeature(FeatureKey<VolumetricCloudsFeature>(), _volumetricClouds.get());
		RegisterFeature(FeatureKey<VolumetricFogFeature>(), _volumetricFog.get());
		RegisterFeature(FeatureKey<PostProcessVolumeFeature>(), _postProcessVolumes.get());
		RegisterFeature(FeatureKey<SkyLightFeature>(), _skyLight.get());
		RegisterFeature(FeatureKey<ReflectionProbeFeature>(), _reflectionProbe.get());
		RegisterFeature(FeatureKey<DecalFeature>(), _decals.get());
		RegisterFeature(FeatureKey<EffectFeature>(), _effects.get());
		RegisterFeature(FeatureKey<EditorIconFeature>(), _editorIcons.get());
		RegisterFeature(FeatureKey<RayTracingScene>(), _rayTracing.get());
		RegisterFeature(FeatureKey<MeshletScene>(), _meshletScene.get());

		_system.RegisterScene(*this); // 描画フレーム末尾(RenderSystem::EndRenderFrame)の巡回対象
	}

	void RenderScene::EndRenderFrame()
	{
		_meshFeature->EndFrame(); // TAA velocity 用: prevTransform を描いた transform へ追従
		_hair->EndFrame();        // 髪の速度も同じ(インスタンスの前フレームの変換)
	}

	RenderMeshSystem& RenderScene::GetRenderMeshSystem() const noexcept
	{
		return _system.GetRenderMeshSystem();
	}

	RenderSceneUpdateResult RenderScene::ApplyUpdate(const RenderSceneUpdate& update)
	{
		RenderSceneUpdateResult result{};
		result.sequence = update.sequence;
		if (update.sceneEpoch != _epoch)
		{
			// 破棄済み(または別の)scene 宛て。キューを跨いで遅着した packet は丸ごと捨てる。
			result.rejected = true;
			return result;
		}
		// 同一 producer からの packet は単調増加で届く契約(同スレッドの今は常に成立。並行段ではキューが FIFO なので保たれる)。
		// 逆順は producer 側の採番バグ。sequence = 0 は「順序主張なし」(テスト / ツールの手作り packet)で、記録も更新しない
		// = 正規 producer の連番を追い越さない。
		if (update.sequence != 0)
		{
			ZEN_ASSERT_MSG(update.sequence > _lastUpdateSequence,
				u8"RenderSceneUpdate の sequence が逆行した({Seq} <= {Last})", update.sequence, _lastUpdateSequence);
			_lastUpdateSequence = update.sequence;
		}
		// 種類ごとの節を、その種類の Feature へ(節どうしは独立。順は宣言順で固定)。
		GetPointLightFeature().ApplyChanges(update.pointLights);
		GetSpotLightFeature().ApplyChanges(update.spotLights);
		GetDirectionalLightFeature().ApplyChanges(update.directionalLights);
		const RenderMeshSystem& meshSystem{ GetRenderMeshSystem() };
		GetMeshFeature().ApplyChanges(update.staticMeshes, meshSystem);
		GetSkinningFeature().ApplyChanges(update.skinnedMeshes, GetMeshFeature(), meshSystem);
		return result;
	}

	size_t RenderScene::UpdateObjectCount() const noexcept
	{
		return GetPointLightFeature().ObjectCount() + GetSpotLightFeature().ObjectCount() + GetDirectionalLightFeature().ObjectCount()
			+ GetMeshFeature().StaticObjectCount() + GetSkinningFeature().ObjectCount();
	}

	RenderScene::~RenderScene()
	{
		_system.UnregisterScene(*this);
		// 拡張 feature は組み込みより先に(登録の逆順で)畳む(組み込み feature に依存し得るため)。
		while (!_ownedFeatures.empty())
		{
			_ownedFeatures.pop_back();
		}
	}

	void RenderScene::RegisterFeature(const uint32_t key, void* feature)
	{
		ZEN_CHECK(feature != nullptr);
		const auto [it, inserted]{ _featureByKey.emplace(key, feature) };
		ZEN_CHECK(inserted); // 同一型の二重登録(名前ハッシュの衝突を含む)
		(void)it;
	}

	void RenderScene::RegisterOwnedFeature(const uint32_t key, std::unique_ptr<void, void (*)(void*)> feature, IRenderFeature* drawFeature)
	{
		RegisterFeature(key, feature.get());
		_ownedFeatures.push_back(OwnedFeature{ std::move(feature) });
		if (drawFeature != nullptr)
		{
			AddFeature(drawFeature);
		}
	}

	void* RenderScene::FindFeatureByKey(const uint32_t key) const noexcept
	{
		const auto it{ _featureByKey.find(key) };
		return it != _featureByKey.end() ? it->second : nullptr;
	}

	void RenderScene::AddFeature(IRenderFeature* feature)
	{
		if (feature != nullptr)
		{
			_features.push_back(feature);
		}
	}
}
