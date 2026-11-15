#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuLight.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 描画物の producer 側 ID(結線層が採番。描画側の対応表が feature ハンドルへ解決する)。
	* generation は index 再利用への遅着更新を弾くための世代(0 = 無効)。1 component が複数持てる。
	*/
	struct RenderObjectId final
	{
		uint32_t index{ 0 };
		uint32_t generation{ 0 };

		[[nodiscard]] bool IsValid() const noexcept { return generation != 0; }
		[[nodiscard]] bool operator==(const RenderObjectId& other) const noexcept
		{
			return index == other.index && generation == other.generation;
		}
	};

	// ---- 描画物の「今の状態」(同期点で確定した値。資産参照なし)。種類ごとに 1 つの型 ----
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
	* 同期点 1 回ぶんの描画シーン更新(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-4)。
	* **所有データだけ**を持つ(World / Component / Resource へのポインタは載せない)= 適用側は
	* Engine を知らずに処理でき、そのままキューに積んで別の位相で適用できる。
	*
	* 種類ごとの配列で持つ(変わった物だけが載る)。適用順(RenderSceneApplier::Apply)は
	* **removes → 種類ごとの状態(宣言順)** で固定。同じ packet の中で index を再利用しない(producer 側の
	* RenderObjectIdAllocator が解放 index を次の同期点まで保留する)ので、removes が同 packet の状態を消すことは起きない。
	*/
	struct RenderSceneUpdate final
	{
		uint64_t sequence{ 0 };   // 同期点の連番(producer が採番。適用順・遅着判定)
		uint64_t sceneEpoch{ 0 }; // 宛先 RenderScene の世代(不一致 = 破棄済み scene 宛て = 丸ごと捨てる)
		std::vector<RenderObjectId> removes{}; // 外す描画物
		std::vector<PointLightState> pointLights{};
		std::vector<SpotLightState> spotLights{};
		std::vector<DirectionalLightState> directionalLights{};

		[[nodiscard]] bool IsEmpty() const noexcept
		{
			return removes.empty() && pointLights.empty() && spotLights.empty() && directionalLights.empty();
		}

		/** 中身を空にする(確保済みの容量は残す。連番と宛先の世代は変えない)。 */
		void Clear() noexcept
		{
			removes.clear();
			pointLights.clear();
			spotLights.clear();
			directionalLights.clear();
		}
	};

	/** 適用側 → producer の帰還(同期点で受け取る)。 */
	struct RenderSceneUpdateResult final
	{
		uint64_t sequence{ 0 };
		bool rejected{ false };                     // sceneEpoch 不一致で捨てた
		std::vector<RenderObjectId> unresolved{};   // 資産が解決できなかった描画物(ライトでは常に空)
	};
}
