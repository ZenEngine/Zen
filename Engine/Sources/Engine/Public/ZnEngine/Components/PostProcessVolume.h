#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	/** Volume の形状(局所寸法。中心・回転・スケールは sibling Transform)。 */
	ZNENUM()
	enum class VolumeShapeKind : uint8_t
	{
		Sphere = 0,
		Box,
	};

	/**
	* ポストプロセス Volume(Docs/Design/PostProcessVolume.md §5)。
	*
	* 適用範囲(形状・BlendDistance)と合成の優先(Priority / Weight)だけを持つ**アンカー**。
	* 混ぜる値は同じ Entity に付けた Effect コンポーネント(RenderIntegration の BloomEffect 等)が持つ。
	* Global = 形状を無視して常に効く(背景用。Priority を低く置く)。
	* 形状は Physics に依存しない軽量な幾何: Sphere は uniform scale、Box は Transform の直交軸 × halfExtents。
	* BlendDistance は変換後の表面から測る world 単位の外側距離(内側 = alpha 1、外へ smoothstep で 0)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, DisallowMultiple, AddComponentMenu = "Rendering/Post Process/Post Process Volume")
	class ZNENGINE_API PostProcessVolume : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] bool IsGlobal() const noexcept { return _global; }
		void SetGlobal(const bool global) noexcept { _global = global; MarkChanged(); }
		[[nodiscard]] VolumeShapeKind GetShape() const noexcept { return _shape; }
		void SetShape(const VolumeShapeKind shape) noexcept { _shape = shape; MarkChanged(); }
		[[nodiscard]] float GetRadius() const noexcept { return _radius; }
		void SetRadius(const float radius) noexcept { _radius = radius; MarkChanged(); }
		[[nodiscard]] const Vector3f& GetHalfExtents() const noexcept { return _halfExtents; }
		void SetHalfExtents(const Vector3f& halfExtents) noexcept { _halfExtents = halfExtents; MarkChanged(); }
		[[nodiscard]] float GetBlendDistance() const noexcept { return _blendDistance; }
		void SetBlendDistance(const float distance) noexcept { _blendDistance = distance; MarkChanged(); }
		[[nodiscard]] float GetWeight() const noexcept { return _weight; }
		void SetWeight(const float weight) noexcept { _weight = weight; MarkChanged(); }
		[[nodiscard]] int32_t GetPriority() const noexcept { return _priority; }
		void SetPriority(const int32_t priority) noexcept { _priority = priority; MarkChanged(); }

	private:
		ZNPROPERTY() bool _global{ false };
		ZNPROPERTY() VolumeShapeKind _shape{ VolumeShapeKind::Box };
		ZNPROPERTY() float _radius{ 1.0f };                         // Sphere(局所 m)
		ZNPROPERTY() Vector3f _halfExtents{ 1.0f, 1.0f, 1.0f };     // Box(局所 m)
		ZNPROPERTY() float _blendDistance{ 2.0f };                  // 表面からの外側フェード幅(world m)
		ZNPROPERTY(Keyable) float _weight{ 1.0f };                  // 全体の効き(0..1)
		ZNPROPERTY() int32_t _priority{ 0 };                        // 大きいほど後に適用(勝つ)
	};
}
