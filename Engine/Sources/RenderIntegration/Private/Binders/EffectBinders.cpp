#include "BinderCommon.h"
#include <algorithm> // std::clamp(Input の飽和変換)
#include <ZnRenderer/EffectFeature.h> // EffectPartDesc / EffectRendererDesc(定義の形)
#include <ZnEngine/Components/EffectComponent.h>
#include <ZnEngine/Assets/ResEffect.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResStaticMesh.h> // Mesh Renderer のメッシュ
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderIntegration/RenderResourceBridge.h> // ResolveMaterial(粒をマテリアルで描く)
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
		* EffectComponent → エフェクトの描画物(Docs/Design/EffectSystem.md §7)。
		* **feature を呼ばない**(コマンド。RenderThread_WorldPartition_FastGeo_Review.md §7-7): 同期点では EffectState を
		* コマンドで積むだけ。描画シーンへ書くのは EffectFeature::SetEffect / RemoveEffect。
		* 資産(ResEffect)の中身は、作る時と差し替え(ホットリロード = 最初から再生)の時だけ、**所有コピー**の定義として載せる
		* (適用は同期点の後 = 資産のメモリを指したままにしない)。transform の変化は Sync のたびに instance として送る。
		* Renderer のマテリアル / メッシュ / Input は、変わった分だけを同じ状態に載せる。
		*/
		class EffectRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit EffectRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~EffectRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return EffectComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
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

				EffectState out{};
				out.instance = instance;
				if (!binding.instance.IsValid() || binding.builtFrom != resource)
				{
					// 作る / 資産が差し替わった(作り直して最初から再生): 定義を載せる。
					out.hasDefinition = true;
					BuildDefinition(*resource, out.definition);
					if (!binding.instance.IsValid())
					{
						binding.instance = _context.objectIds.effects.Allocate();
						// エンティティごとに 1 行なので Debug(F-018)。
						ZEN_LOG(LogRenderSceneBinder, Debug, u8"Effect を結線しました: guid={Guid} parts={Parts}",
							binding.effectId.ToString().c_str(), static_cast<uint32_t>(out.definition.parts.size()));
					}
					binding.builtFrom = resource;
					binding.inputsDirty = true; // 作り直した Input 領域は既定値に戻っている
					// 作り直した Renderer は組み込みスプライト・メッシュ無しから始まる = マテリアルとメッシュを入れ直す。
					binding.materialIds.assign(resource->Renderers().size(), Guid{});
					binding.materialsBuilt.assign(resource->Renderers().size(), nullptr);
					binding.meshIds.assign(resource->Renderers().size(), Guid{});
					binding.meshesSent.assign(resource->Renderers().size(), RenderAssetKey{});
					binding.meshPins.assign(resource->Renderers().size(), TResourcePtr<ResStaticMesh>{});
				}
				out.object = binding.instance;

				ResolveMaterials(*resource, binding, out);
				ResolveMeshes(*resource, binding, out);

				// Input の上書き(変わったときだけ。GPU 実体を作り直したら全部入れ直す)。
				if (binding.appliedInputVersion != component.GetInputVersion() || binding.inputsDirty)
				{
					CollectInputs(*resource, component, out);
					binding.appliedInputVersion = component.GetInputVersion();
					binding.inputsDirty = false;
				}
				_context.commands.Push<u8"Effect.Set">(&EffectFeature::SetEffect, std::move(out));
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
						affected = (change.typeId == ResEffect::kTypeId && binding.unresolved && binding.effectId == change.id)
							|| (change.typeId == ResMaterial::kTypeId && binding.materialsPending && UsesMaterial(binding, change.id))
							|| (change.typeId == ResStaticMesh::kTypeId && binding.meshesPending && UsesMesh(binding, change.id));
						break;
					case RenderAssetChange::Kind::Reloaded:
						affected = (change.typeId == ResEffect::kTypeId && binding.effectId == change.id)
							|| (change.typeId == ResMaterial::kTypeId && UsesMaterial(binding, change.id))
							|| (change.typeId == ResStaticMesh::kTypeId && UsesMesh(binding, change.id));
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
				EffectObjectId instance{};             // 描画側の描画物(無効 = 無い)
				const ResEffect* builtFrom{ nullptr }; // 定義を送った資産(差し替わったら作り直す)
				Guid effectId{};
				uint64_t entityRaw{ 0 };
				bool unresolved{ false };
				uint32_t appliedInputVersion{ 0 };
				bool inputsDirty{ true };
				// Renderer ごとのマテリアル(EffectSystem.md §3-2)。materialsBuilt = PSO を入れたときの資産(差し替わったら入れ直す)。
				std::vector<Guid> materialIds{};
				std::vector<const ResMaterial*> materialsBuilt{};
				bool materialsPending{ false }; // 未ロードのマテリアルがある(Ready で再同期)
				// Mesh Renderer のメッシュ(Renderer ごと)。meshesSent = 送ったメッシュのキー(世代が変わったら送り直す)。
				// meshPins = 送った世代の資産のピン(GPU 実体の寿命 = その世代の資産の寿命。描いている間は生かす)。
				std::vector<Guid> meshIds{};
				std::vector<RenderAssetKey> meshesSent{};
				std::vector<TResourcePtr<ResStaticMesh>> meshPins{};
				bool meshesPending{ false };
			};

			[[nodiscard]] static bool UsesMaterial(const State& binding, const Guid& id)
			{
				return std::find(binding.materialIds.begin(), binding.materialIds.end(), id) != binding.materialIds.end();
			}

			[[nodiscard]] static bool UsesMesh(const State& binding, const Guid& id)
			{
				return std::find(binding.meshIds.begin(), binding.meshIds.end(), id) != binding.meshIds.end();
			}

			/** Mesh Renderer のメッシュを解決して、キーを状態に載せる(未ロードは Ready で入れ直す。無効な参照は描かない)。 */
			void ResolveMeshes(const ResEffect& effect, State& binding, EffectState& out)
			{
				const Span<const EffectProductRenderer> renderers{ effect.Renderers() };
				binding.meshIds.resize(renderers.size());
				binding.meshesSent.resize(renderers.size(), RenderAssetKey{});
				binding.meshPins.resize(renderers.size());
				binding.meshesPending = false;
				for (uint32_t i = 0; i < renderers.size(); ++i)
				{
					const Guid id{ renderers[i].kind == 1u ? renderers[i].mesh : Guid{} };
					binding.meshIds[i] = id;
					if (!id.IsValid())
					{
						continue;
					}
					const TResourcePtr<ResStaticMesh> mesh{ _context.resources.TryGet<ResStaticMesh>(ResourceId{ id }) };
					const StaticMeshRenderResource* resource{ mesh ? _context.bridge.ResolveMesh(*mesh) : nullptr };
					if (resource == nullptr)
					{
						binding.meshesPending = true;
						continue;
					}
					// GPU への準備が済んだ物だけをキーで送る(適用側が描画側の資産の表から引く)。
					const RenderAssetKey key{ mesh->SourceGuid(), mesh->Generation() };
					if (binding.meshesSent[i] == key)
					{
						continue;
					}
					out.meshes.push_back(EffectRendererMeshState{ i, key });
					binding.meshesSent[i] = key;
					binding.meshPins[i] = mesh; // 前の世代のピンはここで外れる(差し替えの状態を積んだ後)
				}
			}

			/**
			* Renderer のマテリアルを解決して粒用 PSO を入れる(シミュレーションは作り直さない)。
			* 未ロードは組み込みスプライトのまま描き、Ready で入れ直す。粒用 PS を持たないマテリアル(Opaque / 旧 cooked)も
			* 組み込みスプライトのまま(PSO が無効)。マテリアルのロードは資産の Hard 参照(cook の ImportMap)が起こす。
			*/
			void ResolveMaterials(const ResEffect& effect, State& binding, EffectState& out)
			{
				const Span<const EffectProductRenderer> renderers{ effect.Renderers() };
				binding.materialIds.resize(renderers.size());
				binding.materialsBuilt.resize(renderers.size(), nullptr);
				binding.materialsPending = false;
				for (uint32_t i = 0; i < renderers.size(); ++i)
				{
					const Guid id{ renderers[i].material };
					binding.materialIds[i] = id;
					if (!id.IsValid())
					{
						continue;
					}
					const TResourcePtr<ResMaterial> material{ _context.resources.TryGet<ResMaterial>(ResourceId{ id }) };
					if (!material)
					{
						binding.materialsPending = true;
						continue;
					}
					if (binding.materialsBuilt[i] == material.Get())
					{
						continue;
					}
					const MeshMaterialBinding resolved{ _context.bridge.ResolveMaterial(*material) };
					const rhi::PipelineHandle pipeline{ renderers[i].kind == 1u ? resolved.particleMeshPipeline
						: renderers[i].kind == 2u ? resolved.particleRibbonPipeline : resolved.particlePipeline };
					out.materials.push_back(EffectRendererMaterialState{ i, pipeline, resolved.paramOffset, resolved.translucentAfterDof });
					binding.materialsBuilt[i] = material.Get();
					if (!pipeline.IsValid())
					{
						ZEN_LOG(LogRenderSceneBinder, Warning,
							u8"Effect の Renderer {Renderer} のマテリアルは粒を描けません(Translucent / Additive で再 cook が必要)。組み込みスプライトで描きます: {Guid}",
							i, id.ToString().c_str());
					}
				}
			}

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

			/** 上書きされた Input を、資産の Input の型に合わせた 16B スロットへの書き込みとして状態に載せる。資産に無い名前は無視する。 */
			static void CollectInputs(const ResEffect& effect, const EffectComponent& component, EffectState& out)
			{
				const auto write = [&out](const uint32_t offset, const float (&value)[4])
				{
					EffectInputWrite& input{ out.inputs.emplace_back() };
					input.offset = offset;
					std::memcpy(input.value, value, sizeof(input.value));
				};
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
					write(slot->offset, value);
					// 参照の Input に結び付いていれば同じ値を写す(型は cook で同じと確認済み。EffectSystem.md §1-1)。
					for (const EffectProductInputCopy& copy : effect.InputCopies())
					{
						if (copy.source == slot->offset)
						{
							write(copy.destination, value);
						}
					}
				}
			}

			void ReleaseInstance(State& binding)
			{
				ReleaseRenderObject<u8"Effect.Remove">(_context, binding.instance, &EffectFeature::RemoveEffect, _context.objectIds.effects);
				binding.builtFrom = nullptr;
				binding.meshesSent.clear();
				binding.meshPins.clear(); // 外す変更を積んだ後に放す
			}

			/** ResEffect → エフェクトの定義(所有コピー。適用側が Feature の記述へ張り直す)。 */
			static void BuildDefinition(const ResEffect& effect, EffectDefinitionState& out)
			{
				const auto copyBytes = [](const Span<const std::byte> source) { return std::vector<std::byte>(source.begin(), source.end()); };
				const Span<const EffectProductPart> productParts{ effect.Parts() };
				out.parts.clear();
				out.parts.reserve(productParts.size());
				for (uint32_t i = 0; i < productParts.size(); ++i)
				{
					const EffectProductPart& p{ productParts[i] };
					EffectPartState& part{ out.parts.emplace_back() };
					EffectPartDesc& desc{ part.desc };
					desc.capacity = p.capacity;
					desc.particleBufferBytes = p.particleBufferBytes;
					desc.displayBufferBytes = p.displayBufferBytes;
					desc.listBufferBytes = p.listBufferBytes;
					part.params = copyBytes(effect.PartParams(i));
					part.updateKernel = copyBytes(effect.PartKernelBytes(i, ResEffect::PartKernel::Update));
					part.initKernel = copyBytes(effect.PartKernelBytes(i, ResEffect::PartKernel::Init));
					part.evaluateKernel = copyBytes(effect.PartKernelBytes(i, ResEffect::PartKernel::Evaluate));
					desc.displayPosition = p.displayPosition;
					desc.displayColor = p.displayColor;
					desc.displaySize = p.displaySize;
					desc.displayRotation = p.displayRotation;
					desc.displayVelocity = p.displayVelocity;
					desc.displaySubUV = p.displaySubUV;
					desc.storedUniqueId = p.storedUniqueId;
					desc.storedRibbonId = p.storedRibbonId;
					desc.displayLitColor = p.displayLitColor;
					desc.seedSalt = p.seedSalt;
					desc.inputBase = p.inputBase;
					const auto column = [](const Vector3f& v, float w) { return Vector4f{ v.GetX(), v.GetY(), v.GetZ(), w }; };
					desc.placement = Matrix44f::FromColumns(column(p.placementAxisX, 0.0f), column(p.placementAxisY, 0.0f),
						column(p.placementAxisZ, 0.0f), column(p.placementPosition, 1.0f));
				}
				out.renderers.clear();
				for (const EffectProductRenderer& r : effect.Renderers())
				{
					EffectRendererDesc desc{};
					desc.part = r.part;
					desc.kind = r.kind;
					desc.facing = r.facing;
					desc.softFadeDistance = r.softFadeDistance;
					desc.subUVColumns = r.subUVColumns;
					desc.subUVRows = r.subUVRows;
					desc.sizeScale = r.sizeScale;
					desc.drawSlot = r.drawSlot;
					desc.lit = r.lit;
					desc.uvTiles = r.uvTiles;
					desc.waterFoam = r.waterFoam;
					desc.sortByDepth = r.sortByDepth;
					out.renderers.push_back(desc);
				}

				// Input 領域の初期内容は cook が領域全体(親の Input の既定値 + 参照の Input ブロック)として書いたもの。
				const Span<const std::byte> initial{ effect.InputInitial() };
				out.inputDefaults.assign(effect.InputBlockBytes(), std::byte{ 0 });
				if (!initial.empty())
				{
					std::memcpy(out.inputDefaults.data(), initial.data(), (std::min<size_t>)(initial.size(), out.inputDefaults.size()));
				}
				out.inputBlockBytes = effect.InputBlockBytes();
				out.boundsMin = effect.BoundsMin();
				out.boundsMax = effect.BoundsMax();
				out.channelCount = effect.ChannelCount();
				out.channelCapacity = effect.ChannelCapacity();
				out.maxGeneration = effect.MaxGeneration();
			}

			const RenderBindContext& _context;
			std::unordered_map<uint64_t, State> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateEffectRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<EffectRenderBinder>(context);
	}
}
