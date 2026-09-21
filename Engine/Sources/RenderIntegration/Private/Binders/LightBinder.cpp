#include "BinderCommon.h"
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/LightUnits.h> // kLightPreExposure(物理光量 → FP16 内部レンジ)
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians(正典)
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace zen
{
	namespace
	{
		/**
		* LightComponent(Point / Spot / Directional 派生)→ 各 light feature。基底型で登録するので派生 3 種を
		* 1 binder が受け、kind(クラス型=同一 ComponentHandle の間は不変)で feature を使い分ける。
		*/
		class LightRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit LightRenderBinder(const RenderBindContext& context)
				: _pointLights{ context.scene.GetPointLightFeature() }
				, _spotLights{ context.scene.GetSpotLightFeature() }
				, _directionalLights{ context.scene.GetDirectionalLightFeature() }
			{
			}

			~LightRenderBinder() override
			{
				ReleaseAll();
			}

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return LightComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
			{
				LightComponent& component{ *Cast<LightComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				const LinearColor color{ component.GetColor() };
				const bool castShadows{ component.GetCastShadows() };
				const auto found{ _bindings.find(componentHandle) };

				// 物理光量(Directional=lux / Point・Spot=cd)を FP16 の HDR バッファ/スカイ LUT が扱える内部レンジへ
				// 落とすプリ露出。最終的な明るさは自動露出が決めるので、ここは「桁を FP16 に収める」固定係数。
				// 太陽ディスク・スカイ・直接光・パストレーサは全てこの GpuLight 値を読むため、係数は LightUnits.h の
				// 1 箇所で全経路(自動露出の物理 EV100 換算を含む)と整合する。
				const float intensity{ component.GetIntensity() * kLightPreExposure };

				if (component.GetLightKind() == LightKind::Point)
				{
					GpuPointLight record{};
					record.color[0] = color.GetR();
					record.color[1] = color.GetG();
					record.color[2] = color.GetB();
					record.intensity = intensity;
					std::memcpy(record.position, &state.translation, sizeof(record.position));
					record.radius = Cast<PointLightComponent>(&component)->GetAttenuationRadius();
					record.sourceRadius = (std::max)(0.0f, Cast<PointLightComponent>(&component)->GetSourceRadius());
					if (found == _bindings.end())
					{
						State& binding{ _bindings[componentHandle] };
						binding.kind = LightKind::Point;
						binding.point = _pointLights.AcquireLight(record, castShadows);
					}
					else
					{
						_pointLights.UpdateLight(found->second.point, record, castShadows);
					}
				}
				else if (component.GetLightKind() == LightKind::Spot)
				{
					const SpotLightComponent* spot{ Cast<SpotLightComponent>(&component) };
					GpuSpotLight record{};
					record.color[0] = color.GetR();
					record.color[1] = color.GetG();
					record.color[2] = color.GetB();
					record.intensity = intensity;
					std::memcpy(record.position, &state.translation, sizeof(record.position));
					record.radius = spot->GetAttenuationRadius();
					record.sourceRadius = (std::max)(0.0f, spot->GetSourceRadius());
					// 円錐の進行方向 = 回転 × forward(-Z)(Directional と同じ規約)。
					const Vector3f direction{ state.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
					std::memcpy(record.direction, &direction, sizeof(record.direction));
					// 角度の正規化: outer ∈ [1°, 89°](90° 以上はシャドウ投影が退化)、inner は outer 未満
					// (inner ≥ outer だと smoothstep(cosOuter, cosInner, x) が反転/0 割 = 中心が暗いリング状の円錐)。
					const float outerDeg{ std::fmin(std::fmax(spot->GetOuterConeAngle(), 1.0f), 89.0f) };
					const float innerDeg{ std::fmin(std::fmax(spot->GetInnerConeAngle(), 0.0f), outerDeg - 0.5f) };
					record.cosInner = std::cos(Math::DegreesToRadians(innerDeg));
					record.cosOuter = std::cos(Math::DegreesToRadians(outerDeg));
					if (found == _bindings.end())
					{
						State& binding{ _bindings[componentHandle] };
						binding.kind = LightKind::Spot;
						binding.spot = _spotLights.AcquireLight(record, castShadows);
					}
					else
					{
						_spotLights.UpdateLight(found->second.spot, record, castShadows);
					}
				}
				else
				{
					GpuDirectionalLight record{};
					record.color[0] = color.GetR();
					record.color[1] = color.GetG();
					record.color[2] = color.GetB();
					record.intensity = intensity;
					// 光源円盤の角半径(度 → rad。[0°, 10°]。0 = 点方向)。
					record.angularRadius = Math::DegreesToRadians(std::clamp(
						Cast<DirectionalLightComponent>(&component)->GetAngularRadiusDegrees(), 0.0f, 10.0f));
					// 進行方向 = 回転 × forward(-Z)。シェーダは normalize(-direction) を Ldir に使う。
					const Vector3f direction{ state.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
					std::memcpy(record.direction, &direction, sizeof(record.direction));
					if (found == _bindings.end())
					{
						State& binding{ _bindings[componentHandle] };
						binding.kind = LightKind::Directional;
						binding.directional = _directionalLights.AcquireLight(record, castShadows);
					}
					else
					{
						_directionalLights.UpdateLight(found->second.directional, record, castShadows);
					}
				}
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				const auto it{ _bindings.find(componentHandle.serial) };
				if (it == _bindings.end())
				{
					return;
				}
				ReleaseHandle(it->second);
				_bindings.erase(it);
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseHandle(binding);
				}
				_bindings.clear();
			}

		private:
			struct State final
			{
				LightKind kind{ LightKind::Directional };
				PointLightHandle point{};
				SpotLightHandle spot{};
				DirectionalLightHandle directional{};
			};

			void ReleaseHandle(const State& binding)
			{
				switch (binding.kind)
				{
				case LightKind::Point: _pointLights.ReleaseLight(binding.point); break;
				case LightKind::Spot: _spotLights.ReleaseLight(binding.spot); break;
				default: _directionalLights.ReleaseLight(binding.directional); break;
				}
			}

			PointLightFeature& _pointLights;
			SpotLightFeature& _spotLights;
			DirectionalLightFeature& _directionalLights;
			std::unordered_map<uint64_t, State> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateLightRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<LightRenderBinder>(context);
	}
}
