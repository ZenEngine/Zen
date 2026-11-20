#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class GpuUploadManager;
	struct RenderMeshData;

	/**
	* スプライン沿いの帯メッシュの断面 1 つ(ワールド)。center = 中心線上の点(y は使わない = heights が真実)、
	* dir = 単位進行方向(XZ)、halfWidth = 半幅(m)、distance = 始点からの弧長(m)、heights[a] = 断面の各頂点の高さ
	* (a = 0..kAcrossSegments、u = −1..1 の順。道路なら地形の物理高さ + 浮かせ量)。
	*/
	struct SplineMeshSample final
	{
		static constexpr uint32_t kAcrossSegments{ 8 };
		static constexpr uint32_t kAcross{ kAcrossSegments + 1 };

		Vector3f center{};
		Vector3f dir{ 1.0f, 0.0f, 0.0f };
		float halfWidth{ 3.0f };
		float distance{ 0.0f };
		float heights[kAcross]{};
	};

	struct SplineMeshInstance final
	{
		std::vector<SplineMeshSample> samples{};
		float uvTileMeters{ 4.0f };
		MeshMaterialBinding material{};
		MeshHandle mesh{};
		StaticMeshRenderResource resource{};
		bool resourceValid{ false };
		uint32_t pickingId{ 0 };
		bool selected{ false };
	};
	using SplineMeshHandle = dod::slot_map_key64<SplineMeshInstance>;

	/**
	* **スプライン沿いの帯メッシュ**(ProceduralLandscape.md §13.14 道路メッシュ。UE の Spline Mesh / Landscape Spline の
	* メッシュ相当の最小形)。断面列から不透明の帯を作り、MeshFeature の通常のメッシュインスタンス(マテリアル = 結線層が
	* 解決した MeshMaterialBinding。未設定 = fallback)として積む = G-Buffer / 影 / ピッキングは普通のメッシュと同じ。
	* 川の水面(RiverFeature)と違い、断面の各頂点が別々の高さを持つ(地形の起伏に沿う)。世代管理は無い = SetRibbon のたびに作り直す。
	*/
	class ZNRENDERER_API SplineMeshFeature final
	{
	public:
		static constexpr const char8_t* kFeatureName{ u8"SplineMeshFeature" };

		SplineMeshFeature(rhi::Device& device, GpuUploadManager& uploads, MeshFeature& meshFeature);
		~SplineMeshFeature();
		SplineMeshFeature(const SplineMeshFeature&) = delete;
		SplineMeshFeature& operator=(const SplineMeshFeature&) = delete;

		/** 帯を登録する(2 断面未満は空 = 描かない)。uvTileMeters = uv.y が 1 進む弧長(m)。 */
		[[nodiscard]] SplineMeshHandle Acquire(Span<const SplineMeshSample> samples, float uvTileMeters,
			const MeshMaterialBinding& material, uint32_t pickingId);
		/** 帯を作り直す(同じ内容なら何もしない)。 */
		void SetRibbon(SplineMeshHandle handle, Span<const SplineMeshSample> samples, float uvTileMeters);
		/** マテリアルの差し替え(メッシュは触らない)。 */
		void SetMaterial(SplineMeshHandle handle, const MeshMaterialBinding& material);
		void SetSelected(SplineMeshHandle handle, bool selected);
		void Release(SplineMeshHandle handle);

		[[nodiscard]] bool IsEmpty() const noexcept { return _instances.empty(); }
		[[nodiscard]] const SplineMeshInstance* GetInstance(SplineMeshHandle handle) const { return _instances.get(handle); }
		[[nodiscard]] uint32_t Count() const noexcept { return static_cast<uint32_t>(_instances.size()); }

		/**
		* 帯メッシュの純関数(テスト対象)。断面ごとに kAcross 頂点: 位置 = center.xz + right × (u × halfWidth)、y = heights[a]
		* (right = (dir.z, 0, −dir.x))。normal = 隣接頂点の差分(進行方向 × 幅方向)から作る(起伏に沿う)。uv = ((u+1)/2, distance / uvTileMeters)、
		* tangent = (dir, 1)。index の巻きは川の帯と同じ(表 = +Y 側)。2 断面未満は空。
		*/
		[[nodiscard]] static RenderMeshData BuildRibbon(Span<const SplineMeshSample> samples, float uvTileMeters);

		//--- コマンド(RenderCommandList。§7-7)の宛先。ゲーム側(結線層)はハンドルの入口を呼ばず、ID と値をコマンドで送る ---
		/** その ID の描画物が無ければ作り、あれば置き換える(ID → ハンドルの表はこの Feature が持つ)。 */
		/** 帯のメッシュ 1 本(道路)。pickingId は作る時にだけ使う。 */
		void SetSplineMesh(SplineMeshObjectId id, std::vector<SplineMeshSample> samples, float uvTileMeters,
			const MeshMaterialBinding& material, uint32_t pickingId);
		/** 外す(無い ID・旧世代宛ては何もしない)。 */
		void RemoveSplineMesh(SplineMeshObjectId id);
		/** 選択の印(無い ID は何もしない。描画物ごとに覚えるので、作り直しても付いたまま)。 */
		void SetSplineMeshSelected(SplineMeshObjectId id, bool selected);
		/** packet 経路で作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t SceneObjectCount() const noexcept { return _sceneObjects.Count(); }

	private:
		RenderObjectTable<SplineMeshObjectId, TSelectableRenderObject<SplineMeshHandle>> _sceneObjects{};
		void RebuildMesh(SplineMeshInstance& instance);
		void ReleaseMesh(SplineMeshInstance& instance);

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MeshFeature& _meshFeature;
		dod::slot_map<SplineMeshInstance> _instances{};
	};
}
