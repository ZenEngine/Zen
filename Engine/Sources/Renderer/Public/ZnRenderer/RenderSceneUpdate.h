#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/MeshFeature.h>   // MeshMaterialBinding
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/RenderObjectId.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>
#include <vector>

namespace zen
{
	// ---- 描画物の「今の状態」(同期点で確定した値。資産はポインタでなくキーで指す)。種類ごとに 1 つの型 ----
	// 適用側の規則: その ID の描画物が無ければ作り、あれば置き換える。

	/** ポイントライト 1 件の状態。 */
	struct PointLightState final
	{
		RenderObjectId object{};
		GpuPointLight light{};
		bool castShadows{ false };
	};

	/** スポットライト 1 件の状態。 */
	struct SpotLightState final
	{
		RenderObjectId object{};
		GpuSpotLight light{};
		bool castShadows{ false };
	};

	/** ディレクショナルライト 1 件の状態。 */
	struct DirectionalLightState final
	{
		RenderObjectId object{};
		GpuDirectionalLight light{};
		bool castShadows{ false };
	};

	/**
	* 静的メッシュ 1 件の状態。資産は**キー**(Guid + 世代)で指す: 適用側が描画側の資産の表(RenderMeshSystem)から引く。
	* 載せてよいのは GPU への準備が済んだ資産だけ(結線層の約束。§7-6)。materials[materialSlot] = 材質の結線。
	* pickingId / randomSeed は描画物を作る時にだけ使う(同じ描画物の間は変わらない)。
	*/
	struct StaticMeshState final
	{
		RenderObjectId object{};
		RenderAssetKey mesh{};
		std::vector<MeshMaterialBinding> materials{};
		Matrix44f transform{};
		uint32_t pickingId{ 0 };
		uint32_t randomSeed{ 0 };
	};

	/**
	* スキンメッシュ 1 件の状態(作る / 資産の差し替え / 材質 / 姿勢)。資産はキーで指す(適用側が RenderMeshSystem::FindSkinned で引く)。
	* 適用の直後の表示とスキニングは LOD0。毎フレームの値(ポーズ・境界・LOD)は SkinFrameUpdate(入力)が同じ ID で運ぶ。
	*/
	struct SkinnedMeshState final
	{
		RenderObjectId object{};
		RenderAssetKey mesh{};
		std::vector<MeshMaterialBinding> materials{}; // 全 LOD で共有
		Matrix44f transform{};
		uint32_t pickingId{ 0 };
		uint32_t randomSeed{ 0 };
	};

	/** 姿勢だけの更新(既にある描画物の変換を置き換える。無い ID は無視)。 */
	struct RenderObjectTransform final
	{
		RenderObjectId object{};
		Matrix44f transform{};
	};

	// ---- 種類ごとの節(その種類の Feature が自分の節を適用する。ID の空間も種類ごと)----
	// 節の中の適用順は固定: **removes → states →(あれば)transforms → selection**。同じ packet の中で index を再利用しない
	// (producer 側の RenderObjectIdAllocator が、解放した index を次の同期点まで保留する)ので、removes が同じ packet の states を
	// 消すことは起きない。

	/** 値だけの種類(ライト)の節。 */
	template<class State>
	struct RenderObjectChanges final
	{
		std::vector<RenderObjectId> removes{}; // 外す描画物
		std::vector<State> states{};           // 変わった物の「今の状態」

		[[nodiscard]] bool IsEmpty() const noexcept { return removes.empty() && states.empty(); }
		void Clear() noexcept
		{
			removes.clear();
			states.clear();
		}
	};

	/** 静的メッシュの節(MeshFeature::ApplyChanges)。 */
	struct StaticMeshChanges final
	{
		std::vector<RenderObjectId> removes{};
		std::vector<StaticMeshState> states{};
		std::vector<RenderObjectTransform> transforms{}; // 姿勢だけの更新(states の後 = 同じ packet で作った描画物にも当たる)
		// 選択中の描画物(差分ではなく「今の選択」そのもの。hasSelection = この packet が選択を運んでいる)。
		bool hasSelection{ false };
		std::vector<RenderObjectId> selection{};

		[[nodiscard]] bool IsEmpty() const noexcept
		{
			return removes.empty() && states.empty() && transforms.empty() && !hasSelection;
		}
		void Clear() noexcept
		{
			removes.clear();
			states.clear();
			transforms.clear();
			hasSelection = false;
			selection.clear();
		}
	};

	/** スキンメッシュの節(SkinningFeature::ApplyChanges)。 */
	struct SkinnedMeshChanges final
	{
		std::vector<RenderObjectId> removes{};
		std::vector<SkinnedMeshState> states{};
		bool hasSelection{ false };
		std::vector<RenderObjectId> selection{};

		[[nodiscard]] bool IsEmpty() const noexcept { return removes.empty() && states.empty() && !hasSelection; }
		void Clear() noexcept
		{
			removes.clear();
			states.clear();
			hasSelection = false;
			selection.clear();
		}
	};

	/**
	* 同期点 1 回ぶんの描画シーン更新(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-4 / §7-6)。
	* **所有データだけ**を持つ(World / Component / Resource へのポインタは載せない)= 適用側は
	* Engine を知らずに処理でき、そのままキューに積んで別の位相で適用できる。
	*
	* 種類ごとの節で持つ(変わった物だけが載る)。適用(RenderScene::ApplyUpdate)は、宛先の世代と連番を確かめてから、
	* 節を宣言順に、その種類の Feature へ渡す。節どうしは独立(ID の空間が別)。
	* 資産の GPU 実体の退役はここに載せない(資産の表は全 scene の共有物。MeshRetireFramePacket が、全 scene の更新の後に運ぶ)。
	*/
	struct RenderSceneUpdate final
	{
		uint64_t sequence{ 0 };   // 同期点の連番(producer が採番。適用順・遅着判定)
		uint64_t sceneEpoch{ 0 }; // 宛先 RenderScene の世代(不一致 = 破棄済み scene 宛て = 丸ごと捨てる)
		RenderObjectChanges<PointLightState> pointLights{};
		RenderObjectChanges<SpotLightState> spotLights{};
		RenderObjectChanges<DirectionalLightState> directionalLights{};
		StaticMeshChanges staticMeshes{};
		SkinnedMeshChanges skinnedMeshes{};

		[[nodiscard]] bool IsEmpty() const noexcept
		{
			return pointLights.IsEmpty() && spotLights.IsEmpty() && directionalLights.IsEmpty()
				&& staticMeshes.IsEmpty() && skinnedMeshes.IsEmpty();
		}

		/** 中身を空にする(確保済みの容量は残す。連番と宛先の世代は変えない)。 */
		void Clear() noexcept
		{
			pointLights.Clear();
			spotLights.Clear();
			directionalLights.Clear();
			staticMeshes.Clear();
			skinnedMeshes.Clear();
		}
	};

	/** 適用側 → producer の帰還(同期点で受け取る)。 */
	struct RenderSceneUpdateResult final
	{
		uint64_t sequence{ 0 };
		bool rejected{ false }; // sceneEpoch 不一致で捨てた
	};
}
