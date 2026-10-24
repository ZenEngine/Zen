#pragma once
#include <ZnRenderer/StaticMeshRenderResource.h>

namespace zen
{
	struct SkinnedRenderMeshData; // ZnMeshCook/SkinnedMesh.h(cooked CPU payload)
	struct SkinnedRenderMeshView; // ZnMeshCook/SkinnedMesh.h(cooked payload への非所有 view)

	/** 離散 LOD 1 段ぶん(LOD1..)の GPU 実体+SkinBinding CPU 複製(SkinnedMeshLod.md)。 */
	struct SkinnedMeshLodRenderData final
	{
		StaticMeshRenderResource base{};
		rhi::BufferHandle weightBuffer{}; // SkinWeight 16B × 頂点(raw SRV)
		std::vector<uint64_t> skinJointPathHashes{};
		std::vector<float> inverseBind{};
		std::vector<float> jointBounds{};
		float screenSize{ 0.0f }; // 画面被覆率がこれ未満でこの LOD 以降を使う
	};

	/**
	* スキンメッシュの per-asset render resource。ジオメトリ/メッシュレットは
	* `StaticMeshRenderResource` を**そのまま内包**(ソース頂点=16B パック・vertex-pulling)し、
	* スキニング入力(ウェイトバッファ)と SkinBinding の CPU 複製(palette 構築・境界合成用)を足す。
	* 離散 LOD(LOD1..)は同じ組を LOD ごとに持つ(root フィールド群 = LOD0。SkinnedMeshLod.md)。
	* スキン済み頂点バッファ(per-instance・ping-pong)はここでは持たない — SkinningFeature の所有。
	*/
	class ZNRENDERER_API SkinnedMeshRenderResource final
	{
	public:
		SkinnedMeshRenderResource() = default;
		SkinnedMeshRenderResource(SkinnedMeshRenderResource&&) noexcept = default;
		SkinnedMeshRenderResource& operator=(SkinnedMeshRenderResource&&) noexcept = default;
		SkinnedMeshRenderResource(const SkinnedMeshRenderResource&) = delete;
		SkinnedMeshRenderResource& operator=(const SkinnedMeshRenderResource&) = delete;

		/** cooked payload(view)から生成(ソース頂点/メッシュレット+ウェイト raw SRV)。GPU 化の正規入口。 */
		static SkinnedMeshRenderResource Create(
			rhi::Device& device, GpuUploadManager& uploads, const SkinnedRenderMeshView& data,
			const char8_t* debugName = u8"SkinnedMesh");

		/** SkinnedRenderMeshData から生成する(View() へ転送。cook/テスト経路用)。 */
		static SkinnedMeshRenderResource Create(
			rhi::Device& device, GpuUploadManager& uploads, const SkinnedRenderMeshData& data,
			const char8_t* debugName = u8"SkinnedMesh");

		void Destroy(rhi::Device& device);

		[[nodiscard]] bool IsValid() const { return _base.IsValid() && _weightBuffer.IsValid(); }
		[[nodiscard]] const StaticMeshRenderResource& Base() const { return _base; }
		[[nodiscard]] StaticMeshRenderResource& Base() { return _base; }
		[[nodiscard]] rhi::BufferHandle WeightBuffer() const { return _weightBuffer; }

		[[nodiscard]] uint32_t SkinJointCount() const { return static_cast<uint32_t>(_skinJointPathHashes.size()); }
		[[nodiscard]] Span<const uint64_t> SkinJointPathHashes() const { return _skinJointPathHashes; }
		/** inverse bind(row-major 3x4 = 12 float × skinJoint)。palette = jointModel × これ。 */
		[[nodiscard]] Span<const float> InverseBind() const { return _inverseBind; }
		/** skin joint ごとの非加重最大頂点距離(毎フレーム境界合成用)。 */
		[[nodiscard]] Span<const float> JointBounds() const { return _jointBounds; }

		/** スキン済みバッファの量子化 AABB(cook がクリップ sweep 済み。ヘッダ確定用・不変)。 */
		[[nodiscard]] const Vector3f& QuantBoundsMin() const { return _quantBoundsMin; }
		[[nodiscard]] const Vector3f& QuantBoundsMax() const { return _quantBoundsMax; }

		//--- 離散 LOD(SkinnedMeshLod.md)。添字 0 = 自身(LOD0)、1.. = _lods ---

		/** 追加 LOD を積む(cooked の LOD1.. 順で呼ぶ。Create 後・共有前に一度だけ)。 */
		void AddLod(rhi::Device& device, GpuUploadManager& uploads, const SkinnedRenderMeshView& data,
			float screenSize, const char8_t* debugName = u8"SkinnedMeshLod");

		[[nodiscard]] uint32_t LodCount() const { return 1u + static_cast<uint32_t>(_lods.size()); }
		[[nodiscard]] const StaticMeshRenderResource& LodBase(uint32_t lod) const;
		[[nodiscard]] rhi::BufferHandle LodWeightBuffer(uint32_t lod) const;
		[[nodiscard]] Span<const uint64_t> LodSkinJointPathHashes(uint32_t lod) const;
		[[nodiscard]] Span<const float> LodInverseBind(uint32_t lod) const;
		[[nodiscard]] Span<const float> LodJointBounds(uint32_t lod) const;
		/** LOD 切替しきい値(lod >= 1。lod 0 は常時=1.0)。 */
		[[nodiscard]] float LodScreenSize(uint32_t lod) const;
		/** 全 LOD の skin joint 数の最大(SkinningFeature の palette 区画確保用)。 */
		[[nodiscard]] uint32_t MaxSkinJointCount() const;

	private:
		StaticMeshRenderResource _base{};
		rhi::BufferHandle _weightBuffer{}; // SkinWeight 16B × 頂点(raw SRV)
		std::vector<uint64_t> _skinJointPathHashes{};
		std::vector<float> _inverseBind{};
		std::vector<float> _jointBounds{};
		Vector3f _quantBoundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f _quantBoundsMax{ 0.0f, 0.0f, 0.0f };
		std::vector<SkinnedMeshLodRenderData> _lods{}; // LOD1..
	};
}
