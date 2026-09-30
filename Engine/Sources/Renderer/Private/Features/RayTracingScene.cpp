#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/MeshStreamer.h>
#include <ZnMeshCook/MeshVertexPack.h> // kPackedMeshVertexHeaderBytes(量子化頂点バッファのヘッダ)
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <cstring>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRayTracingScene, Info, All);
	}

	RayTracingScene::RayTracingScene(rhi::Device& device, RenderMeshSystem& meshSystem)
		: _device{ device }
		, _meshSystem{ meshSystem }
	{
	}

	RayTracingScene::~RayTracingScene()
	{
		// BLAS は RenderMeshSystem が所有(全シーン共有=シーン破棄では消さない)。TLAS のみ per-scene。
		if (_tlas.IsValid()) { _device.DestroyAccelStruct(_tlas); }
	}

	size_t RayTracingScene::BlasCount() const noexcept
	{
		return _meshSystem.BlasCount();
	}

	bool RayTracingScene::IsTraceableInstance(const MeshInstance& instance) noexcept
	{
		const StaticMeshRenderResource* const mesh{ instance.mesh };
		if (mesh == nullptr || !mesh->IsValid() || mesh->SubMeshes().empty())
		{
			return false;
		}
		// スキンは v1 では TLAS から除外(BLAS は build-once 設計でバインドポーズのまま凍る=
		// 嘘の影/GI を出すより出さない)。v2 = per-instance BLAS + ALLOW_UPDATE refit:
		// スキン済み VB も同じ SNORM パックなので、ソース VB を skinnedVb[cur] に差し替えて
		// UpdateAccelStruct するだけ(キーを mesh* → 合成キー(mesh*+SkinningHandle)へ拡張)。
		if (instance.skinnedVertexSrv != 0)
		{
			return false;
		}
		// 頂点差し替え(地形ノード/海のクリップマップ)は共有トポロジのダミー VB に BLAS が集約されて
		// 誤描画になるため除外。TODO(RT): per-node BLAS(vertexBufferOverrideSrv キー・固定 LOD・
		// フレーム分散ビルド)。
		if (instance.vertexBufferOverrideSrv != 0)
		{
			return false;
		}
		return true;
	}

	void RayTracingScene::Update(RenderGraph& graph, const MeshFeature& meshes)
	{
		_ready = false;
		if (!_device.SupportsRayTracing())
		{
			return;
		}
		// tick を進める(このシーンの収集で参照する BLAS のマーク値)+ 参照が途絶えた BLAS の回収。
		const uint64_t blasTick{ _meshSystem.BeginBlasUpdate() };

		// ---- 収集: インスタンス→BLAS(キャッシュ)+ TLAS インスタンス + シェーディングテーブル。 ----
		std::vector<rhi::TlasInstance> instances{};
		std::vector<ShadeEntry> shadeEntries{};
		std::vector<rhi::AccelStructHandle> pendingBlasBuilds{};

		for (const MeshInstance& instance : meshes.Instances())
		{
			const StaticMeshRenderResource* mesh{ instance.mesh };
			if (!IsTraceableInstance(instance))
			{
				continue;
			}

			// ページ化メッシュは根ブロックを公開したフレームより後にだけ BLAS を作る(MeshStreaming.md §6.2。代用形状の頂点は根ブロックにある)。
			if (mesh->IsPaged() && !_meshSystem.Streamer().IsRootPublished(mesh->StreamingHandle()))
			{
				continue;
			}
			// BLAS を取得/生成する(リソースポインタ再利用は頂点バッファハンドルの世代と resource の通し番号で検出して作り直す。
			// ページ化メッシュの頂点バッファは全メッシュ共有のプールなのでハンドルでは見分けられない)。
			RenderMeshSystem::BlasEntry& blasEntry{ _meshSystem.AccessBlas(*mesh) };
			blasEntry.lastUsedTick = blasTick; // sweep のマーク(生成失敗エントリも参照中は保持=毎フレーム再生成を試みる)
			if (blasEntry.handle.IsValid()
				&& (!(blasEntry.vertexBuffer == mesh->VertexBuffer()) || blasEntry.resourceSerial != mesh->Serial()))
			{
				_device.DestroyAccelStruct(blasEntry.handle);
				blasEntry = RenderMeshSystem::BlasEntry{};
				blasEntry.lastUsedTick = blasTick;
			}
			if (!blasEntry.handle.IsValid())
			{
				const uint32_t indexSize{ mesh->GetIndexFormat() == rhi::IndexFormat::Uint16 ? 2u : 4u };
				const uint32_t vertexStride{ mesh->VertexStride() };
				// 量子化頂点(step>0)はバッファ先頭 32B がヘッダ(bias/step)。BLAS は頂点配列本体を
				// R16G16B16A16_SNORM で直読みし、復元は TLAS インスタンス変換に合成する(下)。
				const bool quantized{ mesh->PositionStep() > 0.0f };
				// 頂点配列の先頭 = バッファ内の頂点ヘッダの位置(ページ化メッシュ = プール内の根ブロック)+ ヘッダ。
				const uint64_t vertexArrayOffset{ mesh->VertexBufferOffsetBytes() + (quantized ? kPackedMeshVertexHeaderBytes : 0u) };
				const uint32_t totalVertexCount{ mesh->BlasVertexCount() };

				std::vector<rhi::BlasTriangleGeometry> geometries{};
				geometries.reserve(mesh->SubMeshes().size());
				for (const SubMesh& subMesh : mesh->SubMeshes())
				{
					rhi::BlasTriangleGeometry geometry{};
					geometry.vertexBuffer = mesh->VertexBuffer();
					geometry.snorm16Positions = quantized;
					geometry.vertexOffsetBytes = vertexArrayOffset
						+ static_cast<uint64_t>(subMesh.baseVertex) * vertexStride;
					// index 値は baseVertex 基準の相対。上限はバッファ全体(範囲はドライバが index で引く)。
					geometry.vertexCount = totalVertexCount - static_cast<uint32_t>(subMesh.baseVertex);
					geometry.vertexStrideBytes = vertexStride;
					geometry.indexBuffer = mesh->IndexBuffer();
					geometry.indexOffsetBytes = static_cast<uint64_t>(subMesh.firstIndex) * indexSize;
					geometry.indexCount = subMesh.indexCount;
					geometry.uint16Indices = (indexSize == 2);
					geometry.opaque = true;
					geometries.push_back(geometry);
				}
				rhi::BlasDesc blasDesc{};
				blasDesc.geometries = geometries.data();
				blasDesc.geometryCount = static_cast<uint32_t>(geometries.size());
				blasDesc.debugName = u8"MeshBlas";
				blasEntry.handle = _device.CreateBlas(blasDesc);
				blasEntry.vertexBuffer = mesh->VertexBuffer();
				blasEntry.resourceSerial = mesh->Serial();
				blasEntry.built = false;
				if (!blasEntry.handle.IsValid())
				{
					continue; // 生成失敗(サイズ 0 等)はこのメッシュをスキップ
				}
			}
			if (!blasEntry.built)
			{
				pendingBlasBuilds.push_back(blasEntry.handle);
				blasEntry.built = true; // このフレームのパスでビルドされる
				blasEntry.builtFrame = _device.FrameCount(); // このフレームが終われば scratch を返せる
			}

			// TLAS インスタンス。InstanceID = シェーディングテーブルの先頭エントリ index。
			rhi::TlasInstance tlasInstance{};
			tlasInstance.instanceId = static_cast<uint32_t>(shadeEntries.size());
			tlasInstance.blas = blasEntry.handle;
			// Matrix44f は列優先ストレージ(m[c*4+r])・列ベクトル規約。TLAS は数学行列の上 3 行を
			// 行優先 float[12] で要求するため転置して詰める。
			// 量子化頂点は BLAS が snorm 生値(p_q = s/32767 ∈ [-1,1])のままなので、復元
			// p = bias + s·step = bias + p_q·(32767·step) を **TLAS 変換へ合成**する
			// (worldFromQuant = model × translate(bias) × scale(32767·step)。ゼロコピーで BLAS 共有)。
			Matrix44f worldFromVertex{ instance.transform };
			if (mesh->PositionStep() > 0.0f)
			{
				worldFromVertex = instance.transform * mesh->PositionDequantTransform();
			}
			float m[16];
			std::memcpy(m, &worldFromVertex, sizeof(m));
			for (uint32_t row{ 0 }; row < 3; ++row)
			{
				for (uint32_t col{ 0 }; col < 4; ++col)
				{
					tlasInstance.transform[row * 4 + col] = m[col * 4 + row];
				}
			}
			instances.push_back(tlasInstance);

			// サブメッシュごとのシェーディングエントリ(GeometryIndex 順 = SubMeshes 順)。
			const uint32_t indexSize{ mesh->GetIndexFormat() == rhi::IndexFormat::Uint16 ? 2u : 4u };
			for (const SubMesh& subMesh : mesh->SubMeshes())
			{
				ShadeEntry entry{};
				entry.vertexBufferSrv = mesh->VertexSrv();
				entry.vertexOffsetBytes = static_cast<uint32_t>(subMesh.baseVertex) * mesh->VertexStride();
				entry.indexBufferSrv = _device.GetSrvIndex(mesh->IndexBuffer());
				entry.indexOffsetBytes = subMesh.firstIndex * indexSize;
				entry.indexIs16bit = (indexSize == 2) ? 1u : 0u;
				if (subMesh.materialSlot < instance.slotMaterials.size())
				{
					const MeshMaterialBinding& binding{ instance.slotMaterials[subMesh.materialSlot] };
					entry.albedoTextureSrv = binding.rtAlbedoTextureSrv;
					entry.materialParamOffset = binding.paramOffset;
					entry.materialFlags = binding.rtDefaultMaterialLayout ? 1u : 0u;
				}
				else
				{
					entry.albedoTextureSrv = 0xFFFFFFFFu;
				}
				shadeEntries.push_back(entry);
			}
		}

		// 参照が途絶えた BLAS の回収は冒頭の BeginBlasUpdate(所有者=RenderMeshSystem)が行う。
		// hot-reload の旧実体は Invalidate が即時破棄し、全インスタンス release は tick 猶予後に回収される。

		if (instances.empty())
		{
			return;
		}

		// ---- TLAS(容量不足なら作り直し)。 ----
		const uint32_t instanceCount{ static_cast<uint32_t>(instances.size()) };
		if (!_tlas.IsValid() || instanceCount > _tlasCapacity)
		{
			if (_tlas.IsValid()) { _device.DestroyAccelStruct(_tlas); }
			_tlasCapacity = instanceCount + instanceCount / 2 + 16; // 1.5 倍+余裕で作り直し頻度を下げる
			rhi::TlasDesc tlasDesc{};
			tlasDesc.maxInstances = _tlasCapacity;
			tlasDesc.debugName = u8"SceneTlas";
			_tlas = _device.CreateTlas(tlasDesc);
			if (!_tlas.IsValid())
			{
				return;
			}
		}
		_tlasSrv = _device.GetSrvIndex(_tlas);

		// ---- シェーディングテーブル(フレームトランジェント)。 ----
		const uint64_t tableBytes{ shadeEntries.size() * sizeof(ShadeEntry) };
		const rhi::TransientAllocation tableAllocation{ _device.AllocateTransient(tableBytes, 16) };
		std::memcpy(tableAllocation.cpuAddress, shadeEntries.data(), tableBytes);
		_shadeTableSrv = tableAllocation.srvIndex;
		_shadeTableOffsetBytes = tableAllocation.offsetInBytes;

		// ---- ビルドパス(グラフリソース非依存の SideEffect パス)。 ----
		// execute ラムダのキャプチャは trivially destructible 必須のため、
		// vector はグラフのフレームメモリへコピーして Span で掴む(DrawPacket 複製と同じ規約)。
		const Span<rhi::TlasInstance> frameInstances{ graph.AllocateFrameArray<rhi::TlasInstance>(instances.size()) };
		std::memcpy(frameInstances.data(), instances.data(), instances.size() * sizeof(rhi::TlasInstance));
		const Span<rhi::AccelStructHandle> frameBlasBuilds{
			graph.AllocateFrameArray<rhi::AccelStructHandle>(pendingBlasBuilds.size()) };
		if (!pendingBlasBuilds.empty())
		{
			std::memcpy(frameBlasBuilds.data(), pendingBlasBuilds.data(),
				pendingBlasBuilds.size() * sizeof(rhi::AccelStructHandle));
		}

		struct RayTracingBuildPassData final
		{
		};
		(void)graph.AddComputePass<RayTracingBuildPassData>(
			u8"RayTracingSceneBuild",
			[&](ComputePassBuilder& builder, RayTracingBuildPassData&)
			{
				builder.SideEffect(); // AS はグラフ外リソース(参照が無くてもカリングさせない)
			},
			[pendingBlasBuilds = Span<const rhi::AccelStructHandle>{ frameBlasBuilds.data(), frameBlasBuilds.size() },
				instances = Span<const rhi::TlasInstance>{ frameInstances.data(), frameInstances.size() }, tlas = _tlas](
				const RenderGraphRegistry&, const RayTracingBuildPassData&, rhi::CommandContext& commandContext)
			{
				// 頂点/インデックスのアップロード(同キューの先行コピー)を可視化してからビルドする。
				commandContext.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::AccelStructBuild);
				for (const rhi::AccelStructHandle blas : pendingBlasBuilds)
				{
					commandContext.BuildBlas(blas);
				}
				if (!pendingBlasBuilds.empty())
				{
					commandContext.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructBuild);
				}
				commandContext.BuildTlas(tlas, instances);
				commandContext.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructRead);
			});

		// 構成が変わったフレームだけ統計を出す(TLAS 再ビルド自体は毎フレームなのでログしない)。
		if (instanceCount != _loggedInstanceCount || _meshSystem.BlasCount() != _loggedBlasCount)
		{
			_loggedInstanceCount = instanceCount;
			_loggedBlasCount = static_cast<uint32_t>(_meshSystem.BlasCount());
			ZEN_LOG(LogRayTracingScene, Info,
				u8"[RT] TLAS instances={Instances} BLAS={Blas} shadeEntries={Entries}(このフレームの新規 BLAS ビルド={Pending})",
				instanceCount, _loggedBlasCount, static_cast<uint32_t>(shadeEntries.size()),
				static_cast<uint32_t>(frameBlasBuilds.size()));
		}

		_ready = true;
	}
}
