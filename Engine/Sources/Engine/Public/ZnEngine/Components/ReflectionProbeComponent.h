#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Math/Vector3.h>

namespace zen
{
	/** 反射プローブの影響形状。エンティティ回転は Box の向きに追従する(Sphere は回転不変)。 */
	ZNENUM()
	enum class ReflectionProbeShape : uint8_t
	{
		Sphere = 0, // 中心 + 影響半径(_influenceRadius)
		Box,        // 中心 + ハーフエクステント(_boxExtents。エンティティ回転で向く)
	};

	/**
	* ローカル反射プローブ(IBL)コンポーネント。エンティティ位置(sibling TransformComponent)から
	* シーンを 6 面キャプチャし、SH9 + GGX プリフィルタ(BC6H 圧縮)へ焼く。ライティングは
	* **影響形状(Sphere/Box)内で重み上位 2 プローブをブレンド**し、範囲外はスカイ IBL へフェードする
	* (最大 8 プローブ。ブレンド重みは縁から _transitionDistance 幅で 0 へ落ちる)。
	*
	* 配置/移動(= binder の再同期)でその位置に one-shot キャプチャが要求される(高コストなので毎フレームは
	* 焼かない。複数プローブは 1 フレーム 1 個ずつ順に焼かれる)。形状/範囲だけの変更は再キャプチャしない。
	* 描画側は Renderer の ReflectionProbeFeature、結線は RenderSceneBinder::SyncReflectionProbe。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Rendering/Reflection Probe")
	class ZNENGINE_API ReflectionProbeComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] ReflectionProbeShape GetShape() const noexcept { return _shape; }
		[[nodiscard]] float GetInfluenceRadius() const noexcept { return _influenceRadius; }
		[[nodiscard]] const Vector3f& GetBoxExtents() const noexcept { return _boxExtents; }
		[[nodiscard]] float GetTransitionDistance() const noexcept { return _transitionDistance; }
		[[nodiscard]] float GetBrightness() const noexcept { return _brightness; }
		[[nodiscard]] const Vector3f& GetCaptureOffset() const noexcept { return _captureOffset; }

		void SetShape(ReflectionProbeShape shape) noexcept { _shape = shape; MarkChanged(); }
		void SetInfluenceRadius(float radius) noexcept { _influenceRadius = radius; MarkChanged(); }
		void SetBoxExtents(const Vector3f& extents) noexcept { _boxExtents = extents; MarkChanged(); }
		void SetTransitionDistance(float distance) noexcept { _transitionDistance = distance; MarkChanged(); }
		void SetBrightness(float brightness) noexcept { _brightness = brightness; MarkChanged(); }
		void SetCaptureOffset(const Vector3f& offset) noexcept { _captureOffset = offset; MarkChanged(); }

	private:
		ZNPROPERTY()
		ReflectionProbeShape _shape{ ReflectionProbeShape::Sphere };

		// 影響半径(m)。Sphere のみ使用。
		ZNPROPERTY()
		float _influenceRadius{ 5.0f };

		// ハーフエクステント(m)。Box のみ使用(エンティティ回転で向く)。
		ZNPROPERTY()
		Vector3f _boxExtents{ 5.0f, 5.0f, 5.0f };

		// 影響境界の内側でブレンド重みを 1→0 に落とすフェード幅(m)。
		ZNPROPERTY()
		float _transitionDistance{ 1.0f };

		// 映り込みの明度係数(キャプチャ結果に乗算。1=そのまま)。
		ZNPROPERTY()
		float _brightness{ 1.0f };

		// キャプチャ点のオフセット(エンティティローカル)。影響形状の中心はエンティティ位置のまま、
		// 撮影位置だけをずらす(家具に埋まった中心から撮ると壊れる場合の逃がし)。
		ZNPROPERTY()
		Vector3f _captureOffset{ 0.0f, 0.0f, 0.0f };
	};
}
