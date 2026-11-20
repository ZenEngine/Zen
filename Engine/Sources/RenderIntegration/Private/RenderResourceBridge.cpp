#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Terrain/TerrainWorldData.h> // TerrainWorldDataSlot / TerrainWorldDataLayerForSlot(行スロット → cook 層)
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderer/SubsurfaceProfileBuffer.h>
#include <ZnRenderer/RenderTerrainSystem.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Hal/PlatformInstant.h> // 準備(bulk 読み / 生成)の計測(ResourceGenerationSwap.md §0)
#include <algorithm>
#include <vector>
#include <ZnEngine/Assets/ResMaterial.h> // SourceGuid(Resolve のキー)
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include "MaterialBindingCache.h"
#include "MaterialCollectionResidency.h"
#include "TextureResidency.h"
#include "MeshPageSource.h"
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderer/RenderSceneWriteGate.h> // 基準 1 の計数(§7-7 の段 B0)

namespace zen
{
	namespace
	{
		/** 関数を抜ける時に、経過時間と回数を累計へ足す(計測用)。 */
		struct ResolveTimer final
		{
			ResolveTimer(double& seconds, uint64_t& calls) noexcept : _seconds{ seconds } { ++calls; }
			~ResolveTimer() { _seconds += _start.ElapsedAsSeconds(); }
			ResolveTimer(const ResolveTimer&) = delete;
			ResolveTimer& operator=(const ResolveTimer&) = delete;

