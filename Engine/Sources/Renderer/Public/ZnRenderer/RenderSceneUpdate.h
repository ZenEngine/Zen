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

	/** Renderer 側のライト種別(Engine の LightKind とは独立。結線層が写す)。 */
	enum class RenderLightKind : uint8_t
	{
		Point,
		Spot,
		Directional,
	};

	/** ライト 1 件の upsert(値だけ。資産参照なし)。kind に対応するレコードだけ有効。 */
	struct LightUpsert final
	{
		RenderObjectId object{};
		RenderLightKind kind{ RenderLightKind::Directional };
		GpuPointLight point{};
		GpuSpotLight spot{};
		GpuDirectionalLight directional{};
		bool castShadows{ false };
	};

	struct RemoveObject final
	{
		RenderObjectId object{};
	};

	/**
	* 同期点 1 回ぶんの描画シーン更新(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-4)。
	* **所有データだけ**を持つ(World / Component / Resource へのポインタは載せない)= 適用側は
	* Engine を知らずに処理でき、そのままキューに積んで別の位相で適用できる。
	*
	* 適用順(RenderSceneApplier::Apply)は **removes → 各 upsert** で固定。同じ packet の中で index を
	* 再利用しない(producer 側の RenderObjectIdAllocator が解放 index を次の同期点まで保留する)ので、
	* Remove が同 packet の Upsert を消すことは起きない。
	*/
	struct RenderSceneUpdate final
	{
		uint64_t sequence{ 0 };   // 同期点の連番(producer が採番。適用順・遅着判定)
		uint64_t sceneEpoch{ 0 }; // 宛先 RenderScene の世代(不一致 = 破棄済み scene 宛て = 丸ごと捨てる)
		std::vector<RemoveObject> removes{};
		std::vector<LightUpsert> lights{};

		[[nodiscard]] bool IsEmpty() const noexcept { return removes.empty() && lights.empty(); }
	};

	/** 適用側 → producer の帰還(同期点で受け取る)。 */
	struct RenderSceneUpdateResult final
	{
		uint64_t sequence{ 0 };
		bool rejected{ false };                     // sceneEpoch 不一致で捨てた
		std::vector<RenderObjectId> unresolved{};   // 資産が解決できなかった描画物(ライトでは常に空)
	};
}
