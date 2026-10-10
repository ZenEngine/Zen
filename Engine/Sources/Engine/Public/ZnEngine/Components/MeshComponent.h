#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnCore/Containers/Array.h>

namespace zen
{

	ZNCLASS(RequireComponent = TransformComponent)
	class ZNENGINE_API MeshComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		/**
		* slot ごとの上書きマテリアル(index = materialSlot)。
		* 無効 Guid / 範囲外の slot は既定マテリアルで描く。描画結線(WorldRenderBinding)が
		* 解決結果(TResourcePtr の解決ポインタ)を書き戻してキャッシュするため可変参照も公開する。
		*/
		[[nodiscard]] const TArray<TResourcePtr<ResMaterial>>& OverrideMaterials() const noexcept { return _overrideMaterials; }
		[[nodiscard]] TArray<TResourcePtr<ResMaterial>>& OverrideMaterials() noexcept { return _overrideMaterials; }

	private:
		// スロット(メッシュが決める数と順序)ごとの上書き。Prefab の上書きはスロット番号で記録する(FixedSlots)。
		ZNPROPERTY(FixedSlots)
		TArray<TResourcePtr<ResMaterial>> _overrideMaterials{};
	};
}