			double& _seconds;
			PlatformInstant _start{ PlatformInstant::Now() };
		};
	}

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderResourceBridge, Info, All);
	}

	RenderResourceBridge::RenderResourceBridge(ResourceManager& resources, RenderScene& scene,
		RenderTextureSystem& renderTextures, RenderMeshSystem& renderMeshes, RenderTerrainSystem& renderTerrains)
		: _resources{ resources }
		, _scene{ scene }
		, _renderTextures{ renderTextures }
		, _renderMeshes{ renderMeshes }
		, _renderTerrains{ renderTerrains }
		, _textures{ std::make_unique<TextureResidency>(renderTextures) }
		, _collections{ std::make_unique<MaterialCollectionResidency>(scene.GetMaterialCollectionBuffer()) }
		, _materials{ std::make_unique<MaterialBindingCache>(
			resources, *_textures, scene.GetMaterialSystem(), scene.GetMaterialShaderCache(), scene.GetSamplerCache(),
			*_collections, scene.GetMaterialCollectionBuffer(), scene.GetSubsurfaceProfiles().Table()) }
	{
		_terrainRetireToken = _renderTerrains.AddRetireListener(
			[this](const TerrainRenderResource& terrain) { ReleaseTerrainHolders(terrain); });
	}

	RenderResourceBridge::~RenderResourceBridge()
	{
		_renderTerrains.RemoveRetireListener(_terrainRetireToken);
	}

	void RenderResourceBridge::ReleaseTerrainHolders(const TerrainRenderResource& terrain)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::ReleaseTerrainHolders");
		// 旧実体は描画フレーム末尾(RenderSystem::EndRenderFrame の DrainRetired)で破棄される。それより前に、生ポインタを持つ全保持者から外す
		// (インスタンスは handle を残して terrain=null になり、binder の再同期が新世代で Acquire し直す)。
		_scene.GetTerrainFeature().ReleaseAllFor(terrain);
		// 植生/バイオームの生成 CS は WorldData テーブルの bindless index を定数でコピーして持つ。再同期までの間に
		// 解放済みの枠を読ませないよう、この実体のテーブルを参照している範囲は地形なしに落とす。
		_scene.GetFoliageFeature().InvalidateWorldData(terrain.WorldData().tableSrv);
		if (_scene.GetTerrainEditSession().Terrain() == &terrain)
		{
			_scene.GetTerrainEditSession().End();
		}
		if (_scene.GetTerrainErosionBake().Terrain() == &terrain)
		{
			_scene.GetTerrainErosionBake().End();
		}
	}

	const StaticMeshRenderResource* RenderResourceBridge::ResolveMesh(const ResStaticMesh& mesh)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::ResolveMesh");
		const ResolveTimer timer{ _resolveCost.meshSeconds, _resolveCost.meshCalls };
		const RenderMeshView* data{ mesh.MeshData() };
		if (data == nullptr || !data->hasRenderData)
		{
			// 未ロード/復号失敗 = 未解決。描画データ無し(Server profile の strip)は GPU 化しない
			// (Collision.md D3。物理と bounds だけの product)。
			return nullptr;
		}
		// ページ化メッシュ(Docs/Design/MeshStreaming.md): ページ本体の読み出し元を渡す(この世代の CAS blob を範囲で読む)。
		std::shared_ptr<IMeshPageSource> pageSource{};
		if (data->streaming.paged && mesh.PageChunkSource() != nullptr)
		{
			if (!_meshPageReader)
			{
				_meshPageReader = std::make_shared<TextureMipReader>();
			}
			String label{ u8"StaticMesh " };
			label += mesh.SourceGuid().ToString();
			pageSource = std::make_shared<CookedMeshPageSource>(_meshPageReader, mesh.PageChunkSource(), std::u8string{ label.c_str() });
		}
		const StaticMeshRenderResource* resource{
			_renderMeshes.Resolve(RenderAssetKey{ mesh.SourceGuid(), mesh.Generation() }, *data, std::move(pageSource)) };
		if (resource != nullptr)
		{
			// GPU 化済み = レンダー CPU bulk は不要(upload は staging へ同期 memcpy 済み)。
			// GPU 実体はグローバル共有(Guid+世代キー)なので evict は無条件で安全。payload
			// (subMeshes/凸包)と complex コリジョンは常駐のまま=物理/可視化は動き続ける。
			// 落とすのは GPU 化したこのインスタンス(id で引かない: 再読み込みの間は、id が読み込み中の新しい世代を指しうる)。
			_resources.EvictCpuBulk(mesh);
		}
		return resource;
	}

	const StaticMeshRenderResource* RenderResourceBridge::FindOrRequestMesh(const ResStaticMesh& mesh)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::FindOrRequestMesh");
		if (_meshPreparation == MeshPreparation::Immediate)
		{
			return ResolveMesh(mesh); // その場で作る(プレビュー・テスト・ツール)
		}
		const RenderAssetKey key{ mesh.SourceGuid(), mesh.Generation() };
		if (const StaticMeshRenderResource* const resource{ _renderMeshes.Find(key) })
		{
			return resource; // 準備済み(ほかの scene の結線が先に頼んだ場合も含む)
		}
		if (_preparingMeshes.contains(key) || _failedMeshPreparations.contains(key))
		{
			return nullptr; // 要求済み・結果待ち / この世代は準備に失敗した(頼み直さない)
		}
		const RenderMeshView* const data{ mesh.MeshData() };
		if (data == nullptr || !data->hasRenderData)
		{
			return nullptr; // 未ロード / 復号失敗 / 描画データ無し(ResolveMesh と同じ判定)
		}
		// CPU の描画データが無い資産(GPU 化の後に bulk を捨てた古い世代)は、作り直せないので要求しない
		// (再読み込み中に ResourceManager が返す前の世代。新しい世代の Ready で別のキーとして頼み直される)。
		const bool hasBulk{ data->streaming.paged
			? (!data->streaming.rootBlock.empty() && !data->streaming.fallbackIndices.empty())
			: (!data->vertices.empty() || !data->packedVertexStream.empty()) };
		if (!hasBulk)
		{
			return nullptr;
		}
		RenderMeshSystem::PrepareRequest request{};
		request.key = key;
		request.data = data;
		if (data->streaming.paged && mesh.PageChunkSource() != nullptr)
		{
			if (!_meshPageReader)
			{
				_meshPageReader = std::make_shared<TextureMipReader>();
			}
			String label{ u8"StaticMesh " };
			label += mesh.SourceGuid().ToString();
			request.pageSource = std::make_shared<CookedMeshPageSource>(_meshPageReader, mesh.PageChunkSource(), std::u8string{ label.c_str() });
		}
		_pendingMeshRequests.push_back(std::move(request));
		_preparingMeshes.emplace(key, TResourcePtr<ResStaticMesh>{ &mesh }); // 結果が返るまで資産を生かす
		return nullptr;
	}

	RenderResourceBridge::MeshReadiness RenderResourceBridge::RequestMesh(const ResStaticMesh& mesh)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::RequestMesh");
		if (FindOrRequestMesh(mesh) != nullptr)
		{
			return MeshReadiness::Ready;
		}
		// 上の呼び出しが要求を積んだ(または前から結果待ち)なら準備中。それ以外は、待っても来ない。
		return _preparingMeshes.contains(RenderAssetKey{ mesh.SourceGuid(), mesh.Generation() })
			? MeshReadiness::Preparing : MeshReadiness::Unavailable;
	}

	bool RenderResourceBridge::TakePendingMeshPreparations(std::vector<RenderMeshSystem::PrepareRequest>& out)
	{
		if (_pendingMeshRequests.empty())
		{
			return false;
		}
		for (RenderMeshSystem::PrepareRequest& request : _pendingMeshRequests)
		{
			out.push_back(std::move(request));
		}
		_pendingMeshRequests.clear();
		return true;
	}

	void RenderResourceBridge::QueueMeshRetire(const RenderAssetKey& key)
	{
		_failedMeshPreparations.erase(key);
		_pendingMeshRetires.push_back(key);
	}

	void RenderResourceBridge::QueueSkinnedMeshRetire(const RenderAssetKey& key)
	{
		_failedMeshPreparations.erase(key);
		_pendingSkinnedMeshRetires.push_back(key);
	}

	bool RenderResourceBridge::TakePendingMeshRetires(std::vector<RenderAssetKey>& out, std::vector<RenderAssetKey>& outSkinned)
	{
		if (_pendingMeshRetires.empty() && _pendingSkinnedMeshRetires.empty())
		{
			return false;
		}
		out.insert(out.end(), _pendingMeshRetires.begin(), _pendingMeshRetires.end());
		_pendingMeshRetires.clear();
		outSkinned.insert(outSkinned.end(), _pendingSkinnedMeshRetires.begin(), _pendingSkinnedMeshRetires.end());
		_pendingSkinnedMeshRetires.clear();
		return true;
	}

	void RenderResourceBridge::ApplyPendingMeshRetires()
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::ApplyPendingMeshRetires");
		for (const RenderAssetKey& key : _pendingMeshRetires)
		{
			(void)_renderMeshes.Retire(key);
		}
		_pendingMeshRetires.clear();
		for (const RenderAssetKey& key : _pendingSkinnedMeshRetires)
		{
			(void)_renderMeshes.RetireSkinned(key);
		}
		_pendingSkinnedMeshRetires.clear();
	}

	const SkinnedMeshRenderResource* RenderResourceBridge::FindOrRequestSkinnedMesh(const ResSkinnedMesh& mesh)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::FindOrRequestSkinnedMesh");
		if (_meshPreparation == MeshPreparation::Immediate)
		{
			return ResolveSkinnedMesh(mesh); // その場で作る(プレビュー・テスト・ツール)
		}
		const ResolveTimer timer{ _resolveCost.meshSeconds, _resolveCost.meshCalls };
		const RenderAssetKey key{ mesh.SourceGuid(), mesh.Generation() };
		if (const SkinnedMeshRenderResource* const resource{ _renderMeshes.FindSkinned(key) })
		{
			return resource;
		}
		if (_preparingSkinnedMeshes.contains(key) || _failedMeshPreparations.contains(key))
		{
			return nullptr; // 要求済み・結果待ち / この世代は準備に失敗した(頼み直さない)
		}
		const SkinnedRenderMeshView* const data{ mesh.MeshData() };
		if (data == nullptr)
		{
			return nullptr; // 描画データなし(ResolveSkinnedMesh と同じ判定)
		}
		RenderMeshSystem::SkinnedPrepareRequest request{};
		request.key = key;
		request.data = data;
		request.lods = mesh.Lods();
		_pendingSkinnedMeshRequests.push_back(request);
		_preparingSkinnedMeshes.emplace(key, TResourcePtr<ResSkinnedMesh>{ &mesh }); // 結果が返るまで資産を生かす
		return nullptr;
	}

	bool RenderResourceBridge::TakePendingSkinnedMeshPreparations(std::vector<RenderMeshSystem::SkinnedPrepareRequest>& out)
	{
		if (_pendingSkinnedMeshRequests.empty())
		{
			return false;
		}
		out.insert(out.end(), _pendingSkinnedMeshRequests.begin(), _pendingSkinnedMeshRequests.end());
		_pendingSkinnedMeshRequests.clear();
		return true;
	}

	void RenderResourceBridge::CompleteMeshPreparations(const Span<const RenderMeshSystem::PrepareResult> results,
		std::vector<Guid>& outReady, std::vector<Guid>& outSkinnedReady)
	{
		for (const RenderMeshSystem::PrepareResult& result : results)
		{
			if (result.skinned)
			{
				const auto it{ _preparingSkinnedMeshes.find(result.key) };
				if (it == _preparingSkinnedMeshes.end())
				{
					continue; // 自分が頼んだ物ではない
				}
				if (result.ok)
				{
					outSkinnedReady.push_back(result.key.id);
				}
				else
				{
					ZEN_LOG(LogRenderResourceBridge, Warning, u8"スキンメッシュの GPU への準備ができませんでした(描かれません): {Guid} 世代 {Generation}",
						result.key.id.ToString(), result.key.generation);
					_failedMeshPreparations.emplace(result.key, true);
				}
				_preparingSkinnedMeshes.erase(it);
				continue;
			}
			const auto it{ _preparingMeshes.find(result.key) };
			if (it == _preparingMeshes.end())
			{
				continue; // 自分が頼んだ物ではない(ほかの scene の結線の要求)
			}
			if (result.ok)
			{
				// GPU 化済み = レンダー CPU bulk は不要(ResolveMesh と同じ)。落とすのは**準備した世代のインスタンス**
				// (id で引かない: 準備の間に再読み込みが始まっていると、id は読み込み中の新しい世代を指す)。
				_resources.EvictCpuBulk(*it->second.Get());
				outReady.push_back(result.key.id);
			}
			else
			{
				ZEN_LOG(LogRenderResourceBridge, Warning, u8"メッシュの GPU への準備ができませんでした(描かれません): {Guid} 世代 {Generation}",
					result.key.id.ToString(), result.key.generation);
				_failedMeshPreparations.emplace(result.key, true);
			}
			_preparingMeshes.erase(it); // ピンを外す(ゲーム側 = 参照 0 の処理はメインスレッド)
		}
	}

	const SkinnedMeshRenderResource* RenderResourceBridge::ResolveSkinnedMesh(const ResSkinnedMesh& mesh)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::ResolveSkinnedMesh");
		const ResolveTimer timer{ _resolveCost.meshSeconds, _resolveCost.meshCalls };
		const SkinnedRenderMeshView* data{ mesh.MeshData() };
		if (data == nullptr)
		{
			return nullptr;
		}
		return _renderMeshes.ResolveSkinned(
			RenderAssetKey{ mesh.SourceGuid(), mesh.Generation() }, *data, mesh.Lods());
	}

	uint32_t RenderResourceBridge::ResolveTexture(const ResTexture& texture)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::ResolveTexture");
		const ResolveTimer timer{ _resolveCost.textureSeconds, _resolveCost.textureCalls };
		// 再ロード中は、新しい世代が使える(全 mip が揃う)まで旧世代で代わりに描く(旧世代は後継が使えて猶予を過ぎるまで
		// 退役しない。使えるようになった通知で呼び出し側が引き直す)。
		bool provisional{ false };
		return _textures->EnsureWithFallback(texture, TextureResidency::MipUse::AllMipsRequired, provisional);
	}

	void RenderResourceBridge::PrepareDeclaredTexture(const ResTexture& texture, const AssetRefUsage usage)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::PrepareDeclaredTexture");
		if (EnumContainsFlags(usage, AssetRefUsage::FullMipResidency))
		{
			(void)_textures->Ensure(texture, TextureResidency::MipUse::AllMipsRequired); // 作成 + 全 mip の要求(状態は見ない)
		}
	}

	uint64_t RenderResourceBridge::CollectTextureResidencyChangesSince(const uint64_t sinceSequence, std::vector<Guid>& outIds) const
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::CollectTextureResidencyChangesSince");
		return _textures->CollectResidencyChangesSince(sinceSequence, outIds);
	}

	uint32_t RenderResourceBridge::ResolveTextureCube(const ResTextureCube& texture)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::ResolveTextureCube");
		const ResolveTimer timer{ _resolveCost.textureSeconds, _resolveCost.textureCalls };
		return _textures->EnsureCube(texture);
	}

	const TerrainRenderResource* RenderResourceBridge::FindTerrain(const ResTerrain& terrain) const noexcept
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::FindTerrain");
		if (!terrain.IsLoaded())
		{
			return nullptr;
		}
		return _renderTerrains.Find(RenderAssetKey{ terrain.SourceGuid(), terrain.Generation() });
	}

	/** 地形 bulk 読みのジョブ(ワーカーで走る。ResTerrain の ReadNode* はファイル読みだけで状態を持たない = スレッド自由)。 */
	struct RenderResourceBridge::TerrainPrepareJob final
	{
		TResourcePtr<ResTerrain> pin{}; // 新世代を生かす(準備中に旧世代へ差し戻されても読みは安全に終わる)
		RenderAssetKey key{};
		std::vector<std::vector<uint16_t>> heights{};
		std::vector<std::vector<uint8_t>> materials{};
		std::vector<std::vector<uint8_t>> slopes{};
		std::vector<std::vector<uint8_t>> curvatures{};
		std::vector<std::vector<uint8_t>> extras[kTerrainRenderWorldDataExtraCount]{}; // 追加層(スロット 4..15)
		std::vector<TerrainNodeDesc> nodes{};
		std::vector<RenderMeshData> topology{}; // 共有トポロジ(LOD 段ごと)= 純 CPU。ワーカーで作る(共有実体が常駐済みなら省く)
		bool buildTopology{ true };
		double readMs{ 0.0 };

		/** 全ノードの bulk を読んで node desc に詰める(GPU には触れない)。 */
		void Read()
		{
			const PlatformInstant start{ PlatformInstant::Now() };
			const ResTerrain& terrain{ *pin };
			const Span<const TerrainNodeRecord> records{ terrain.Nodes() };
			heights.assign(records.size(), {});
			materials.assign(records.size(), {});
			slopes.assign(records.size(), {});
			curvatures.assign(records.size(), {});
			for (auto& e : extras) e.assign(records.size(), {});
			nodes.assign(records.size(), TerrainNodeDesc{});
			for (size_t i = 0; i < records.size(); ++i)
			{
				const TerrainNodeRecord& record{ records[i] };
				TerrainNodeDesc& node{ nodes[i] };
				node.lod = record.lod;
				node.gridX = record.gridX;
				node.gridZ = record.gridZ;
				node.minHeight = record.minHeight;
				node.maxHeight = record.maxHeight;
				node.childBase = record.childBase;
				if (terrain.ReadNodeHeights(static_cast<uint32_t>(i), heights[i]))
				{
					node.heights = Span<const uint16_t>{ heights[i].data(), heights[i].size() };
				}
				if (terrain.ReadNodeMaterialIds(static_cast<uint32_t>(i), materials[i]))
				{
					node.materialIds = Span<const uint8_t>{ materials[i].data(), materials[i].size() };
				}
				if (terrain.ReadNodeWorldData(static_cast<uint32_t>(i), TerrainWorldDataLayer::Slope, slopes[i]))
				{
					node.slope = Span<const uint8_t>{ slopes[i].data(), slopes[i].size() };
				}
				if (terrain.ReadNodeWorldData(static_cast<uint32_t>(i), TerrainWorldDataLayer::Curvature, curvatures[i]))
				{
					node.curvature = Span<const uint8_t>{ curvatures[i].data(), curvatures[i].size() };
				}
				for (uint32_t k = 0; k < kTerrainRenderWorldDataExtraCount; ++k)
				{
					TerrainWorldDataLayer layer{};
					if (!TerrainWorldDataLayerForSlot(static_cast<TerrainWorldDataSlot>(kTerrainRenderWorldDataExtraFirstSlot + k), layer)) continue;
					if (!terrain.HasWorldDataLayer(layer)) continue;
					if (terrain.ReadNodeWorldData(static_cast<uint32_t>(i), layer, extras[k][i]))
					{
						node.worldDataExtra[k] = Span<const uint8_t>{ extras[k][i].data(), extras[k][i].size() };
					}
				}
			}
			if (buildTopology)
			{
				const TerrainProduct& product{ *terrain.Product() };
				topology = TerrainRenderResource::BuildTopology(product.sampleSpacing, product.heightOffset, product.heightScale, product.lodCount);
			}
			readMs = start.ElapsedAsSeconds() * 1000.0;
		}
	};

	const TerrainRenderResource* RenderResourceBridge::CreateTerrainFromJob(TerrainPrepareJob& job)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::CreateTerrainFromJob");
		// メインスレッド: 層テクスチャの解決(常駐)+ view を組んで GPU 実体を作る(テクスチャ生成 + upload の enqueue)。
		const ResTerrain& terrain{ *job.pin };
		const TerrainProduct& product{ *terrain.Product() };
		const PlatformInstant start{ PlatformInstant::Now() };
		std::vector<TerrainLayerDesc> layers{};
		std::vector<TerrainLayerTextures> layerTextures{};
		for (const TerrainLayerRecord& record : terrain.Layers())
		{
			TerrainLayerDesc layer{};
			layer.tilingMeters = record.tilingMeters;
			layer.heightBlendSharpness = record.heightBlendSharpness;
			layer.coverageSlopeStartDeg = record.coverageSlopeStartDeg;
			layer.coverageSlopeEndDeg = record.coverageSlopeEndDeg;
			layer.coverageHeightStart = record.coverageHeightStart;
			layer.coverageHeightEnd = record.coverageHeightEnd;
			layer.coverageStrength = record.coverageStrength;
			// 準備状態を見るだけ(読み込みの要求は依存解決時 = 地形 product の ImportMap の Soft + FullMipResidency が済ませている)。
			// まだ使えない層は無効で作り、テクスチャの状態変化(RefreshTerrainLayerTextures)で層テーブルの行だけ書き換える。
			layer.albedoSrv = ResolveTerrainLayerTexture(record.albedo);
			layer.normalSrv = ResolveTerrainLayerTexture(record.normal);
			layer.armSrv = ResolveTerrainLayerTexture(record.arm);
			layers.push_back(layer);
			layerTextures.push_back(TerrainLayerTextures{ record.albedo, record.normal, record.arm });
		}
		TerrainRenderView view{};
		view.originX = product.originX;
		view.originY = product.originY;
		view.originZ = product.originZ;
		view.sampleSpacing = product.sampleSpacing;
		view.heightOffset = product.heightOffset;
		view.heightScale = product.heightScale;
		view.sectorsX = product.sectorsX;
		view.sectorsZ = product.sectorsZ;
		view.lodCount = product.lodCount;
		view.rootCount = product.rootCount;
		view.nodes = Span<const TerrainNodeDesc>{ job.nodes.data(), job.nodes.size() };
		view.layers = Span<const TerrainLayerDesc>{ layers.data(), layers.size() };
		view.topology = Span<const RenderMeshData>{ job.topology.data(), job.topology.size() };
		const TerrainRenderResource* result{ _renderTerrains.Resolve(job.key, view) };
		if (result != nullptr)
		{
			_terrainLayerTextures[job.key] = std::move(layerTextures);
		}
		ZEN_LOG(LogRenderResourceBridge, Info, u8"地形 GPU 実体を用意: generation={Gen} nodes={Nodes} bulk 読み={ReadMs}ms 生成={CreateMs}ms 成功={Ok}",
			job.key.generation, static_cast<uint32_t>(job.nodes.size()), job.readMs, start.ElapsedAsSeconds() * 1000.0, result != nullptr);
		return result;
	}

	const TerrainRenderResource* RenderResourceBridge::ResolveTerrain(const ResTerrain& terrain)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::ResolveTerrain");
		if (!terrain.IsLoaded())
		{
			return nullptr;
		}
		const RenderAssetKey key{ terrain.SourceGuid(), terrain.Generation() };
		if (const TerrainRenderResource* existing{ _renderTerrains.Find(key) })
		{
			return existing;
		}
		if (_renderTerrains.IsSupersededGeneration(key))
		{
			return nullptr; // 置き換え済みの世代(bulk を読む前に止める。RenderTerrainSystem::Resolve も拒否する)
		}
		// 同期経路(初回ロード / 採用判断の無い World / 植生・バイオームの結線)。準備中のジョブがあればそれを待たずに
		// 読み直す(MVP: 全ノード常駐。ストリーミングは M4)。
		TerrainPrepareJob job{};
		job.pin = TResourcePtr<ResTerrain>{ &terrain };
		job.key = key;
		job.Read();
		return CreateTerrainFromJob(job);
	}

	RenderResourceBridge::TerrainPrepareResult RenderResourceBridge::PrepareTerrain(const ResTerrain& terrain)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::PrepareTerrain");
		if (!terrain.IsLoaded())
		{
			return TerrainPrepareResult::Preparing;
		}
		const RenderAssetKey key{ terrain.SourceGuid(), terrain.Generation() };
		if (_renderTerrains.Find(key) != nullptr)
		{
			_pendingTerrains.erase(key);
			return TerrainPrepareResult::Ready;
		}
		if (_renderTerrains.IsSupersededGeneration(key))
		{
			_pendingTerrains.erase(key);
			return TerrainPrepareResult::Failed;
		}
		if (const auto it{ _pendingTerrains.find(key) }; it != _pendingTerrains.end())
		{
			PendingTerrainPrepare& pending{ it->second };
			if (!(pending.task.IsValid() && pending.task.IsComplete()))
			{
				return TerrainPrepareResult::Preparing;
			}
			std::shared_ptr<TerrainPrepareJob> job{ std::move(pending.job) };
			_pendingTerrains.erase(it);
			return CreateTerrainFromJob(*job) != nullptr ? TerrainPrepareResult::Ready : TerrainPrepareResult::Failed;
		}
		// 同時準備の上限(§2.2/§3-7)= 同じ資産は 1 本。走っている古い世代のジョブが終わるまで新しい世代は待つ
		// (終わった古いジョブは次の呼び出しで捨てられる = 最新に集約)。
		for (auto it{ _pendingTerrains.begin() }; it != _pendingTerrains.end();)
		{
			if (it->first.id != key.id)
			{
				++it;
				continue;
			}
			if (!(it->second.task.IsValid() && it->second.task.IsComplete()))
			{
				return TerrainPrepareResult::Preparing; // 古い世代の bulk 読みが走行中
			}
			it = _pendingTerrains.erase(it); // 古い世代の完了済みジョブ(採用されない)を捨てる
		}
		auto job{ std::make_shared<TerrainPrepareJob>() };
		job->pin = TResourcePtr<ResTerrain>{ &terrain };
		job->key = key;
		{
			const TerrainProduct& product{ *terrain.Product() };
			job->buildTopology = !_renderTerrains.HasSharedTopology(
				RenderTerrainSystem::TopologyKey{ product.sampleSpacing, product.heightOffset, product.heightScale, product.lodCount });
		}
		if (_tasks != nullptr)
		{
			PendingTerrainPrepare pending{};
			pending.job = job;
			pending.task = _tasks->Launch(TaskDesc{ .name = u8"TerrainBulkRead" }, [job]() { job->Read(); });
			_pendingTerrains.emplace(key, std::move(pending));
			return TerrainPrepareResult::Preparing;
		}
		job->Read(); // 同期(TaskSystem 無し)
		return CreateTerrainFromJob(*job) != nullptr ? TerrainPrepareResult::Ready : TerrainPrepareResult::Failed;
	}

	void RenderResourceBridge::DiscardTerrainPrepare(const ResTerrain& terrain)
	{
		_pendingTerrains.erase(RenderAssetKey{ terrain.SourceGuid(), terrain.Generation() });
	}

	bool RenderResourceBridge::UploadTerrainWorldData(const TerrainRenderResource& resource, const uint32_t nodeIndex,
		const uint32_t slot, const Span<const uint8_t> data)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::UploadTerrainWorldData");
		return _renderTerrains.UploadWorldDataLayer(resource, nodeIndex, slot, data);
	}

	TerrainGenerationRef RenderResourceBridge::HoldTerrain(const TerrainRenderResource& resource)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::HoldTerrain");
		return _renderTerrains.Hold(resource);
	}

	bool RenderResourceBridge::SupersedeTerrain(const Guid& guid)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::SupersedeTerrain");
		return _renderTerrains.Supersede(guid);
	}

	bool RenderResourceBridge::InvalidateTerrain(const Guid& guid)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::InvalidateTerrain");
		return _renderTerrains.Invalidate(guid);
	}

	MeshMaterialBinding RenderResourceBridge::ResolveMaterial(const ResMaterial& material)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::ResolveMaterial");
		const ResolveTimer timer{ _resolveCost.materialSeconds, _resolveCost.materialCalls };
		return _materials->Resolve(material.SourceGuid(), material);
	}

	void RenderResourceBridge::SetMeshPreparation(const MeshPreparation mode) noexcept
	{
		_meshPreparation = mode;
		_materials->SetDeferredPipelines(mode == MeshPreparation::Deferred);
	}

	MeshMaterialBinding RenderResourceBridge::FindOrRequestMaterial(const ResMaterial& material, bool& outPending)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::FindOrRequestMaterial");
		const ResolveTimer timer{ _resolveCost.materialSeconds, _resolveCost.materialCalls };
		return _materials->FindOrRequest(material.SourceGuid(), material, outPending);
	}

	void RenderResourceBridge::CollectPreparedMaterials(std::vector<Guid>& out)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::CollectPreparedMaterials");
		_materials->CollectPipelineReady(out);
	}

	size_t RenderResourceBridge::PreparingMaterialCount() const noexcept
	{
		return _materials->WaitingOnPipelinesCount();
	}

	MeshMaterialBinding RenderResourceBridge::FallbackMaterial() const
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::FallbackMaterial");
		return _materials->Fallback();
	}


	bool RenderResourceBridge::InvalidateMaterialBinding(const Guid& guid)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::InvalidateMaterialBinding");
		return _materials->Invalidate(guid);
	}

	void RenderResourceBridge::CollectMaterialSamplerChanges(std::vector<Guid>& outInvalidated)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::CollectMaterialSamplerChanges");
		_materials->CollectSamplerSettingsChanges(outInvalidated);
	}

	uint32_t RenderResourceBridge::ResolveTerrainLayerTexture(const Guid& guid)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::ResolveTerrainLayerTexture");
		if (!ResourceId{ guid }.IsValid())
		{
			return rhi::InvalidBindlessIndex;
		}
		const TResourcePtr<ResTexture> texture{ _resources.TryGet<ResTexture>(ResourceId{ guid }, LoadPolicy::SelfOnly) };
		return texture ? ResolveTexture(*texture) : rhi::InvalidBindlessIndex;
	}

	void RenderResourceBridge::RefreshTerrainLayerTextures(const Guid& textureId)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::RefreshTerrainLayerTextures");
		for (auto it{ _terrainLayerTextures.begin() }; it != _terrainLayerTextures.end();)
		{
			if (_renderTerrains.Find(it->first) == nullptr)
			{
				it = _terrainLayerTextures.erase(it); // 退役した世代
				continue;
			}
			for (uint32_t layer{ 0 }; layer < it->second.size(); ++layer)
			{
				const TerrainLayerTextures& textures{ it->second[layer] };
				if (textures.albedo != textureId && textures.normal != textureId && textures.arm != textureId)
				{
					continue;
				}
				if (_renderTerrains.SetLayerTextures(it->first, layer, ResolveTerrainLayerTexture(textures.albedo),
					ResolveTerrainLayerTexture(textures.normal), ResolveTerrainLayerTexture(textures.arm)))
				{
					// 地表合成(ノードごとの合成 Albedo)は層テーブルを合成時に読む = 作り直す(このシーンのインスタンス)。
					if (const TerrainRenderResource* const terrain{ _renderTerrains.Find(it->first) })
					{
						_scene.GetTerrainFeature().MarkSurfacesDirty(*terrain);
					}
					ZEN_LOG(LogRenderResourceBridge, Info, u8"地形(世代 {Gen})の層 {Layer} のテクスチャを引き直しました",
						it->first.generation, layer);
				}
			}
			++it;
		}
	}

	void RenderResourceBridge::TakeMaterialsWaitingOnTexture(const Guid& texture, std::vector<Guid>& outMaterials)
	{
		_materials->TakeMaterialsWaitingOnTexture(texture, outMaterials);
	}

	uint32_t RenderResourceBridge::PendingTextureCount() const noexcept
	{
		return _textures->PendingTextureCount();
	}

	void RenderResourceBridge::SyncMaterialParameterCollections()
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::SyncMaterialParameterCollections");
		_collections->Sync();
	}

	void RenderResourceBridge::SyncDynamicMaterials(std::vector<Guid>& outChanged)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::SyncDynamicMaterials");
		// プロファイルの変化を先に写す(使えるようになったプロファイルを待つ個体は、下の焼き直しで枠番号が入る)。
		_materials->SyncSubsurfaceProfiles(outChanged);
		_materials->SyncDynamicMaterials(outChanged);
	}

	void RenderResourceBridge::MarkDynamicMaterialsUsingTexture(const Guid& texture)
	{
		_materials->MarkDynamicInstancesUsingTexture(texture);
	}

	void RenderResourceBridge::EvictUnloaded(const Guid& guid)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::EvictUnloaded");
		// 静的メッシュはここで退役させない: 外れた資産のインスタンスはフレーム末に消え、その通知で世代ごとに退役する
		// (QueueMeshRetire / QueueSkinnedMeshRetire。描画物の「外す」が描画側へ適用された後になる)。準備待ちの資産はピンがあるので、
		// そもそも外れない。
		_renderTextures.Invalidate(guid);
		_materials->Evict(guid);
	}

	void RenderResourceBridge::InvalidateTexture(const Guid& guid)
	{
		RenderSceneWriteGate::NoteRenderSideAccess(u8"RenderResourceBridge::InvalidateTexture");
		_renderTextures.Supersede(guid); // 新しい世代が表示できるまで旧世代で描く(再ロードで既定値に戻さない)
	}

}
