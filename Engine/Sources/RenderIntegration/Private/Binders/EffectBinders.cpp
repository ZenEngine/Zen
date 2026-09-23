#include "BinderCommon.h"
#include <algorithm> // std::clamp(Input の飽和変換)
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/EffectFeature.h>
#include <ZnEngine/Components/EffectComponent.h>
#include <ZnEngine/Assets/ResEffect.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Reflection/Cast.h>

#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		/**
		* EffectComponent → EffectFeature(Docs/Design/EffectSystem.md §7)。
		* 資産(ResEffect)の中身を EffectDesc に詰めて渡す(Renderer は Res* を知らない)。資産の差し替え(ホットリロード)は
		* Rebuild = 最初から再生。transform の変化は Sync のたびに UpdateState で送る。
		*/
		class EffectRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit EffectRenderBinder(const RenderBindContext& context)
				: _context{ context }
				, _feature{ context.scene.GetEffectFeature() }
			{
			}

			~EffectRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return EffectComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
			{
				EffectComponent& component{ *Cast<EffectComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				State& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;

				TResourcePtr<ResEffect> effect{ component.GetEffect() };
				binding.effectId = effect.GetResourceId();
				if (!binding.effectId.IsValid())
				{
					ReleaseInstance(binding);
					binding.unresolved = false;
					return ComponentSyncResult::Tracked;
				}
				// 正本を引いて component へ書き戻す(reload 追従)。未ロードは Ready 通知で再同期。
				TResourcePtr<ResEffect> fresh{ _context.resources.TryGet<ResEffect>(ResourceId{ binding.effectId }) };
				if (fresh && fresh.Get() != effect.Get())
				{
					effect = std::move(fresh);
					component.SetEffect(effect);
				}
				const ResEffect* resource{ effect ? effect.Get() : nullptr };
				if (resource == nullptr || !resource->IsLoaded())
				{
					binding.unresolved = true;
					return ComponentSyncResult::Tracked;
				}
				binding.unresolved = false;

				EffectInstanceState instance{};
				instance.localToWorld = state.transform;
				instance.seed = component.GetSeed() != 0
					? static_cast<uint32_t>(component.GetSeed())
					: static_cast<uint32_t>(componentHandle * 0x9E3779B97F4A7C15ull >> 32) | 1u;
				instance.playing = component.GetPlaying();

				if (binding.instance == EffectHandle{} || binding.builtFrom != resource)
				{
					std::vector<EffectPartDesc> parts{};
					std::vector<std::byte> inputs{};
					const EffectDesc desc{ BuildDesc(*resource, parts, inputs) };
					if (binding.instance == EffectHandle{})
					{
						binding.instance = _feature.Acquire(desc, instance);
						ZEN_LOG(LogRenderSceneBinder, Info, u8"Effect を結線しました: guid={Guid} parts={Parts}",
							binding.effectId.ToString().c_str(), static_cast<uint32_t>(parts.size()));
					}
					else
					{
						_feature.Rebuild(binding.instance, desc);
						_feature.UpdateState(binding.instance, instance);
					}
					binding.builtFrom = resource;
					binding.inputsDirty = true; // 作り直した Input 領域は既定値に戻っている
				}
				else
				{
					_feature.UpdateState(binding.instance, instance);
				}

				// Input の上書き(変わったときだけ。GPU 実体を作り直したら全部入れ直す)。
				if (binding.appliedInputVersion != component.GetInputVersion() || binding.inputsDirty)
				{
					ApplyInputs(*resource, component, binding.instance);
					binding.appliedInputVersion = component.GetInputVersion();
					binding.inputsDirty = false;
				}
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					ReleaseInstance(it->second);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseInstance(binding);
				}
				_bindings.clear();
			}

			void CollectAffectedEntities(const RenderAssetChange& change, std::vector<uint64_t>& out) override
			{
				for (const auto& [componentHandle, binding] : _bindings)
				{
					bool affected{ false };
					switch (change.kind)
					{
					case RenderAssetChange::Kind::Ready:
						affected = change.typeId == ResEffect::kTypeId && binding.unresolved && binding.effectId == change.id;
						break;
					case RenderAssetChange::Kind::Reloaded:
						affected = change.typeId == ResEffect::kTypeId && binding.effectId == change.id;
						break;
					case RenderAssetChange::Kind::PathRegistered:
						affected = binding.unresolved;
						break;
					}
					if (affected)
					{
						out.push_back(binding.entityRaw);
					}
				}
			}

		private:
			struct State final
			{
				EffectHandle instance{};
				const ResEffect* builtFrom{ nullptr }; // GPU 実体を作った資産(差し替わったら作り直す)
				Guid effectId{};
				uint64_t entityRaw{ 0 };
				bool unresolved{ false };
				uint32_t appliedInputVersion{ 0 };
				bool inputsDirty{ true };
			};

			/**
			* ゲームから渡した値(種類 + ビット)を、資産の Input の型の 16B スロットの中身へ変換する(変換はここ 1 か所)。
			* 同じ種類同士(int → int など)はビットのまま。型が違うときだけ変換し、整数への変換は飽和させる
			* (float → int は切り捨て・NaN は 0。負の数 → uint は 0)。資産の型: 0..3 = float..float4、4 = int、5 = uint、6 = bool。
			*/
			static void ConvertInput(const EffectInputValue& input, const uint32_t slotType, uint32_t (&out)[4])
			{
				out[0] = out[1] = out[2] = out[3] = 0u;
				const auto asDouble = [&input]() -> double
				{
					switch (input.kind)
					{
					case EffectInputKind::Int: return static_cast<double>(static_cast<int32_t>(input.bits[0]));
					case EffectInputKind::Uint: return static_cast<double>(input.bits[0]);
					case EffectInputKind::Bool: return input.bits[0] != 0u ? 1.0 : 0.0;
					default: return static_cast<double>(input.AsFloat(0));
					}
				};
				if (slotType <= 3u) // float 系
				{
					if (input.kind == EffectInputKind::Float)
					{
						std::memcpy(out, input.bits, sizeof(out));
						return;
					}
					const float f{ static_cast<float>(asDouble()) };
					std::memcpy(&out[0], &f, sizeof(f));
					return;
				}
				if (slotType == 6u) // bool
				{
					out[0] = asDouble() != 0.0 ? 1u : 0u;
					return;
				}
				if (slotType == 4u && input.kind == EffectInputKind::Int)
				{
					out[0] = input.bits[0];
					return;
				}
				if (slotType == 5u && input.kind == EffectInputKind::Uint)
				{
					out[0] = input.bits[0];
					return;
				}
				double v{ asDouble() };
				if (v != v)
				{
					v = 0.0; // NaN
				}
				if (slotType == 4u)
				{
					v = std::clamp(v, -2147483648.0, 2147483647.0);
					out[0] = static_cast<uint32_t>(static_cast<int32_t>(v));
				}
				else
				{
					v = std::clamp(v, 0.0, 4294967295.0);
					out[0] = static_cast<uint32_t>(v);
				}
			}

			/** 上書きされた Input を、資産の Input の型に合わせて 16B スロットへ書く。資産に無い名前は無視する。 */
			void ApplyInputs(const ResEffect& effect, const EffectComponent& component, EffectHandle instance)
			{
				for (const EffectInputValue& input : component.GetInputs())
				{
					const EffectProductInput* slot{ effect.FindInput(input.nameHash) };
					if (slot == nullptr)
					{
						continue;
					}
					uint32_t bits[4]{};
					ConvertInput(input, slot->type, bits);
					float value[4]{};
					std::memcpy(value, bits, sizeof(value));
					_feature.SetInput(instance, slot->offset, value);
				}
			}

			void ReleaseInstance(State& binding)
			{
				if (binding.instance != EffectHandle{})
				{
					_feature.Release(binding.instance);
					binding.instance = {};
				}
				binding.builtFrom = nullptr;
			}

			/** ResEffect → EffectDesc(parts / inputs は呼び出し側が持つ一時領域。Acquire / Rebuild の間だけ有効)。 */
			static EffectDesc BuildDesc(const ResEffect& effect, std::vector<EffectPartDesc>& parts, std::vector<std::byte>& inputs)
			{
				const Span<const EffectProductPart> productParts{ effect.Parts() };
				parts.clear();
				parts.reserve(productParts.size());
				for (uint32_t i = 0; i < productParts.size(); ++i)
				{
					const EffectProductPart& p{ productParts[i] };
					EffectPartDesc desc{};
					desc.capacity = p.capacity;
					desc.particleBufferBytes = p.particleBufferBytes;
					desc.displayBufferBytes = p.displayBufferBytes;
					desc.listBufferBytes = p.listBufferBytes;
					desc.params = effect.PartParams(i);
					desc.updateKernel = effect.PartKernelBytes(i, ResEffect::PartKernel::Update);
					desc.initKernel = effect.PartKernelBytes(i, ResEffect::PartKernel::Init);
					desc.evaluateKernel = effect.PartKernelBytes(i, ResEffect::PartKernel::Evaluate);
					desc.displayPosition = p.displayPosition;
					desc.displayColor = p.displayColor;
					desc.displaySize = p.displaySize;
					desc.displayRotation = p.displayRotation;
					desc.displayVelocity = p.displayVelocity;
					desc.facing = p.facing;
					desc.softFadeDistance = p.softFadeDistance;
					parts.push_back(desc);
				}

				// Input の既定値(16B スロット。float 系は 4 成分、int / uint / bool は先頭の値を整数で)。
				inputs.assign(effect.InputBlockBytes(), std::byte{ 0 });
				for (const EffectProductInput& input : effect.Inputs())
				{
					if (input.type <= 3u) // Float .. Float4
					{
						const float values[4]{ input.defaultX, input.defaultY, input.defaultZ, input.defaultW };
						std::memcpy(inputs.data() + input.offset, values, sizeof(values));
					}
					else
					{
						const uint32_t value{ input.type == 4u
							? static_cast<uint32_t>(static_cast<int32_t>(input.defaultX))
							: static_cast<uint32_t>(input.defaultX > 0.0f ? input.defaultX : 0.0f) };
						std::memcpy(inputs.data() + input.offset, &value, sizeof(value));
					}
				}

				EffectDesc desc{};
				desc.parts = Span<const EffectPartDesc>{ parts.data(), parts.size() };
				desc.inputBlockBytes = effect.InputBlockBytes();
				desc.inputDefaults = Span<const std::byte>{ inputs.data(), inputs.size() };
				desc.boundsMin = effect.BoundsMin();
				desc.boundsMax = effect.BoundsMax();
				desc.channelCount = effect.ChannelCount();
				desc.channelCapacity = effect.ChannelCapacity();
				desc.maxGeneration = effect.MaxGeneration();
				return desc;
			}

			const RenderBindContext& _context;
			EffectFeature& _feature;
			std::unordered_map<uint64_t, State> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateEffectRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<EffectRenderBinder>(context);
	}
}
