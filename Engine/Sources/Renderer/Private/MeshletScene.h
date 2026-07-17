#pragma once
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class MeshFeature;

	/**
	* メッシュレット GPU 駆動のインスタンスレコード(128B・カリング/ラスタシェーダの raw ロードと 1:1)。
	* model は Matrix44f のカラムメジャーそのまま(シェーダは列の線形結合で変換する)。
	*/
	struct MeshletInstanceGpu final
	{
		float model[16];             // byte 0   : Matrix44f(列 4 本)
		float boundsCenterRadius[4]; // byte 64  : ローカル球(BoundsMin/Max から)
		float maxScale;              // byte 80  : 列の最大長(半径のワールド換算)
		uint32_t cullInfoOffsetBytes;// byte 84  : クラスタ LOD DAG(v3)。0 = DAG 無し(v2 = 従来 LOD 選択)
		uint32_t totalMeshletCount;  // byte 88  : 全クラスタ数(DAG cut 時に [0,total) を予約)
		uint32_t pickingId;          // byte 92  : GPU ピッキング ID(0 = 対象外。VisBuffer payload から直引きする)
		uint32_t vertexBufferSrv;    // byte 96
		uint32_t meshletBufferSrv;
		uint32_t lodCount;
		uint32_t flags;              // bit0 = 非一様スケール(コーン判定をスキップ)
		uint32_t lodsOffsetBytes;    // byte 112 : meshlet バッファ内の各セクション
		uint32_t verticesOffsetBytes;
		uint32_t trianglesOffsetBytes;
		uint32_t slotTableOffset;    // byte 124 : スロットテーブル(要素 index)。materialSlot を足して引く
	};
	static_assert(sizeof(MeshletInstanceGpu) == 128);

	/**
	* 前フレームの transform(80B・MeshletInstanceGpu と同 index の並列配列)。occlusion カリングは
	* 「前フレーム HZB × 前フレーム行列 × **前フレーム位置**」で判定する(動体対応。二相オクルージョンの
	* 原典 [Haar & Aaltonen 2015] "GPU-Driven Rendering Pipelines" の相1と同じ空間の閉じ方)。
	* 別配列にするのは、MeshletInstanceGpu(128B)が cook 済み resolve DXIL と共有する凍結契約だから。
	*/
	struct MeshletInstancePrevGpu final
	{
		float model[16];      // byte 0  : 前フレーム Matrix44f(prevValid=false は現 transform で代用)
		float maxScale{ 0 };  // byte 64 : 前フレーム列の最大長(球半径の換算)
		float _pad[3]{};
	};
	static_assert(sizeof(MeshletInstancePrevGpu) == 80);

	/**
	* メッシュレット対応インスタンスの GPU シーン(毎フレーム全再構築・Upload 常駐)。
	* MeshFeature の保持インスタンスから HasMeshlets のものだけを拾う。dirty-tracking は後続最適化。
	*/
	class ZNRENDERER_API MeshletScene final
	{
	public:
		explicit MeshletScene(rhi::Device& device)
			: _device{ device }, _instances{ device }, _prevTransforms{ device }, _slots{ device } {}

		/** MeshFeature 走査 → インスタンスレコード再構築+アップロード。 */
		void Update(const MeshFeature& meshes);

		[[nodiscard]] uint32_t InstanceCount() const noexcept { return _instances.Count(); }
		[[nodiscard]] uint32_t InstancesSrv() const noexcept { return _instances.Srv(); }
		/** 前フレーム transform 配列(80B/instance)。occlusion カリングの前フレーム空間判定用。 */
		[[nodiscard]] uint32_t PrevTransformsSrv() const noexcept { return _prevTransforms.Srv(); }
		/** スロットテーブル(uint2 = {パラメータブロック offset bytes, バケット index})。リゾルブが引く。 */
		[[nodiscard]] uint32_t SlotsSrv() const noexcept { return _slots.Srv(); }

		/**
		* リゾルブバケット(ユニークな resolve PSO の集合)。マテリアルリゾルブはバケットごとに
		* フルスクリーン 1 発を描き、PS が「自バケットの画素以外を discard」する。
		*/
		[[nodiscard]] Span<const rhi::PipelineHandle> ResolveBuckets() const noexcept
		{
			return Span<const rhi::PipelineHandle>{ _resolveBuckets.data(), _resolveBuckets.size() };
		}
		/** 可視リスト/args の容量(全インスタンスの最大 LOD メッシュレット数合計 = 上限)。 */
		[[nodiscard]] uint32_t VisibleMeshletCapacity() const noexcept { return _visibleMeshletCapacity; }

	private:
		/** スロットテーブル 1 要素(8B・シェーダの raw ロードと 1:1)。 */
		struct SlotGpu final
		{
			uint32_t paramOffset{ 0 };
			uint32_t bucketIndex{ 0 };
		};
		static_assert(sizeof(SlotGpu) == 8);

		rhi::Device& _device;
		TGpuUploadArray<MeshletInstanceGpu> _instances;
		TGpuUploadArray<MeshletInstancePrevGpu> _prevTransforms;
		TGpuUploadArray<SlotGpu> _slots;
		std::vector<MeshletInstanceGpu> _records{};
		std::vector<MeshletInstancePrevGpu> _prevRecords{};
		std::vector<SlotGpu> _slotRecords{};
		std::vector<rhi::PipelineHandle> _resolveBuckets{};
		uint32_t _visibleMeshletCapacity{ 0 };
	};
}
