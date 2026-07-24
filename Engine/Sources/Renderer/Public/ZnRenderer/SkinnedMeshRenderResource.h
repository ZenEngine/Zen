#pragma once
#include <ZnRenderer/StaticMeshRenderResource.h>

namespace zen
{
	struct SkinnedRenderMeshData; // ZnMeshCook/SkinnedMesh.h(cooked CPU payload)
	struct SkinnedRenderMeshView; // ZnMeshCook/SkinnedMesh.h(cooked payload への非所有 view)

	/**
	* スキンメッシュの per-asset render resource。ジオメトリ/メッシュレットは
	* `StaticMeshRenderResource` を**そのまま内包**(ソース頂点=16B パック・vertex-pulling)し、
	* スキニング入力(ウェイトバッファ)と SkinBinding の CPU 複製(palette 構築・境界合成用)を足す。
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

	private:
		StaticMeshRenderResource _base{};
		rhi::BufferHandle _weightBuffer{}; // SkinWeight 16B × 頂点(raw SRV)
		std::vector<uint64_t> _skinJointPathHashes{};
		std::vector<float> _inverseBind{};
		std::vector<float> _jointBounds{};
		Vector3f _quantBoundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f _quantBoundsMax{ 0.0f, 0.0f, 0.0f };
	};
}
