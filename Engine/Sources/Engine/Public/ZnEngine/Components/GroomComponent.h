#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResGroom.h> // TResourcePtr<ResGroom> は kTypeId/基底に完全型が要る
#include <ZnCore/Math/Color.h>

namespace zen
{
	/**
	* ストランドの髪(グルーム)コンポーネント(Docs/Design/StrandHair.md §3)。エンティティの変換(sibling
	* TransformComponent)でグルームを置く。頭に付けるときは、頭の関節に追従するエンティティの子にする。
	*
	* - 描画側は Renderer の HairFeature + Hair ノード、結線は RenderIntegration の GroomRenderBinder。
	* - 色と粗さはコンポーネントの値(マテリアル・属性キャッシュが入るまでの仮置き。§5.4)。
	* - 未: GroomBinding(皮膚への束縛)・シミュレーション・マテリアル上書き・LOD の偏り・衝突体。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Rendering/Groom")
	class ZNENGINE_API GroomComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TResourcePtr<ResGroom>& GetGroom() const noexcept { return _groom; }
		[[nodiscard]] float GetWidthScale() const noexcept { return _widthScale; }
		[[nodiscard]] const LinearColor& GetBaseColor() const noexcept { return _baseColor; }
		[[nodiscard]] float GetRoughness() const noexcept { return _roughness; }
		[[nodiscard]] float GetSpecularScale() const noexcept { return _specularScale; }
		[[nodiscard]] float GetShadowStrength() const noexcept { return _shadowStrength; }
		[[nodiscard]] float GetScatter() const noexcept { return _scatter; }

		void SetGroom(const TResourcePtr<ResGroom>& groom) { _groom = groom; MarkChanged(); }
		void SetWidthScale(float scale) noexcept { _widthScale = scale; MarkChanged(); }
		void SetBaseColor(const LinearColor& color) noexcept { _baseColor = color; MarkChanged(); }
		void SetRoughness(float roughness) noexcept { _roughness = roughness; MarkChanged(); }
		void SetSpecularScale(float scale) noexcept { _specularScale = scale; MarkChanged(); }
		void SetShadowStrength(float strength) noexcept { _shadowStrength = strength; MarkChanged(); }
		void SetScatter(float scatter) noexcept { _scatter = scatter; MarkChanged(); }

	private:
		// グルーム資産(Zen.Groom)。未設定なら何も描かない。
		ZNPROPERTY()
		TResourcePtr<ResGroom> _groom{};
		// 毛の太さの倍率(資産の半径に掛ける)。
		ZNPROPERTY()
		float _widthScale{ 1.0f };
		// 髪色(透過光・内部反射に乗る色)。
		ZNPROPERTY()
		LinearColor _baseColor{ 0.35f, 0.2f, 0.1f, 1.0f };
		// 縦方向の粗さ(ハイライトの幅)。
		ZNPROPERTY()
		float _roughness{ 0.4f };
		// 表面の反射(白いハイライト)の倍率。
		ZNPROPERTY()
		float _specularScale{ 1.0f };
		// 髪が落とす太陽の影の濃さ(0 = 影を作らない)。
		ZNPROPERTY()
		float _shadowStrength{ 1.0f };
		// 多重散乱(髪の中での光の広がり・色づき)と自己遮蔽・環境光の強さ(0 = 単一散乱だけ)。
		ZNPROPERTY()
		float _scatter{ 1.0f };
	};
}
