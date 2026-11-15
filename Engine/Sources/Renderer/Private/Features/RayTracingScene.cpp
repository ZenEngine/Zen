#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/MeshStreamer.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/RtSurfaceBakeCache.h>
#include <ZnMeshCook/MeshVertexPack.h> // kPackedMeshVertexHeaderBytes(量子化頂点バッファのヘッダ)
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRayTracingScene, Info, All);

		// RT シーンの据え置き(Docs/Design/RayTracing.md §1.2)。
		CVarInt GCVarRayTracingRetain{ u8"r.RayTracing.Retain", 1,
			u8"RT シーンの据え置き: 1=前のフレームから変化(インスタンスの追加・解除・移動・結線、BLAS の作り直し・回収、根ブロックの公開、"
			u8"詰め直し、面の焼きの結果)が無ければ収集も TLAS のビルドもせず前の TLAS とシェーディング表を使う(既定) "
			u8"0=需要のあるフレームは毎回作り直す(A/B と戻し用)" };

		/**
		* Masked で、マスクを RT で評価できる = 焼いた面がある(A.a = alphaTestPasses の 0/1)か、マスクとしきい値の所在が分かっている。
		* どちらも無い Masked は RT では不透明(cook が警告済み)。
		*/
		[[nodiscard]] bool IsAlphaTested(const MeshMaterialBinding& binding, const RtBakedSurface* baked) noexcept
		{
			return binding.masked && (baked != nullptr || (binding.rtOpacity.valid && binding.rtClipValue.valid));
		}

		/** 焼いた面をエントリへ(RtSurfaceBake.md §3.6)。UV は、グラフが UV1 だけを読むなら UV1、それ以外は UV0。 */
		void FillBakedSurface(RayTracingScene::ShadeEntry& entry, const MeshMaterialBinding& binding, const RtBakedSurface* baked) noexcept
		{
			if (baked == nullptr)
			{
				return;
			}
			entry.bakedBaseSrv = baked->baseSrv;
			entry.bakedEmissiveSrv = baked->emissiveSrv;
			entry.bakedRoughMetalSrv = baked->roughMetalSrv;
			entry.materialFlags |= RayTracingScene::kShadeFlagBaked;
			const bool uv1Only{ (binding.rtSurfaceContextReads & kRtSurfaceReadUv1) != 0
				&& (binding.rtSurfaceContextReads & kRtSurfaceReadUv0) == 0 };
			entry.materialFlags |= uv1Only ? RayTracingScene::kShadeFlagBakedUv1 : 0u;
			if (binding.masked)
			{
				entry.materialFlags |= RayTracingScene::kShadeFlagAlphaTested; // 所在が分からないマスクも焼いた A.a で抜ける
			}
		}

		/** マテリアルの所在をシェーディングテーブルのエントリへ詰める(Docs/Design/RayTracing.md §2.1)。 */
		void FillMaterialSources(RayTracingScene::ShadeEntry& entry, const MeshMaterialBinding& binding) noexcept
		{
			entry.materialParamOffset = binding.paramOffset;
			uint32_t flags{ binding.rtDefaultMaterialLayout ? RayTracingScene::kShadeFlagDefaultLayout : 0u };

			// ベースカラー。既定マテリアル(GpuMaterial)は baseColor(+0, float4 の rgb)× albedoTextureIndex(+24)。
			MaterialRtSourceBinding baseColor{ binding.rtBaseColor };
			if (binding.rtDefaultMaterialLayout && !baseColor.valid)
			{
				baseColor.valid = true;
				baseColor.textureRefOffset = 24;
				baseColor.factorOffset = 0;
				baseColor.factorComponentCount = 3;
			}
			if (baseColor.valid)
			{
				flags |= RayTracingScene::kShadeFlagBaseColorValid;
				flags |= baseColor.factorComponentCount == 3 ? RayTracingScene::kShadeFlagBaseColorFactorRgb : 0u;
				flags |= baseColor.uvSet == 1 ? RayTracingScene::kShadeFlagBaseColorUv1 : 0u;
				flags |= baseColor.vertexColor ? RayTracingScene::kShadeFlagBaseColorVertexColor : 0u;
				entry.baseColorTextureRef = baseColor.textureRefOffset;
				entry.baseColorFactorRef = baseColor.factorComponentCount != 0 ? baseColor.factorOffset : RayTracingScene::kNoRef;
				entry.baseColorConstant[0] = baseColor.constantScale[0];
				entry.baseColorConstant[1] = baseColor.constantScale[1];
				entry.baseColorConstant[2] = baseColor.constantScale[2];
			}

			// マスクとしきい値(両方の所在が分かっているときだけアルファテストする。焼いた面があれば FillBakedSurface が立てる)。
			if (binding.masked && binding.rtOpacity.valid && binding.rtClipValue.valid)
			{
				flags |= RayTracingScene::kShadeFlagAlphaTested;
				flags |= binding.rtOpacity.uvSet == 1 ? RayTracingScene::kShadeFlagOpacityUv1 : 0u;
				flags |= binding.rtOpacity.vertexColor ? RayTracingScene::kShadeFlagOpacityVertexColor : 0u;
				flags |= (static_cast<uint32_t>(binding.rtOpacity.textureChannel) & 3u) << RayTracingScene::kShadeOpacityChannelShift;
				entry.opacityTextureRef = binding.rtOpacity.textureRefOffset;
				entry.opacityFactorRef = binding.rtOpacity.factorComponentCount != 0 ? binding.rtOpacity.factorOffset : RayTracingScene::kNoRef;
				entry.opacityConstant = binding.rtOpacity.constantScale[0];
				entry.clipValueRef = binding.rtClipValue.factorOffset;
			}
			if (binding.translucent)
			{
				flags |= RayTracingScene::kShadeFlagTranslucent; // レイは素通り(候補として返し、確定しない)
			}
			if (binding.twoSided)
			{
				flags |= RayTracingScene::kShadeFlagTwoSided; // 裏面ヒットを「内側」にしない(ラスタの両面描画と同じ定義)
			}
			if (binding.rtSubsurface)
			{
				flags |= RayTracingScene::kShadeFlagSubsurface;
				flags |= static_cast<uint32_t>(binding.rtSubsurfaceProfileSlot) << RayTracingScene::kShadeSubsurfaceSlotShift;
			}
			entry.materialFlags = flags;
		}
	}

	RayTracingScene::RayTracingScene(rhi::Device& device, RenderMeshSystem& meshSystem)
		: _device{ device }
		, _meshSystem{ meshSystem }
		, _shadeTable{ std::make_unique<TGpuUploadArray<ShadeEntry>>(device) }
	{
	}

	bool RayTracingScene::RetainEnabled() noexcept
	{
		return GCVarRayTracingRetain.Get() != 0;
	}

	void RayTracingScene::SetSurfaceBakeTime(const float seconds) noexcept
	{
		if (_surfaceBake != nullptr)
		{
			_surfaceBake->SetTimeSeconds(seconds);
		}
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
		// スキンは供給元のスキンインスタンス(SkinningFeature)が更新可能な BLAS を持ち、毎フレーム refit する。
		// スキンインスタンスの分からない(供給元の無い)スキン済み頂点は載せない(凍ったポーズの嘘の影/GI を出さない)。
		if (instance.skinnedVertexSrv != 0 && instance.skinning == SkinningHandle{})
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

	void RayTracingScene::Update(RenderGraph& graph, const MeshFeature& meshes, SkinningFeature* const skinning)
	{
		_ready = false;
		_stats = Stats{};
		if (!_device.SupportsRayTracing())
		{
			return;
		}
		// tick を進める(このシーンの収集で参照する BLAS のマーク値)+ 参照が途絶えた BLAS の回収。
		uint64_t blasTick{ 0 };
		{
			ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::RtBlasSweep, "RayTracingScene::BlasSweep");
			blasTick = _meshSystem.BeginBlasUpdate();
		}
		// 前の Update から変化が無ければ前の TLAS と表をそのまま使う(据え置き。Docs/Design/RayTracing.md §1.2)。
		if (TryRetain(graph, meshes, blasTick))
		{
			return;
		}
		_retain.valid = false; // 作り直す(途中で抜けても前の状態を据え置きに使わない)
		const bool retainEnabled{ RetainEnabled() };
		RetainState next{};               // 作り直した結果を次のフレームの据え置きの判定へ渡す
		uint32_t skinnedInstances{ 0 };   // TLAS に載せようとしたスキン(毎フレーム refit = 据え置かない)
		bool blasCreationFailed{ false }; // BLAS を作れなかったメッシュ(毎フレーム作り直しを試す = 据え置かない)

		// ---- 収集: インスタンス→BLAS(キャッシュ)+ TLAS インスタンス + シェーディングテーブル。 ----
		std::vector<rhi::TlasInstance> instances{};
		std::vector<ShadeEntry> shadeEntries{};
		std::vector<BlasJob> blasJobs{};                 // このフレームに記録する BLAS のビルド/refit
		std::vector<rhi::BlasVertexSource> vertexSources{}; // blasJobs の頂点の差し替え(スキン済み頂点の cur)
		uint32_t alphaTestedInstances{ 0 };
		uint32_t unbakedSurfaces{ 0 }; // 焼く対象なのにまだ焼けていない面を指したエントリ(このフレームは解析の値)

		{
			ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::RtCollect, "RayTracingScene::Collect");
			for (const MeshInstance& instance : meshes.Instances())
			{
				const StaticMeshRenderResource* mesh{ instance.mesh };
				if (!IsTraceableInstance(instance))
				{
					continue;
				}

				rhi::AccelStructHandle blasHandle{};
				// 量子化頂点は BLAS が snorm 生値(p_q = s/32767 ∈ [-1,1])のままなので、復元
				// p = bias + s·step = bias + p_q·(32767·step) を **TLAS 変換へ合成**する
				// (worldFromQuant = model × translate(bias) × scale(32767·step)。ゼロコピーで BLAS 共有)。
				Matrix44f worldFromVertex{ instance.transform };
				uint32_t vertexSrv{ mesh->VertexSrv() };
				uint32_t vertexStride{ mesh->VertexStride() };
				if (instance.skinnedVertexSrv != 0)
				{
					// スキンメッシュ: BLAS は SkinningFeature が持つ(更新可能)。初回はビルド、以後は今フレームのスキン済み頂点(cur)で refit。
					// cur の量子化窓はフレームごとに変わるので、逆量子化も cur のもの(SkinningFeature が返す)を合成する。
					++skinnedInstances;
					if (skinning == nullptr)
					{
						continue;
					}
					const SkinningFeature::RayTracingBlas skinned{ skinning->AcquireRayTracingBlas(instance.skinning, *mesh) };
					if (!skinned.blas.IsValid())
					{
						continue;
					}
					const uint32_t sourceOffset{ static_cast<uint32_t>(vertexSources.size()) };
					for (const SubMesh& subMesh : mesh->SubMeshes())
					{
						vertexSources.push_back(rhi::BlasVertexSource{ .vertexBuffer = skinned.vertexBuffer,
							.vertexOffsetBytes = kPackedMeshVertexHeaderBytes + static_cast<uint64_t>(subMesh.baseVertex) * kPackedMeshVertexStride });
					}
					blasJobs.push_back(BlasJob{ .blas = skinned.blas, .sourceOffset = sourceOffset,
						.sourceCount = static_cast<uint32_t>(mesh->SubMeshes().size()), .update = !skinned.needsBuild });
					blasHandle = skinned.blas;
					worldFromVertex = instance.transform * skinned.dequantTransform;
					vertexSrv = _device.GetSrvIndex(skinned.vertexBuffer);
					vertexStride = kPackedMeshVertexStride;
				}
				else
				{
					// ページ化メッシュは根ブロックを公開したフレームより後にだけ BLAS を作る(MeshStreaming.md §6.2。代用形状の頂点は根ブロックにある)。
					if (mesh->IsPaged() && !_meshSystem.Streamer().IsRootPublished(mesh->StreamingHandle()))
					{
						next.pendingRoots.push_back(mesh); // 公開されたら据え置きをやめて載せる
						continue;
					}
					// BLAS を取得/生成する(リソースポインタ再利用は頂点バッファハンドルの世代と resource の通し番号で検出して作り直す。
					// ページ化メッシュの頂点バッファは全メッシュ共有のプールなのでハンドルでは見分けられない)。
					RenderMeshSystem::BlasEntry& blasEntry{ _meshSystem.AccessBlas(*mesh) };
					blasEntry.lastUsedTick = blasTick; // sweep のマーク(生成失敗エントリも参照中は保持=毎フレーム再生成を試みる)
					if (blasEntry.handle.IsValid()
						&& (!(blasEntry.vertexBuffer == mesh->VertexBuffer()) || blasEntry.resourceSerial != mesh->Serial()))
					{
						_meshSystem.ResetBlas(blasEntry);
					}
					if (!blasEntry.handle.IsValid())
					{
						const uint32_t indexSize{ mesh->GetIndexFormat() == rhi::IndexFormat::Uint16 ? 2u : 4u };
						const uint32_t meshVertexStride{ mesh->VertexStride() };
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
								+ static_cast<uint64_t>(subMesh.baseVertex) * meshVertexStride;
							// index 値は baseVertex 基準の相対。上限はバッファ全体(範囲はドライバが index で引く)。
							geometry.vertexCount = totalVertexCount - static_cast<uint32_t>(subMesh.baseVertex);
							geometry.vertexStrideBytes = meshVertexStride;
							geometry.indexBuffer = mesh->IndexBuffer();
							geometry.indexOffsetBytes = static_cast<uint64_t>(subMesh.firstIndex) * indexSize;
							geometry.indexCount = subMesh.indexCount;
							geometry.uint16Indices = (indexSize == 2);
							// 不透明かどうかはインスタンスのマテリアルで決まる(BLAS はメッシュ単位で共有)ので、ジオメトリは
							// 非不透明で作り、マスクを含まないインスタンスに TLAS の ForceOpaque を付けてハードウェアで確定させる。
							geometry.opaque = false;
							geometries.push_back(geometry);
						}
						rhi::BlasDesc blasDesc{};
						blasDesc.geometries = geometries.data();
						blasDesc.geometryCount = static_cast<uint32_t>(geometries.size());
						// 静的メッシュの BLAS は作り直さないので、ビルド後に必要量へ詰め直す(下の圧縮後サイズが分かったフレーム)。
						blasDesc.allowCompaction = true;
						blasDesc.debugName = u8"MeshBlas";
						blasEntry.handle = _device.CreateBlas(blasDesc);
						blasEntry.vertexBuffer = mesh->VertexBuffer();
						blasEntry.resourceSerial = mesh->Serial();
						blasEntry.built = false;
						if (!blasEntry.handle.IsValid())
						{
							blasCreationFailed = true;
							continue; // 生成失敗(サイズ 0 等)はこのメッシュをスキップ
						}
					}
					if (!blasEntry.built)
					{
						blasJobs.push_back(BlasJob{ .blas = blasEntry.handle });
						blasEntry.built = true; // このフレームのパスでビルドされる
						blasEntry.builtFrame = _device.FrameCount(); // このフレームが終われば scratch を返せる
					}
					else if (!blasEntry.compacted && !blasEntry.retiringSource.IsValid())
					{
						// コンパクション: GPU がビルドを終えると圧縮後サイズが分かる(それまでは 0)。分かったフレームで詰め直した
						// BLAS を作り、このフレームのパスでコピーして TLAS は新しい方を指す。元はこのフレームが終わってから破棄する。
						const rhi::AccelStructHandle compacted{ _device.CreateCompactedBlas(blasEntry.handle, u8"MeshBlasCompacted") };
						if (compacted.IsValid())
						{
							blasJobs.push_back(BlasJob{ .blas = compacted, .compactSource = blasEntry.handle });
							blasEntry.retiringSource = blasEntry.handle;
							blasEntry.retireFrame = _device.FrameCount();
							blasEntry.handle = compacted;
							blasEntry.compacted = true;
						}
					}
					blasHandle = blasEntry.handle;
					if (blasEntry.listedTick != blasTick)
					{
						// この TLAS が使う BLAS の一覧(固有メッシュごとに 1 件)。据え置くフレームはこれだけに印を付け、作り直し・回収を見張る。
						blasEntry.listedTick = blasTick;
						next.usedBlas.push_back(RetainState::UsedBlas{ .mesh = mesh, .handle = blasEntry.handle });
						if (!blasEntry.compacted)
						{
							next.uncompacted.push_back(blasEntry.handle); // 圧縮後サイズが分かったら作り直して詰める
						}
					}
					if (mesh->PositionStep() > 0.0f)
					{
						worldFromVertex = instance.transform * mesh->PositionDequantTransform();
					}
				}

				// TLAS インスタンス。InstanceID = シェーディングテーブルの先頭エントリ index。
				// マスク(アルファテスト)のサブメッシュを含むインスタンスだけ候補をシェーダへ返す(ZnShaders.Scene.RayTracing)。
				// 焼いた面の要求もここで行う(焼けていれば所在の分からないマスクも抜ける = ForceOpaque を付けない)。
				const auto bakedOf = [this](const MeshMaterialBinding& binding) -> const RtBakedSurface*
				{
					return _surfaceBake != nullptr ? _surfaceBake->Request(binding) : nullptr;
				};
				bool hasAlphaTestedSubMesh{ false };
				for (const SubMesh& subMesh : mesh->SubMeshes())
				{
					if (subMesh.materialSlot < instance.slotMaterials.size())
					{
						const MeshMaterialBinding& binding{ instance.slotMaterials[subMesh.materialSlot] };
						// 半透明も候補としてシェーダへ返す(素通りさせる)= ForceOpaque を付けない。
						hasAlphaTestedSubMesh = hasAlphaTestedSubMesh || binding.translucent || IsAlphaTested(binding, bakedOf(binding));
					}
				}
				alphaTestedInstances += hasAlphaTestedSubMesh ? 1u : 0u;
				rhi::TlasInstance tlasInstance{};
				tlasInstance.flags = hasAlphaTestedSubMesh ? rhi::TlasInstanceFlags::None : rhi::TlasInstanceFlags::ForceOpaque;
				tlasInstance.instanceId = static_cast<uint32_t>(shadeEntries.size());
				tlasInstance.blas = blasHandle;
				// Matrix44f は列優先ストレージ(m[c*4+r])・列ベクトル規約。TLAS は数学行列の上 3 行を
				// 行優先 float[12] で要求するため転置して詰める。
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
				// スキンメッシュの頂点は今フレームのスキン済み頂点(ヘッダの量子化窓 = TLAS へ合成したものと同じ)。
				const uint32_t indexSize{ mesh->GetIndexFormat() == rhi::IndexFormat::Uint16 ? 2u : 4u };
				for (const SubMesh& subMesh : mesh->SubMeshes())
				{
					ShadeEntry entry{};
					entry.vertexBufferSrv = vertexSrv;
					entry.vertexOffsetBytes = static_cast<uint32_t>(subMesh.baseVertex) * vertexStride;
					entry.indexBufferSrv = _device.GetSrvIndex(mesh->IndexBuffer());
					entry.indexOffsetBytes = subMesh.firstIndex * indexSize;
					entry.indexIs16bit = (indexSize == 2) ? 1u : 0u;
					if (subMesh.materialSlot < instance.slotMaterials.size())
					{
						const MeshMaterialBinding& binding{ instance.slotMaterials[subMesh.materialSlot] };
						FillMaterialSources(entry, binding);
						bool unbaked{ false };
						const RtBakedSurface* const baked{ _surfaceBake != nullptr ? _surfaceBake->Request(binding, &unbaked) : nullptr };
						FillBakedSurface(entry, binding, baked); // 返したポインタは次の Request までなので、すぐ写す
						unbakedSurfaces += unbaked ? 1u : 0u;
					}
					shadeEntries.push_back(entry);
				}
			}
		}

		// 要求したマテリアルのうち焼き(直し)の要るものを積む(RT のパスより前 = この graph の後段で読める)。
		// 焼いたことのある面は表が同じテクスチャを指すので、このフレームに焼き直せばこのフレームの RT から新しい値になる。
		// 上限で次へ回したもの・書き換えがまだ GPU へ写っていないものは古い焼きのまま(staleSurfaces)。
		uint32_t staleSurfaces{ 0 };
		if (_surfaceBake != nullptr)
		{
			if (retainEnabled)
			{
				_surfaceBake->CaptureRequests(next.bakeRequests); // 表が指した焼きの結果(据え置くフレームが同じ要求を繰り返して比べる)
			}
			ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::RtSurfaceBake, "RtSurfaceBakeCache::Record");
			_surfaceBake->Record(graph);
			staleSurfaces = _surfaceBake->LastStats().staleLastFrame;
		}
		AdvanceSurfaceWait(unbakedSurfaces, staleSurfaces);

		// 参照が途絶えた BLAS の回収は冒頭の BeginBlasUpdate(所有者=RenderMeshSystem)が行う。
		// hot-reload の旧実体は Invalidate が即時破棄し、全インスタンス release は tick 猶予後に回収される。

		_stats = Stats{ .instanceCount = static_cast<uint32_t>(instances.size()), .alphaTestedInstanceCount = alphaTestedInstances,
			.shadeEntryCount = static_cast<uint32_t>(shadeEntries.size()),
			.blasBuildCount = static_cast<uint32_t>(std::count_if(blasJobs.begin(), blasJobs.end(),
				[](const BlasJob& job) { return !job.update && !job.compactSource.IsValid(); })),
			.blasUpdateCount = static_cast<uint32_t>(std::count_if(blasJobs.begin(), blasJobs.end(), [](const BlasJob& job) { return job.update; })),
			.blasCompactCount = static_cast<uint32_t>(std::count_if(blasJobs.begin(), blasJobs.end(),
				[](const BlasJob& job) { return job.compactSource.IsValid(); })),
			.unbakedSurfaceCount = unbakedSurfaces,
			.staleSurfaceCount = staleSurfaces };
		if (instances.empty())
		{
			return;
		}

		// ---- TLAS(容量不足なら作り直し)。 ----
		RenderPhaseScope tablePhase{ RenderPhaseZone::RtTable }; // stats.RenderPhases: TLAS の確保〜フレーム配列への写し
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

		// ---- シェーディングテーブル。 ----
		if (retainEnabled)
		{
			// Upload の常駐バッファ(据え置くフレームは書き直さずに Touch で使い続ける。書くのは GPU が読み終えたスロットだけ)。
			_shadeTable->Upload(shadeEntries.data(), static_cast<uint32_t>(shadeEntries.size()));
			_shadeTableSrv = _shadeTable->Srv();
			_shadeTableOffsetBytes = 0;
		}
		else
		{
			// フレームトランジェント(毎フレーム書き直す従来の形)。
			const uint64_t tableBytes{ shadeEntries.size() * sizeof(ShadeEntry) };
			const rhi::TransientAllocation tableAllocation{ _device.AllocateTransient(tableBytes, 16) };
			std::memcpy(tableAllocation.cpuAddress, shadeEntries.data(), tableBytes);
			_shadeTableSrv = tableAllocation.srvIndex;
			_shadeTableOffsetBytes = tableAllocation.offsetInBytes;
		}

		// ---- ビルドパス(グラフリソース非依存の SideEffect パス)。 ----
		// execute ラムダのキャプチャは trivially destructible 必須のため、
		// vector はグラフのフレームメモリへコピーして Span で掴む(DrawPacket 複製と同じ規約)。
		const Span<rhi::TlasInstance> frameInstances{ graph.AllocateFrameArray<rhi::TlasInstance>(instances.size()) };
		std::memcpy(frameInstances.data(), instances.data(), instances.size() * sizeof(rhi::TlasInstance));
		const Span<BlasJob> frameBlasJobs{ graph.AllocateFrameArray<BlasJob>(blasJobs.size()) };
		if (!blasJobs.empty())
		{
			std::memcpy(frameBlasJobs.data(), blasJobs.data(), blasJobs.size() * sizeof(BlasJob));
		}
		const Span<rhi::BlasVertexSource> frameVertexSources{ graph.AllocateFrameArray<rhi::BlasVertexSource>(vertexSources.size()) };
		if (!vertexSources.empty())
		{
			std::memcpy(frameVertexSources.data(), vertexSources.data(), vertexSources.size() * sizeof(rhi::BlasVertexSource));
		}
		tablePhase.Stop();

		ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::RtPass, "RayTracingScene::AddBuildPass");
		struct RayTracingBuildPassData final
		{
		};
		(void)graph.AddComputePass<RayTracingBuildPassData>(
			u8"RayTracingSceneBuild",
			[&](ComputePassBuilder& builder, RayTracingBuildPassData&)
			{
				builder.SideEffect(); // AS はグラフ外リソース(参照が無くてもカリングさせない)
			},
			[blasJobs = Span<const BlasJob>{ frameBlasJobs.data(), frameBlasJobs.size() },
				vertexSources = Span<const rhi::BlasVertexSource>{ frameVertexSources.data(), frameVertexSources.size() },
				instances = Span<const rhi::TlasInstance>{ frameInstances.data(), frameInstances.size() }, tlas = _tlas](
				const RenderGraphRegistry&, const RayTracingBuildPassData&, rhi::CommandContext& commandContext)
			{
				// 頂点/インデックスのアップロード(同キューの先行コピー)とスキニング(先行するコンピュートの UAV 書き込み)を
				// 可視化してからビルドする。
				commandContext.Barrier(rhi::PipelineAccess::CopyDst | rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::AccelStructBuild);
				bool anyBuild{ false };
				bool anyCompact{ false };
				for (const BlasJob& job : blasJobs)
				{
					const Span<const rhi::BlasVertexSource> sources{ vertexSources.data() + job.sourceOffset, job.sourceCount };
					if (job.compactSource.IsValid())
					{
						anyCompact = true;
					}
					else if (job.update)
					{
						commandContext.UpdateBlas(job.blas, sources);
						anyBuild = true;
					}
					else
					{
						commandContext.BuildBlas(job.blas, sources);
						anyBuild = true;
					}
				}
				if (anyBuild)
				{
					commandContext.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructBuild);
				}
				// コンパクション(元は前フレーム以前にビルドを終えている)。コピー先 → TLAS の参照も同期する。
				if (anyCompact)
				{
					for (const BlasJob& job : blasJobs)
					{
						if (job.compactSource.IsValid())
						{
							commandContext.CopyBlasCompacted(job.blas, job.compactSource);
						}
					}
					commandContext.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructBuild);
				}
				{
					// 記録時の記述子への変換(インスタンス全件。記録を並列にしたときはワーカー上)。
					ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::RtBuildTlasRecord, "RayTracingScene::BuildTlasRecord");
					commandContext.BuildTlas(tlas, instances);
				}
				commandContext.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructRead);
			});

		// 構成が変わったフレームだけ統計を出す(TLAS 再ビルド自体は毎フレームなのでログしない)。
		if (instanceCount != _loggedInstanceCount || _meshSystem.BlasCount() != _loggedBlasCount)
		{
			_loggedInstanceCount = instanceCount;
			_loggedBlasCount = static_cast<uint32_t>(_meshSystem.BlasCount());
			ZEN_LOG(LogRayTracingScene, Info,
				u8"[RT] TLAS instances={Instances} BLAS={Blas} shadeEntries={Entries}(このフレームの BLAS ビルド={Builds} / refit={Updates} / 詰め直し={Compacts})",
				instanceCount, _loggedBlasCount, static_cast<uint32_t>(shadeEntries.size()), _stats.blasBuildCount, _stats.blasUpdateCount,
				_stats.blasCompactCount);
		}

		_ready = true;

		// 次のフレームの据え置きの判定の入力。スキン(毎フレーム refit)と BLAS を作れないメッシュがあれば据え置かない。
		if (retainEnabled && skinnedInstances == 0 && !blasCreationFailed)
		{
			std::sort(next.pendingRoots.begin(), next.pendingRoots.end());
			next.pendingRoots.erase(std::unique(next.pendingRoots.begin(), next.pendingRoots.end()), next.pendingRoots.end());
			next.valid = true;
			next.meshes = &meshes;
			next.surfaceBake = _surfaceBake;
			next.meshSerial = meshes.RayTracingChangeSerial();
			next.invalidateSerial = _meshSystem.InvalidateSerial();
			next.unbakedSurfaces = unbakedSurfaces;
			next.stats = _stats;
			_retain = std::move(next);
		}
	}

	bool RayTracingScene::TryRetain(RenderGraph& graph, const MeshFeature& meshes, const uint64_t blasTick)
	{
		if (!_retain.valid || !RetainEnabled())
		{
			return false;
		}
		{
			ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::RtRetainCheck, "RayTracingScene::RetainCheck");
			// インスタンスの追加・解除・移動・結線、hot reload の Invalidate(一覧のメッシュのポインタはこれが変わらない間だけ辿れる)。
			if (_retain.meshes != &meshes || _retain.surfaceBake != _surfaceBake
				|| _retain.meshSerial != meshes.RayTracingChangeSerial() || _retain.invalidateSerial != _meshSystem.InvalidateSerial())
			{
				return false;
			}
			// 根ブロックの公開待ちで載せなかったページ化メッシュが公開された。
			const MeshStreamer& streamer{ _meshSystem.Streamer() };
			for (const StaticMeshRenderResource* const mesh : _retain.pendingRoots)
			{
				if (streamer.IsRootPublished(mesh->StreamingHandle()))
				{
					return false;
				}
			}
			// TLAS が指す BLAS がまだ同じ実体か(回収・作り直し・詰め直しされていない)。同じなら回収の印を付ける(据え置いている間も
			// 使用中の BLAS を回収させない)。
			for (const RetainState::UsedBlas& used : _retain.usedBlas)
			{
				if (!_meshSystem.TouchBlas(*used.mesh, used.handle, blasTick))
				{
					return false;
				}
			}
			// 圧縮後サイズが分かった BLAS がある = 作り直して詰める(詰め直しは収集の中で行う)。
			for (const rhi::AccelStructHandle handle : _retain.uncompacted)
			{
				if (_device.GetBlasCompactedSize(handle) != 0)
				{
					return false;
				}
			}
			// 面の焼きの結果(焼き上がり・焼き先の作り直し・r.RtSurfaceBake の切り替え)。同じ要求を出し直して比べる。
			if (_surfaceBake != nullptr && !_surfaceBake->ReplayRequests(_retain.bakeRequests))
			{
				return false;
			}
		}

		// ---- 据え置く: 収集も TLAS のビルドもしない。焼き(直し)のパスと待ちの数えだけ進める。 ----
		uint32_t staleSurfaces{ 0 };
		if (_surfaceBake != nullptr)
		{
			ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::RtSurfaceBake, "RtSurfaceBakeCache::Record");
			_surfaceBake->Record(graph);
			staleSurfaces = _surfaceBake->LastStats().staleLastFrame;
		}
		AdvanceSurfaceWait(_retain.unbakedSurfaces, staleSurfaces);
		_stats = _retain.stats;
		_stats.blasBuildCount = 0;
		_stats.blasUpdateCount = 0;
		_stats.blasCompactCount = 0;
		_stats.staleSurfaceCount = staleSurfaces;
		_stats.retained = true;
		_shadeTable->Touch(); // このフレームも同じスロットを GPU に読ませる
		_shadeTableSrv = _shadeTable->Srv();
		_shadeTableOffsetBytes = 0;
		_ready = true;
		return true;
	}

	void RayTracingScene::AdvanceSurfaceWait(const uint32_t unbakedSurfaces, const uint32_t staleSurfaces)
	{
		// 焼きの追いつき待ちの長さ(SurfacesPending / SurfaceBakeSettled の上限)。
		if (unbakedSurfaces > 0 || staleSurfaces > 0)
		{
			++_surfaceBakeWaitFrames;
		}
		else
		{
			_surfaceBakeWaitFrames = 0;
			_surfaceBakeWaitWarned = false;
		}
		// 面が焼けて表が変わった(待ちの数が減った)= 積み重ねた結果を捨てる合図(待ちの上限の後に焼き上がった場合も)。
		const uint32_t pendingSurfaces{ unbakedSurfaces + staleSurfaces };
		if (pendingSurfaces < _lastPendingSurfaces)
		{
			++_surfaceSettleSerial;
		}
		_lastPendingSurfaces = pendingSurfaces;
	}

	void RayTracingScene::SkipFrame()
	{
		_ready = false;
		_stats = Stats{};
		_retain.valid = false; // 閉じている間は BLAS に印を付けない・焼きを要求しない = 開けたフレームは作り直す
		_surfaceBakeWaitFrames = 0;
		_surfaceBakeWaitWarned = false;
		_lastPendingSurfaces = 0; // 閉じている間は読み手がいない(開けたフレームの待ちは増加 = 合図にしない)
		if (!_device.SupportsRayTracing())
		{
			return;
		}
		// 回収だけは Update と同じ数え方で進める(tick を 1 進める = 他のシーンの BLAS の猶予を変えない。scratch の返却と
		// 詰め直し前の BLAS の破棄も保留しない)。このシーンは何も印を付けないので、ここだけが使っていた BLAS は猶予の後に消える。
		{
			ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::RtBlasSweep, "RayTracingScene::BlasSweep");
			(void)_meshSystem.BeginBlasUpdate();
		}
		if (_surfaceBake != nullptr)
		{
			_surfaceBake->AdvanceWithoutRequests(); // 長く要求されない焼きの解放(要求 0 件の Record と同じ)
		}
	}

	void RayTracingScene::RecordDemand(const Demand& demand, const bool quietLog)
	{
		const bool changed{ !_demandRecorded || !(demand == _lastDemand) };
		_lastDemand = demand;
		_demandRecorded = true;
		if (!changed)
		{
			return;
		}
		if (!demand.Any())
		{
			if (quietLog)
			{
				ZEN_LOG(LogRayTracingScene, Debug,
					u8"[RT] 消費者ゲート: 閉(読み手なし)。TLAS・シェーディング表・面の焼きを作らない");
			}
			else
			{
				ZEN_LOG(LogRayTracingScene, Info,
					u8"[RT] 消費者ゲート: 閉(読み手なし)。TLAS・シェーディング表・面の焼きを作らない(このシーンだけが使う BLAS は {Ticks} フレーム後に回収)",
					RenderMeshSystem::kBlasRetireTicks);
			}
			return;
		}
		std::u8string reasons{};
		const auto add = [&reasons](const bool on, const char8_t* text)
		{
			if (on)
			{
				if (!reasons.empty())
				{
					reasons += u8" / ";
				}
				reasons += text;
			}
		};
		add(demand.gateDisabled, u8"ゲート無効(r.RayTracing.ConsumerGate 0)");
		add(demand.reflections, u8"RT 反射(r.Reflections.Mode 3)");
		add(demand.pathTracer, u8"パストレーサ(viewport.pathtracer)");
		add(demand.giVolume, u8"GI プローブ(ベイク / 動的更新)");
		add(demand.viewLatch, u8"DebugView の RT 表示(前のフレーム)");
		if (quietLog)
		{
			ZEN_LOG(LogRayTracingScene, Debug, u8"[RT] 消費者ゲート: 開(需要: {Reasons})", reasons.c_str());
		}
		else
		{
			ZEN_LOG(LogRayTracingScene, Info, u8"[RT] 消費者ゲート: 開(需要: {Reasons})", reasons.c_str());
		}
	}

	bool RayTracingScene::SurfacesPending() const noexcept
	{
		return (_stats.unbakedSurfaceCount > 0 || _stats.staleSurfaceCount > 0) && _surfaceBakeWaitFrames <= kMaxSurfaceBakeWaitFrames;
	}

	bool RayTracingScene::SurfaceBakeSettled()
	{
		if (_stats.unbakedSurfaceCount == 0 && _stats.staleSurfaceCount == 0)
		{
			return true;
		}
		if (_surfaceBakeWaitFrames <= kMaxSurfaceBakeWaitFrames)
		{
			return false;
		}
		// 待ちの上限を超えた = 焼けない・焼き直しが追いつかないマテリアルがある(静的ベイクはこれを待たずに進める)。1 回だけ知らせる。
		if (!_surfaceBakeWaitWarned)
		{
			_surfaceBakeWaitWarned = true;
			ZEN_LOG(LogRayTracingScene, Warning,
				u8"[RT] 面の焼きが {Frames} フレーム追いつきません(未焼きのエントリ {Count} 件・焼き直し待ちのマテリアル {Stale} 件)。"
				u8"静的 GI ベイクは焼けていない面を解析の値・古い焼きのまま進めます",
				_surfaceBakeWaitFrames, _stats.unbakedSurfaceCount, _stats.staleSurfaceCount);
		}
		return true;
	}
}
