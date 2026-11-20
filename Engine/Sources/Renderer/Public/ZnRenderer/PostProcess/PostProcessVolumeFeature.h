#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <unordered_map>
#include <vector>

/**
* ポストプロセスの CPU レコード(RenderScene ごと。Docs/Design/PostProcessRegistry.md §6 / PostProcessVolume.md §5〜§6)。
*
* Entity 単位に 1 レコード: 同じ Entity に付いた Volume(範囲・優先)/ カメラ(重み)/ Effect 群(Override 付きの Params = レイヤ)。
* 書くのは結線層(RenderIntegration の binder)だけで同期点のみ。GPU 資源も描画パスも持たない。
* 解決(どの view にどう効くか)は ResolvePostProcess(RenderIntegration)が毎フレームこれを読んで行う。
* Entity / Component / World は参照しない(entityRaw は鍵として持つだけ)。
*/
namespace zen
{
	enum class PostProcessVolumeShape : uint8_t
	{
		Sphere = 0,
		Box,
	};

	/** Volume の範囲と優先(binder が Transform と PostProcessVolume から作る)。 */
	struct PostProcessVolumeDesc final
	{
		bool global{ false };
		PostProcessVolumeShape shape{ PostProcessVolumeShape::Box };
		Matrix44f worldToLocal{ Matrix44f::Identity };   // Transform の逆(局所 = 回転・平行移動を外した空間。スケールは寸法に畳む)
		Vector3f halfExtents{ 1.0f, 1.0f, 1.0f };        // Box: 局所半幅(world m。scale 適用済み)/ Sphere: x = 半径
		float blendDistance{ 2.0f };                     // 表面からの外側フェード幅(world m)
		float weight{ 1.0f };
		int32_t priority{ 0 };
	};

	struct PostProcessEntityRecord final
	{
		uint64_t entityRaw{ 0 };
		bool hasVolume{ false };
		bool hasCamera{ false };
		PostProcessVolumeDesc volume{};
		float cameraWeight{ 1.0f };
		/** この Entity の Effect 群の値(Override 付き)。Effect が無い slot は既定値(フラグなし = 何も主張しない)。 */
		PostProcessSnapshot layer{};
		uint32_t effectCount{ 0 };
	};

	/**
	* 位置に対する Volume の空間重み(PostProcessVolume.md §5):
	*   Global = 1 / 内側 = 1 / 外側 = smoothstep(1 - d / blendDistance)(blendDistance = 0 なら 0)。
	* d = 変換後の形状表面までの最短距離(world m)。
	*/
	[[nodiscard]] ZNRENDERER_API float ComputePostProcessVolumeSpatialWeight(const PostProcessVolumeDesc& volume, const Vector3f& worldPosition) noexcept;

	class ZNRENDERER_API PostProcessVolumeFeature final
	{
	public:
		static constexpr const char8_t* kFeatureName{ u8"PostProcessVolumeFeature" };

		PostProcessVolumeFeature() = default;
		PostProcessVolumeFeature(const PostProcessVolumeFeature&) = delete;
		PostProcessVolumeFeature& operator=(const PostProcessVolumeFeature&) = delete;

		//--- 書き手(binder。同期点のみ) ---
		void UpsertVolume(uint64_t entityRaw, const PostProcessVolumeDesc& desc);
		void RemoveVolume(uint64_t entityRaw);
		void UpsertCamera(uint64_t entityRaw, float weight);
		void RemoveCamera(uint64_t entityRaw);
		/** この Entity のレイヤ(無ければ作る。初回は Reset 済み = 全 slot 既定値)。Effect の binder が slot を書く。 */
		[[nodiscard]] PostProcessSnapshot& LayerFor(uint64_t entityRaw);
		/** Effect が 1 つ増えた / 減った(0 になり Volume もカメラも無ければレコードを捨てる)。 */
		void AddEffectRef(uint64_t entityRaw);
		void ReleaseEffectRef(uint64_t entityRaw);
		void Clear();

		//--- コマンド(RenderCommandList。§7-7)の宛先。結線層は UpsertVolume / RemoveVolume / UpsertCamera / RemoveCamera と、
		//    下の 2 つを、コマンドで送る(直接は呼ばない)。鍵は entity の raw = ゲーム側の値で、描画側も同じ鍵で持つ ---
		/** この Entity の Effect 群のレイヤを丸ごと置き換える(Effect が 1 つ以上ある、として記録を保つ)。 */
		void SetEffectLayer(uint64_t entityRaw, const PostProcessSnapshot& layer);
		/** この Entity の Effect が無くなった(レイヤを既定へ戻し、Volume もカメラも無ければ記録を捨てる)。 */
		void RemoveEffectLayer(uint64_t entityRaw);

		//--- 読み手(解決。描画中は不変) ---
		[[nodiscard]] const PostProcessEntityRecord* Find(uint64_t entityRaw) const noexcept;
		/** Volume を持つレコード(順不同。解決側が sort する)。 */
		[[nodiscard]] const std::vector<const PostProcessEntityRecord*>& Volumes() const noexcept { return _volumes; }
		[[nodiscard]] size_t RecordCount() const noexcept { return _records.size(); }

	private:
		PostProcessEntityRecord& GetOrCreate(uint64_t entityRaw);
		void DropIfEmpty(uint64_t entityRaw);
		void RebuildVolumeList();

		std::unordered_map<uint64_t, PostProcessEntityRecord> _records{};
		std::vector<const PostProcessEntityRecord*> _volumes{}; // hasVolume のレコード(_records の変更ごとに作り直す)
	};
}
