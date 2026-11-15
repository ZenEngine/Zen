#include "BinderCommon.h"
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
		* LightComponent(Point / Spot / Directional 派生)→ 所有 packet(RenderSceneUpdate の種類ごとの配列)。
		* 基底型で登録するので派生 3 種を 1 binder が受け、kind(クラス型=同一 ComponentHandle の間は不変)で
		* 積む先を使い分ける。
		*
		* **feature を直接呼ばない**(§7-4 の段 1): World を読んで値だけの状態(PointLightState 等)を作り、context.update に積む。
		* 描画側の feature ハンドルは持たず、producer 側の RenderObjectId だけを持つ。適用(Acquire / Update /
		* Release の判断と feature 呼び出し)は 各ライトの Feature(ApplyChanges)。
		*/
		class LightRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit LightRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~LightRenderBinder() override
			{
				ReleaseAll(); // Remove を積むだけ(流すのは core の ApplyPendingUpdate)
			}

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return LightComponent::StaticTypeInfo();
			}

			// kind は見ない: ライトの packet は値だけ(資産の解決が無い)で、位置・向きもレコードの一部。姿勢だけの変更でも
			// 同じ状態を丸ごと作るのが最も安い(姿勢だけの packet を別に設けると適用側に部分更新の併合が要る)。
			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				LightComponent& component{ *Cast<LightComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				const LinearColor color{ component.GetColor() };

				// 物理光量(Directional=lux / Point・Spot=cd)を FP16 の HDR バッファ/スカイ LUT が扱える内部レンジへ
				// 落とすプリ露出。最終的な明るさは自動露出が決めるので、ここは「桁を FP16 に収める」固定係数。
				// 太陽ディスク・スカイ・直接光・パストレーサは全てこの GpuLight 値を読むため、係数は LightUnits.h の
				// 1 箇所で全経路(自動露出の物理 EV100 換算を含む)と整合する。
				const float intensity{ component.GetIntensity() * kLightPreExposure };

				// ライトの種類は component のクラスで決まり、同じ ComponentHandle の間は変わらない(ID の空間は種類ごと)。
				const LightKind lightKind{ component.GetLightKind() };
				Binding& binding{ _bindings[componentHandle] }; // 既存 or 新規(無効)
				if (!binding.object.IsValid())
				{
					binding.kind = lightKind;
					binding.object = Allocator(lightKind).Allocate();
				}
				const RenderObjectId object{ binding.object };

				const bool castShadows{ component.GetCastShadows() };

				if (lightKind == LightKind::Point)
				{
					PointLightState& light{ _context.update.pointLights.states.emplace_back() };
					light.object = object;
					light.castShadows = castShadows;
					GpuPointLight& record{ light.light };
					record.color[0] = color.GetR();
					record.color[1] = color.GetG();
					record.color[2] = color.GetB();
					record.intensity = intensity;
					std::memcpy(record.position, &state.translation, sizeof(record.position));
					record.radius = Cast<PointLightComponent>(&component)->GetAttenuationRadius();
					record.sourceRadius = (std::max)(0.0f, Cast<PointLightComponent>(&component)->GetSourceRadius());
				}
				else if (lightKind == LightKind::Spot)
				{
					const SpotLightComponent* spot{ Cast<SpotLightComponent>(&component) };
					SpotLightState& light{ _context.update.spotLights.states.emplace_back() };
					light.object = object;
					light.castShadows = castShadows;
					GpuSpotLight& record{ light.light };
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
				}
				else
				{
					DirectionalLightState& light{ _context.update.directionalLights.states.emplace_back() };
					light.object = object;
					light.castShadows = castShadows;
					GpuDirectionalLight& record{ light.light };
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
				ReleaseObject(it->second);
				_bindings.erase(it);
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseObject(binding);
				}
				_bindings.clear();
			}

		private:
			struct Binding final
			{
				RenderObjectId object{};
				LightKind kind{ LightKind::Point }; // object が有効な間だけ意味を持つ
			};

			[[nodiscard]] RenderObjectIdAllocator& Allocator(const LightKind kind) const noexcept
			{
				return kind == LightKind::Point ? _context.objectIds.pointLights
					: kind == LightKind::Spot ? _context.objectIds.spotLights : _context.objectIds.directionalLights;
			}

			void ReleaseObject(const Binding& binding)
			{
				if (!binding.object.IsValid())
				{
					return;
				}
				std::vector<RenderObjectId>& removes{ binding.kind == LightKind::Point ? _context.update.pointLights.removes
					: binding.kind == LightKind::Spot ? _context.update.spotLights.removes : _context.update.directionalLights.removes };
				removes.push_back(binding.object);
				Allocator(binding.kind).Release(binding.object); // index は次の同期点まで保留(同 packet 内の再利用なし)
			}

			const RenderBindContext& _context;
			std::unordered_map<uint64_t, Binding> _bindings{}; // ComponentHandle → producer 側 ID
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateLightRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<LightRenderBinder>(context);
	}
}
