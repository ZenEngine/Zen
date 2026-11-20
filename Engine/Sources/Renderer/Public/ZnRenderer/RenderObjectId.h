#pragma once
#include <cstdint>

namespace zen
{
	/**
	* 描画物の ID。**ゲーム側(結線層)が採番する**: 描画側のデータに触らずに振れるので、sim と描画を重ねても
	* 「作る」と同じ同期点で ID が決まる(採番台帳はゲーム側だけが触る = ロックが要らない)。描画側は、種類ごとの Feature が
	* ID → 自分の内部ハンドルの表(RenderObjectTable)を持つ。
	*
	* ID の空間は**種類ごと**で、種類は**型**(Tag)で区別する: 同じ {index, generation} でも、ポイントライトの ID と静的メッシュの ID は
	* 別の型 = 取り違えはコンパイルエラーになる(節・状態・採番台帳・Feature の表が、自分の種類の ID 型だけを受け取る)。
	* scene の区別は ID に入れない(packet が宛先の scene の世代を持つ)。
	* generation は index の再利用への遅着を弾くための世代(0 = 無効)。
	*/
	template<class Tag>
	struct TRenderObjectId final
	{
		uint32_t index{ 0 };
		uint32_t generation{ 0 };

		[[nodiscard]] bool IsValid() const noexcept { return generation != 0; }
		[[nodiscard]] bool operator==(const TRenderObjectId& other) const noexcept
		{
			return index == other.index && generation == other.generation;
		}
	};

	// 種類ごとの ID 型(Tag は宣言だけ)。
	using PointLightObjectId = TRenderObjectId<struct PointLightObjectTag>;
	using SpotLightObjectId = TRenderObjectId<struct SpotLightObjectTag>;
	using DirectionalLightObjectId = TRenderObjectId<struct DirectionalLightObjectTag>;
	using StaticMeshObjectId = TRenderObjectId<struct StaticMeshObjectTag>;
	using SkinnedMeshObjectId = TRenderObjectId<struct SkinnedMeshObjectTag>;
	using FogVolumeObjectId = TRenderObjectId<struct FogVolumeObjectTag>;
	using ReflectionProbeObjectId = TRenderObjectId<struct ReflectionProbeObjectTag>;
	using DecalObjectId = TRenderObjectId<struct DecalObjectTag>;
	using OceanObjectId = TRenderObjectId<struct OceanObjectTag>;
	using TerrainObjectId = TRenderObjectId<struct TerrainObjectTag>;
	using RiverObjectId = TRenderObjectId<struct RiverObjectTag>;
	using SplineMeshObjectId = TRenderObjectId<struct SplineMeshObjectTag>;
	using HairGroomObjectId = TRenderObjectId<struct HairGroomObjectTag>;       // グルーム(GPU の点・ストランド表。インスタンスが共有する)
	using HairInstanceObjectId = TRenderObjectId<struct HairInstanceObjectTag>;
	using EffectObjectId = TRenderObjectId<struct EffectObjectTag>;
	using FoliageScatterObjectId = TRenderObjectId<struct FoliageScatterObjectTag>; // 散布 / ペイント / 焼き込み配置 / 実行時生成の範囲 1 つ
}
