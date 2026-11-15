#pragma once
#include <ZnEngine/Entity/EntityComponent.h>

namespace zen
{
	/**
	* 場面の風(植生の揺れ)を場面のデータとして持つ(Docs/Design/Foliage.md M4)。1 ワールドに 1 つ置く想定
	* (複数あれば最後に同期されたものが勝つ。SkyLightComponent と同じ)。
	* 無ければ描画は既定の風(強さ 1・速さ 1・+X 向き・ガスト 0.5)で揺らす = 部品を置いていないレベルの見た目は変わらない。
	* 風向は**この Entity の向き**(前方 = −Z を水平面へ落とした向き。ディレクショナルライトと同じ規約)。真上 / 真下を
	* 向いていて水平成分が無いときは +X。
	* 描画側は RenderScene の風の設定(結線は RenderIntegration の WindRenderBinder)。局所的な力(爆風など)は扱わない。
	*/
	ZNCLASS(RequireComponent = TransformComponent, DisallowMultiple, AddComponentMenu = "Rendering/Environment/Wind")
	class ZNENGINE_API WindComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float GetStrength() const noexcept { return _strength; }
		void SetStrength(float value) noexcept { _strength = value; MarkChanged(); }
		[[nodiscard]] float GetSpeed() const noexcept { return _speed; }
		void SetSpeed(float value) noexcept { _speed = value; MarkChanged(); }
		[[nodiscard]] float GetGust() const noexcept { return _gust; }
		void SetGust(float value) noexcept { _gust = value; MarkChanged(); }

	protected:
		/** 風の強さ(揺れの振幅の倍率。0 = 無風)。 */
		ZNPROPERTY()
		float _strength{ 1.0f };

		/** 風の速さ(揺れの周波数の倍率)。 */
		ZNPROPERTY()
		float _speed{ 1.0f };

		/** ガスト(脈動の深さ。0 = 一定 〜 1 = 強く脈打つ)。 */
		ZNPROPERTY()
		float _gust{ 0.5f };
	};
}
