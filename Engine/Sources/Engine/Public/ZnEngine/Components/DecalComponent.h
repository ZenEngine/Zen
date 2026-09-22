#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResTexture.h> // TResourcePtr<ResTexture> は kTypeId/基底に完全型が要る
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	/**
	* デカール(deferred G-Buffer デカール)コンポーネント。エンティティ位置/回転(sibling
	* TransformComponent)を中心とするボックスから**ローカル -Z 方向**へ投影し、G-Buffer の
	* albedo / 法線 / roughness・metallic を書き換える(emissive は対象外=G-Buffer に置き場が無い)。
	*
	* - テクスチャは albedo 必須級(alpha が形状マスク)、normal / ORM(occlusion-roughness-metallic)は任意。
	*   未設定チャンネルは書き換えない。
	* - フェード: ボックス縁のエッジフェード(_edgeFade)+ 投影方向と面法線の角度フェード
	*   (_angleFadeStart/_angleFadeEnd。側面への不自然な引き伸ばし防止)。
	* - 重なりは _sortOrder 昇順で合成(後勝ち。Unity の Decal Projector と同じ意味論)。
	* 描画側は Renderer の DecalFeature + DecalPass、結線は RenderSceneBinder::SyncDecal。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Rendering/Decal")
	class ZNENGINE_API DecalComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TResourcePtr<ResTexture>& GetAlbedo() const noexcept { return _albedo; }
		[[nodiscard]] const TResourcePtr<ResTexture>& GetNormal() const noexcept { return _normal; }
		[[nodiscard]] const TResourcePtr<ResTexture>& GetOrm() const noexcept { return _orm; }
		[[nodiscard]] const Vector3f& GetExtents() const noexcept { return _extents; }
		[[nodiscard]] const LinearColor& GetTint() const noexcept { return _tint; }
		[[nodiscard]] float GetOpacity() const noexcept { return _opacity; }
		[[nodiscard]] float GetEdgeFade() const noexcept { return _edgeFade; }
		[[nodiscard]] float GetAngleFadeStart() const noexcept { return _angleFadeStart; }
		[[nodiscard]] float GetAngleFadeEnd() const noexcept { return _angleFadeEnd; }
		[[nodiscard]] int32_t GetSortOrder() const noexcept { return _sortOrder; }

		void SetAlbedo(const TResourcePtr<ResTexture>& texture) { _albedo = texture; MarkChanged(); }
		void SetNormal(const TResourcePtr<ResTexture>& texture) { _normal = texture; MarkChanged(); }
		void SetOrm(const TResourcePtr<ResTexture>& texture) { _orm = texture; MarkChanged(); }
		void SetExtents(const Vector3f& extents) noexcept { _extents = extents; MarkChanged(); }
		void SetTint(const LinearColor& tint) noexcept { _tint = tint; MarkChanged(); }
		void SetOpacity(float opacity) noexcept { _opacity = opacity; MarkChanged(); }
		void SetEdgeFade(float fade) noexcept { _edgeFade = fade; MarkChanged(); }
		void SetAngleFadeStart(float degrees) noexcept { _angleFadeStart = degrees; MarkChanged(); }
		void SetAngleFadeEnd(float degrees) noexcept { _angleFadeEnd = degrees; MarkChanged(); }
		void SetSortOrder(int32_t order) noexcept { _sortOrder = order; MarkChanged(); }

	private:
		// albedo(rgb=色、a=形状マスク)。未設定なら色は書き換えない(normal/ORM 専用デカール)。
		ZNPROPERTY()
		TResourcePtr<ResTexture> _albedo{};

		// タンジェント空間法線マップ(デカールローカル基底で解釈)。未設定なら法線は書き換えない。
		ZNPROPERTY()
		TResourcePtr<ResTexture> _normal{};

		// occlusion-roughness-metallic(g=roughness / b=metallic)。未設定なら R/M は書き換えない。
		ZNPROPERTY()
		TResourcePtr<ResTexture> _orm{};

		// ボックスのハーフエクステント(m)。z が投影の奥行き(ローカル -Z 方向へ投影)。
		ZNPROPERTY()
		Vector3f _extents{ 0.5f, 0.5f, 0.5f };

		// albedo に乗算する色(a は不透明度に乗算)。
		ZNPROPERTY()
		LinearColor _tint{ 1.0f, 1.0f, 1.0f, 1.0f };

		// 全体の不透明度(0..1)。
		ZNPROPERTY()
		float _opacity{ 1.0f };

		// ボックス縁のフェード幅(m)。縁からこの距離で 1→0 に落とす。
		ZNPROPERTY()
		float _edgeFade{ 0.1f };

		// 角度フェード開始(度)。投影方向と面法線のなす角がこれ以下は減衰なし。
		ZNPROPERTY()
		float _angleFadeStart{ 45.0f };

		// 角度フェード終了(度)。なす角がこれ以上で完全に消える(側面の引き伸ばし防止)。
		ZNPROPERTY()
		float _angleFadeEnd{ 80.0f };

		// 重なりの合成順(昇順=大きいほど後=上に描かれる)。
		ZNPROPERTY()
		int32_t _sortOrder{ 0 };
	};
}
