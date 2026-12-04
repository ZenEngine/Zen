#include "BinderCommon.h"
#include <ZnRenderer/LightUnits.h> // kLightPreExposure(物理光量 → FP16 内部レンジ)
#include <ZnRenderer/DirectionalLightFeature.h> // コマンドの宛先(メソッドのポインタを積むだけ。呼ばない)
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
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
		* LightComponent(Point / Spot / Directional 派生)→ 描画側へのコマンド(RenderCommandList。§7-7)。
		* 基底型で登録するので派生 3 種を 1 binder が受け、kind(クラス型=同一 ComponentHandle の間は不変)で
		* 積む先を使い分ける。
		*
		* **feature を呼ばない**: World を読んで値だけのレコード(GpuPointLight 等)を作り、context.commands に
		* 「その種類の Feature の Set / Remove」と値を積む。描画側の feature ハンドルは持たず、producer 側の RenderObjectId だけを持つ。
		* 適用(作るか置き換えるかの判断と feature の呼び出し)は、各ライトの Feature(Set / Remove)。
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
				ReleaseAll(); // Remove のコマンドを積むだけ(適用するのは core の ApplyPendingCommands)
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
				// 種類ごとの ID 型を 1 つの binding で持つので、中では番号(index / generation)で覚え、節へ積む所で型を付ける。
				Binding& binding{ _bindings[componentHandle] }; // 既存 or 新規(無効)
				if (binding.generation == 0)
				{
					binding.kind = lightKind;
					if (lightKind == LightKind::Point)
					{
						Remember(binding, _context.objectIds.pointLights.Allocate());
					}
					else if (lightKind == LightKind::Spot)
					{
						Remember(binding, _context.objectIds.spotLights.Allocate());
					}
					else
					{
						Remember(binding, _context.objectIds.directionalLights.Allocate());
					}
				}

				const bool castShadows{ component.GetCastShadows() };

				if (lightKind == LightKind::Point)
				{
					GpuPointLight record{};
					record.color[0] = color.GetR();
					record.color[1] = color.GetG();
					record.color[2] = color.GetB();
					record.intensity = intensity;
					std::memcpy(record.position, &state.translation, sizeof(record.position));
					record.radius = Cast<PointLightComponent>(&component)->GetAttenuationRadius();
					record.sourceRadius = (std::max)(0.0f, Cast<PointLightComponent>(&component)->GetSourceRadius());
					_context.commands.Push<u8"PointLight.Set">(&PointLightFeature::Set,
						PointLightObjectId{ binding.index, binding.generation }, record, castShadows);
				}
				else if (lightKind == LightKind::Spot)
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
					_context.commands.Push<u8"SpotLight.Set">(&SpotLightFeature::Set,
						SpotLightObjectId{ binding.index, binding.generation }, record, castShadows);
				}
				else
				{
					const DirectionalLightComponent* directional{ Cast<DirectionalLightComponent>(&component) };
					GpuDirectionalLight record{};
					record.color[0] = color.GetR();
					record.color[1] = color.GetG();
					record.color[2] = color.GetB();
					record.intensity = intensity;
					// 光源円盤の角半径(度 → rad。[0°, 10°]。0 = 点方向)。
					record.angularRadius = Math::DegreesToRadians(std::clamp(directional->GetAngularRadiusDegrees(), 0.0f, 10.0f));
					// 影の範囲(場面の値。負は 0 に丸める)。
					DirectionalLightShadowSettings shadow{};
					shadow.distance = (std::max)(0.0f, directional->GetShadowDistance());
					shadow.farDistance = (std::max)(0.0f, directional->GetFarShadowDistance());
					shadow.farReceiverHeight = (std::max)(0.0f, directional->GetFarShadowReceiverHeight());
					shadow.farCasterReach = (std::max)(0.0f, directional->GetFarShadowCasterReach());
					// 進行方向 = 回転 × forward(-Z)。シェーダは normalize(-direction) を Ldir に使う。
					const Vector3f direction{ state.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
					std::memcpy(record.direction, &direction, sizeof(record.direction));
					_context.commands.Push<u8"DirectionalLight.Set">(&DirectionalLightFeature::Set,
						DirectionalLightObjectId{ binding.index, binding.generation }, record, castShadows, shadow);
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
				uint32_t index{ 0 };
				uint32_t generation{ 0 };           // 0 = 描画物なし
				LightKind kind{ LightKind::Point }; // generation != 0 の間だけ意味を持つ(この番号がどの種類の ID か)
			};

			template<class IdT>
			static void Remember(Binding& binding, const IdT id) noexcept
			{
				binding.index = id.index;
				binding.generation = id.generation;
			}

			/** 「外す」のコマンドを積んで、番号を台帳へ返す(積んだ順に適用されるので、先に積んだ Set を取り消す必要は無い)。 */
			void ReleaseObject(const Binding& binding)
			{
				if (binding.generation == 0)
				{
					return;
				}
				if (binding.kind == LightKind::Point)
				{
					const PointLightObjectId id{ binding.index, binding.generation };
					_context.commands.Push<u8"PointLight.Remove">(&PointLightFeature::Remove, id);
					_context.objectIds.pointLights.Release(id);
				}
				else if (binding.kind == LightKind::Spot)
				{
					const SpotLightObjectId id{ binding.index, binding.generation };
					_context.commands.Push<u8"SpotLight.Remove">(&SpotLightFeature::Remove, id);
					_context.objectIds.spotLights.Release(id);
				}
				else
				{
					const DirectionalLightObjectId id{ binding.index, binding.generation };
					_context.commands.Push<u8"DirectionalLight.Remove">(&DirectionalLightFeature::Remove, id);
					_context.objectIds.directionalLights.Release(id);
				}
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
