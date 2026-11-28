#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include <ZnMeshCook/MeshVertexPack.h> // 16B パックフォーマット(位置=世界格子 snorm16 / 法線 oct-snorm16 / UV half)
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cstring>
#include <vector>

namespace zen
{
	namespace
	{
		[[nodiscard]] uint64_t NextSerial() noexcept
		{
			static std::atomic<uint64_t> counter{ 0 };
			return ++counter;
		}
	}

	Matrix44f StaticMeshRenderResource::PositionDequantTransform() const
	{
		// BLAS の snorm デコード(s/32767 ∈ [-1,1])→ ローカル位置(p = bias + s·step)。
		// = translate(bias) × scale(32767·step)。シェーダ側デコード(MeshVertex.slang)と対称。
		const float snormScale{ 32767.0f * _positionStep };
		return Matrix44f::FromScaleRotationTranslation(
			Vector3f{ snormScale, snormScale, snormScale }, Quaternion::Identity, _positionBias);
	}

	StaticMeshRenderResource StaticMeshRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads,
		Span<const std::byte> vertexData, uint32_t vertexStride,
		Span<const std::byte> indexData, rhi::IndexFormat indexFormat,
		Span<const SubMesh> subMeshes,
		const char8_t* debugName)
	{
		StaticMeshRenderResource mesh{};
		mesh._vertexStride = vertexStride;
		mesh._indexFormat = indexFormat;
		mesh._indexSizeInBytes = static_cast<uint32_t>(indexData.size());
		mesh._subMeshes.assign(subMeshes.data(), subMeshes.data() + subMeshes.size());

		// ローカル AABB(頂点レイアウトは先頭 12B = float3 position 前提。BLAS と同じ契約)。
		// GI のプローブ配置などワールド範囲の見積もりに使う。
		if (vertexData.size() >= vertexStride && vertexStride >= 12)
		{
			float boundsMin[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
			float boundsMax[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
			const size_t vertexCount{ vertexData.size() / vertexStride };
			for (size_t v{ 0 }; v < vertexCount; ++v)
			{
				float p[3];
				std::memcpy(p, vertexData.data() + v * vertexStride, sizeof(p));
				for (int32_t axis{ 0 }; axis < 3; ++axis)
				{
					boundsMin[axis] = (std::min)(boundsMin[axis], p[axis]);
					boundsMax[axis] = (std::max)(boundsMax[axis], p[axis]);
				}
			}
			mesh._boundsMin = Vector3f{ boundsMin[0], boundsMin[1], boundsMin[2] };
			mesh._boundsMax = Vector3f{ boundsMax[0], boundsMax[1], boundsMax[2] };
		}

		// Default ヒープ(VRAM)常駐。書き込みは GpuUploadManager のバッチ転送(描画前 Flush)で行う。
		rhi::BufferDesc vertexDesc{};
		vertexDesc.sizeInBytes = vertexData.size();
		vertexDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		vertexDesc.memory = rhi::MemoryAccess::GpuOnly;
		vertexDesc.debugName = debugName;
		mesh._vertexBuffer = device.CreateBuffer(vertexDesc);
		uploads.UploadBuffer(mesh._vertexBuffer, 0, vertexData);

		rhi::BufferDesc indexDesc{};
		indexDesc.sizeInBytes = indexData.size();
		// ShaderResource: レイトレースのヒットシェーディング(PrimitiveIndex→頂点)が raw SRV で読む。
		indexDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		indexDesc.memory = rhi::MemoryAccess::GpuOnly;
		indexDesc.debugName = debugName;
		mesh._indexBuffer = device.CreateBuffer(indexDesc);
		uploads.UploadBuffer(mesh._indexBuffer, 0, indexData);

		mesh._vertexSrv = mesh._vertexBuffer.IsValid() ? device.GetSrvIndex(mesh._vertexBuffer) : 0xFFFFFFFFu;
		mesh._blasVertexCount = vertexStride > 0 ? static_cast<uint32_t>(vertexData.size() / vertexStride) : 0u;
		mesh._serial = NextSerial();
		return mesh;
	}

	void ApplySubMeshEstimateData(SubMesh& subMesh, const size_t index, const size_t subMeshCount,
		const Span<const float> uvDensity, const Span<const float> uv1Density, const Span<const float> bounds) noexcept
	{
		subMesh.uvDensity = index < uvDensity.size() ? uvDensity[index] : 0.0f;
		subMesh.uv1Density = index < uv1Density.size() ? uv1Density[index] : 0.0f;
		subMesh.hasBounds = false;
		if (subMeshCount > 1 && index * 6 + 6 <= bounds.size())
		{
			const float* const box{ bounds.data() + index * 6 };
			if (box[0] <= box[3] && box[1] <= box[4] && box[2] <= box[5]) // min > max = 三角形の無いサブメッシュ
			{
				subMesh.bounds = BoxSphereBounds::FromMinMax(Vector3f{ box[0], box[1], box[2] }, Vector3f{ box[3], box[4], box[5] });
				subMesh.hasBounds = true;
			}
		}
	}

	StaticMeshRenderResource StaticMeshRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads, const RenderMeshData& data, const char8_t* debugName)
	{
		return Create(device, uploads, data.View(), debugName);
	}

	StaticMeshRenderResource StaticMeshRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads, const RenderMeshView& data, const char8_t* debugName)
	{
		// cooked payload(view)→ GPU リソース。submesh は StaticMeshSubMesh→SubMesh へ変換。
		std::vector<SubMesh> subMeshes;
		subMeshes.reserve(data.subMeshes.size());
		for (size_t index{ 0 }; index < data.subMeshes.size(); ++index)
		{
			const StaticMeshSubMesh& sm{ data.subMeshes[index] };
			// UV 密度・箱は cook 時の並行配列(スキン等で空なら不明)。
			SubMesh subMesh{ sm.indexCount, sm.firstIndex, 0, sm.materialSlot };
			ApplySubMeshEstimateData(subMesh, index, data.subMeshes.size(), data.subMeshUvDensity, data.subMeshUv1Density, data.subMeshBounds);
			subMeshes.push_back(subMesh);
		}
		// fp32 頂点(32B)を **GPU パックフォーマット(16B + 先頭 32B ヘッダ)**へ量子化
		// (位置=世界格子 snorm16・法線=oct-snorm16・UV=half。MeshVertexPack.h 参照)。
		// 全 vertex-pull シェーダは共有デコード(ZnShaders.Scene.MeshVertex)で読む(offset 計算は不変=
		// ヘッダはデコード内部で加算)。RT BLAS は同バッファを R16G16B16A16_SNORM で直読みし、
		// 復元(bias+scale)は RayTracingScene が TLAS インスタンス変換へ合成する。
		const float quantMin[3]{ data.boundsMin.GetX(), data.boundsMin.GetY(), data.boundsMin.GetZ() };
		const float quantMax[3]{ data.boundsMax.GetX(), data.boundsMax.GetY(), data.boundsMax.GetZ() };
		// 量子化の定数は bounds から決まる(cook が詰めた頂点も同じ関数で詰めている = ヘッダの bias / step と一致する)。
		MeshVertexQuantization quant{ ComputeMeshVertexQuantization(quantMin, quantMax) };
		std::vector<std::byte> packedVertices{};
		bool hasFoliage{ false };
		// cook が詰めた頂点(MeshVertexCompression.md 段 A)はそのまま置く。fp32 の頂点はここで同じ関数で詰める。
		const bool prepacked{ !data.packedVertexStream.empty() };
		const size_t vertexCount{ prepacked ? static_cast<size_t>(data.packedVertexCount) : data.vertices.size() };
		if (prepacked)
		{
			uint32_t foliageOffset{ 0 };
			std::memcpy(&foliageOffset, data.packedVertexStream.data() + 16, sizeof(foliageOffset));
			hasFoliage = foliageOffset != 0;
		}
		else
		{
			BuildPackedMeshVertexStream(data, packedVertices, quant, hasFoliage);
		}
		const Span<const std::byte> vertexBytes{ prepacked ? data.packedVertexStream
			: Span<const std::byte>{ packedVertices.data(), packedVertices.size() } };
		const Span<const std::byte> indexBytes{
			reinterpret_cast<const std::byte*>(data.indices.data()), data.indices.size() * sizeof(uint32_t) };
		StaticMeshRenderResource mesh{ Create(device, uploads, vertexBytes, kPackedMeshVertexStride,
			indexBytes, rhi::IndexFormat::Uint32, Span<const SubMesh>{ subMeshes.data(), subMeshes.size() }, debugName) };
		// AABB は cook 済みの真値で上書きする(generic Create の fp32 先頭 12B 前提の計算は量子化頂点では
		// 成立しない)。量子化定数は BLAS(TLAS 変換合成)用に保持。
		mesh._boundsMin = data.boundsMin;
		mesh._boundsMax = data.boundsMax;
		mesh._boundsQuantizationSlack = MeshVertexQuantizationSlack(quant, quantMin, quantMax);
		mesh._positionBias = Vector3f{ quant.bias[0], quant.bias[1], quant.bias[2] };
		mesh._positionStep = quant.step;
		mesh._hasFoliageWind = hasFoliage;
		mesh._blasVertexCount = static_cast<uint32_t>(vertexCount); // 頂点ヘッダの後ろ(植生ストリームは含めない)

		// メッシュレット一式(schema v2)。無ければレガシー描画のまま(HasMeshlets()=false)。
		// [meshlets][lods][meshletVertices][meshletTriangles] を 1 本の raw バッファへ連結する
		// (シェーダは各セクションの byte offset からロード=SRV は 1 個で済む)。
		if (!data.meshlets.empty() && !data.meshletLods.empty())
		{
			const size_t meshletBytes{ data.meshlets.size() * sizeof(StaticMeshMeshlet) };
			const size_t lodBytes{ data.meshletLods.size() * sizeof(StaticMeshMeshletLod) };
			const size_t vertexIndexBytes{ data.meshletVertices.size() * sizeof(uint32_t) };
			const size_t triangleBytes{ data.meshletTriangles.size() * sizeof(uint32_t) };
			// クラスタ LOD DAG のカル専用配列(v3。meshlets と同数の並列。v2 は空 = 0 バイト)。
			const bool hasCullInfo{ data.meshletCullInfo.size() == data.meshlets.size() };
			const size_t cullInfoBytes{ hasCullInfo ? data.meshletCullInfo.size() * sizeof(MeshletCullInfo) : 0 };
			// DAG を持つメッシュはカリング情報の直後に 16 B のストリーミングヘッダ(ゼロ = ページ化でない)を置く。カリングは
			// ここの flags でページ化メッシュかを判定する(インスタンスフラグには空きビットが無い。MeshStreaming.md §5.3)。
			const size_t streamHeaderBytes{ hasCullInfo ? size_t{ 16 } : size_t{ 0 } };
			// クラスタの遮蔽の箱(RenderPipeline.md §2-1-h)はストリーミングヘッダの直後(ヘッダの flags bit1 で有無を示す。DAG を持つメッシュだけ)。
			const bool hasBoxes{ hasCullInfo && data.meshletBoxes.size() == data.meshlets.size() };
			const size_t boxBytes{ hasBoxes ? data.meshletBoxes.size() * sizeof(MeshletOcclusionBox) : size_t{ 0 } };
			// 階層カリングの木(MeshletHierarchyCull.md §2.1)はストリーミングヘッダの後ろ(DAG を持つメッシュだけ)。
			const size_t hierarchyBytes{ hasCullInfo ? data.meshletHierarchy.size() * sizeof(uint32_t) : size_t{ 0 } };

			mesh._meshletCount = static_cast<uint32_t>(data.meshlets.size());
			mesh._meshletLodsOffsetBytes = static_cast<uint32_t>(meshletBytes);
			mesh._meshletVerticesOffsetBytes = static_cast<uint32_t>(meshletBytes + lodBytes);
			mesh._meshletTrianglesOffsetBytes = static_cast<uint32_t>(meshletBytes + lodBytes + vertexIndexBytes);
			const size_t cullInfoOffset{ meshletBytes + lodBytes + vertexIndexBytes + triangleBytes };
			mesh._meshletCullInfoOffsetBytes = hasCullInfo ? static_cast<uint32_t>(cullInfoOffset) : 0u;
			mesh._meshletLods.reserve(data.meshletLods.size());
			for (const StaticMeshMeshletLod& lod : data.meshletLods)
			{
				mesh._meshletLods.push_back(MeshletLodRange{ lod.meshletOffset, lod.meshletCount, lod.error });
			}

			rhi::BufferDesc meshletDesc{};
			meshletDesc.sizeInBytes = meshletBytes + lodBytes + vertexIndexBytes + triangleBytes + cullInfoBytes + streamHeaderBytes
				+ boxBytes + hierarchyBytes;
			meshletDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			meshletDesc.memory = rhi::MemoryAccess::GpuOnly;
			meshletDesc.debugName = debugName;
			mesh._meshletBuffer = device.CreateBuffer(meshletDesc);
			uploads.UploadBuffer(mesh._meshletBuffer, 0, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(data.meshlets.data()), meshletBytes });
			uploads.UploadBuffer(mesh._meshletBuffer, meshletBytes, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(data.meshletLods.data()), lodBytes });
			uploads.UploadBuffer(mesh._meshletBuffer, meshletBytes + lodBytes, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(data.meshletVertices.data()), vertexIndexBytes });
			uploads.UploadBuffer(mesh._meshletBuffer, meshletBytes + lodBytes + vertexIndexBytes, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(data.meshletTriangles.data()), triangleBytes });
			if (hasCullInfo)
			{
				uploads.UploadBuffer(mesh._meshletBuffer, cullInfoOffset, Span<const std::byte>{
					reinterpret_cast<const std::byte*>(data.meshletCullInfo.data()), cullInfoBytes });
				// ストリーミングヘッダ {0, 0, 0, flags}(ページ化でない = bit0 は 0。bit1 = 直後に箱)。
				const uint32_t streamHeader[4]{ 0u, 0u, 0u, hasBoxes ? kMeshStreamingHeaderFlagClusterBoxes : 0u };
				uploads.UploadBuffer(mesh._meshletBuffer, cullInfoOffset + cullInfoBytes, Span<const std::byte>{
					reinterpret_cast<const std::byte*>(streamHeader), sizeof(streamHeader) });
				if (hasBoxes)
				{
					uploads.UploadBuffer(mesh._meshletBuffer, cullInfoOffset + cullInfoBytes + 16, Span<const std::byte>{
						reinterpret_cast<const std::byte*>(data.meshletBoxes.data()), boxBytes });
				}
				if (hierarchyBytes > 0)
				{
					const size_t hierarchyOffset{ cullInfoOffset + cullInfoBytes + 16 + boxBytes };
					uploads.UploadBuffer(mesh._meshletBuffer, hierarchyOffset, Span<const std::byte>{
						reinterpret_cast<const std::byte*>(data.meshletHierarchy.data()), hierarchyBytes });
					mesh._meshletHierarchyOffsetBytes = static_cast<uint32_t>(hierarchyOffset);
					mesh._meshletHierarchyDepth = ::zen::MeshletHierarchyDepth(data.meshletHierarchy);
				}
			}
			mesh._meshletSrv = device.GetSrvIndex(mesh._meshletBuffer);
		}
		return mesh;
	}

	StaticMeshRenderResource StaticMeshRenderResource::CreatePaged(rhi::Device& device, GpuUploadManager& uploads,
		MeshStreamer& streamer, const RenderMeshView& data, std::shared_ptr<IMeshPageSource> pageSource, std::string* outError,
		const char8_t* debugName)
	{
		StaticMeshRenderResource mesh{};
		const MeshStreamingView& streaming{ data.streaming };
		if (!streaming.paged || streaming.fallbackIndices.empty())
		{
			if (outError != nullptr)
			{
				*outError = "ページ化メッシュの根ブロック・代用形状が無い(CPU の描画データを解放した後に GPU 化しようとした)";
			}
			return mesh;
		}
		MeshStreamingRegistration registration{};
		if (!streamer.Register(data, std::move(pageSource), registration, outError))
		{
			return mesh;
		}
		// 代用形状(根の切り口)の index。頂点番号は頂点 SRV(根ブロックの先頭)から数える = レガシー描画・BLAS の頂点の先頭と同じ。
		rhi::BufferDesc indexDesc{};
		indexDesc.sizeInBytes = streaming.fallbackIndices.size() * sizeof(uint32_t);
		indexDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		indexDesc.memory = rhi::MemoryAccess::GpuOnly;
		indexDesc.debugName = debugName;
		mesh._indexBuffer = device.CreateBuffer(indexDesc);
		if (!mesh._indexBuffer.IsValid())
		{
			streamer.Unregister(registration.handle);
			if (outError != nullptr)
			{
				*outError = "代用形状の index バッファを作れない";
			}
			return mesh;
		}
		uploads.UploadBuffer(mesh._indexBuffer, 0, Span<const std::byte>{
			reinterpret_cast<const std::byte*>(streaming.fallbackIndices.data()), indexDesc.sizeInBytes });

		mesh._streaming = registration.handle;
		mesh._streamer = &streamer;
		mesh._vertexBuffer = registration.pool;
		mesh._meshletBuffer = registration.pool;
		mesh._vertexSrv = registration.vertexSrv;
		mesh._meshletSrv = registration.meshletSrv;
		mesh._vertexBufferOffsetBytes = registration.rootOffsetBytes;
		mesh._vertexStride = kPackedMeshVertexStride;
		mesh._indexFormat = rhi::IndexFormat::Uint32;
		mesh._indexSizeInBytes = static_cast<uint32_t>(indexDesc.sizeInBytes);
		mesh._blasVertexCount = streaming.fallbackVertexCount;
		mesh._boundsMin = data.boundsMin;
		mesh._boundsMax = data.boundsMax;
		{
			// ページ化の頂点は cook が同じ AABB から決めた定数で量子化している(BuildMeshStreamingLayout)。
			const float quantMin[3]{ data.boundsMin.GetX(), data.boundsMin.GetY(), data.boundsMin.GetZ() };
			const float quantMax[3]{ data.boundsMax.GetX(), data.boundsMax.GetY(), data.boundsMax.GetZ() };
			mesh._boundsQuantizationSlack = MeshVertexQuantizationSlack(
				ComputeMeshVertexQuantization(quantMin, quantMax), quantMin, quantMax);
		}
		mesh._positionBias = streaming.positionBias;
		mesh._positionStep = streaming.positionStep;
		for (size_t index{ 0 }; index < streaming.fallbackRanges.size(); ++index)
		{
			const StaticMeshSubMesh& range{ streaming.fallbackRanges[index] };
			// 密度・箱は元のメッシュ(LOD0)のサブメッシュのもの(フォールバックの範囲は同じ並び)。
			SubMesh subMesh{ range.indexCount, range.firstIndex, 0, range.materialSlot };
			ApplySubMeshEstimateData(subMesh, index, streaming.fallbackRanges.size(), data.subMeshUvDensity, data.subMeshUv1Density,
				data.subMeshBounds);
			mesh._subMeshes.push_back(subMesh);
		}
		// メッシュレット: シェーダはメッシュレット SRV(根ブロック +32)からの相対で読む(レコードの値 = 根ブロック内の位置 − 32)。
		const uint32_t viewBase{ streaming.root.meshletViewOffset };
		mesh._meshletCount = streaming.clusterCount;
		mesh._meshletLodsOffsetBytes = streaming.root.lodsOffset - viewBase;
		mesh._meshletVerticesOffsetBytes = 0; // ヘッダの offset はメッシュレット SRV からの絶対位置(4 B 単位)
		mesh._meshletTrianglesOffsetBytes = 0;
		mesh._meshletCullInfoOffsetBytes = streaming.root.cullInfoOffset - viewBase;
		mesh._meshletHierarchyOffsetBytes = registration.hierarchyOffsetBytes;
		mesh._meshletHierarchyDepth = registration.hierarchyOffsetBytes != 0 ? ::zen::MeshletHierarchyDepth(data.meshletHierarchy) : 0u;
		mesh._meshletLods.push_back(MeshletLodRange{ 0, streaming.clusterCount, 0.0f });
		mesh._serial = NextSerial();
		return mesh;
	}

	void StaticMeshRenderResource::Destroy(rhi::Device& device)
	{
		if (_streaming.IsValid())
		{
			// ページ化メッシュ: プールはストリーマの持ち物(破棄しない)。登録を外し、代用形状の index バッファだけ破棄する。
			if (_streamer != nullptr)
			{
				_streamer->Unregister(_streaming);
			}
			if (_indexBuffer.IsValid())
			{
				device.DestroyBuffer(_indexBuffer);
			}
			*this = StaticMeshRenderResource{};
			return;
		}
		if (_meshletBuffer.IsValid())
		{
			device.DestroyBuffer(_meshletBuffer);
			_meshletBuffer = {};
			_meshletCount = 0;
			_meshletLods.clear();
		}
		if (_indexBuffer.IsValid())
		{
			device.DestroyBuffer(_indexBuffer);
			_indexBuffer = {};
		}
		if (_vertexBuffer.IsValid())
		{
			device.DestroyBuffer(_vertexBuffer);
			_vertexBuffer = {};
		}
	}
}
