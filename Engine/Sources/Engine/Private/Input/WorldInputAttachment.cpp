#include <ZnEngine/Input/WorldInputAttachment.h>
#include <ZnEngine/Components/PlayerInputComponent.h>
#include <ZnEngine/Assets/ResInputMappingContext.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnInput/PlayerInputRegistry.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogWorldInput, Info, All);
	}

	ZEN_BEGIN_REFLECT_CLASS(WorldInputAttachment)
	ZEN_END_REFLECT(WorldInputAttachment)

	WorldInputAttachment::WorldInputAttachment(World& world, input::PlayerInputRegistry* registry, ResourceManager* resources)
		: WorldSubsystem{ world }
		, _registry{ registry }
		, _resources{ resources }
	{
	}

	WorldInputAttachment::~WorldInputAttachment()
	{
		EndPlay(); // 冪等(積んだものが残っていれば降ろす)
	}

	void WorldInputAttachment::BeginPlay()
	{
		if (_registry == nullptr)
		{
			return;
		}
		// 型索引で PlayerInputComponent を持つ Entity を全部結線する(Entity 数に依存しない。Docs/Design/WorldTypeIndex.md §6)。
		// 同じ Entity に 2 個あっても、BindEntity の冪等チェック(同じ Entity・同じプレイヤーなら何もしない)で 1 件に畳まれる。
		// BindEntity は World の構造(AddComponent / Destroy*)を変えないので走査中に呼んでよい。
		for (const PlayerInputComponent* component : GetWorld().ComponentsOf<PlayerInputComponent>())
		{
			(void)BindEntity(component->GetOwner());
		}
		ZEN_LOG(LogWorldInput, Info, u8"[input] play 開始: {Count} コンテキストを積みました", _activated.size());
	}

	void WorldInputAttachment::EndPlay()
	{
		if (_registry != nullptr)
		{
			for (const Binding& binding : _bindings)
			{
				Release(binding);
			}
		}
		_bindings.clear();
		_activated.clear();
	}

	InputBindResult WorldInputAttachment::BindEntity(const EntityHandle entityId, const int32_t playerIndex)
	{
		if (_registry == nullptr)
		{
			return InputBindResult::Failed;
		}
		Entity* const entity{ GetWorld().GetEntity(entityId) };
		if (entity == nullptr)
		{
			return InputBindResult::Failed;
		}
		const PlayerInputComponent* const component{ entity->FindComponentByType<PlayerInputComponent>() };
		if (component == nullptr)
		{
			return InputBindResult::NoInputComponent;
		}
		const int32_t index{ playerIndex >= 0 ? playerIndex : component->GetPlayerIndex() };
		input::PlayerInput* const player{ _registry->Get(index) };
		if (player == nullptr)
		{
			ZEN_LOG(LogWorldInput, Warning, u8"PlayerInputComponent: プレイヤー {Index} は存在しません(登録数 {Count})",
				index, _registry->Count());
			return InputBindResult::Failed;
		}
		// 結線済み: 同じプレイヤーなら何もしない(冪等)。別のプレイヤーなら付け替える。
		for (const Binding& existing : _bindings)
		{
			if (existing.entity == entityId)
			{
				if (existing.playerIndex == index)
				{
					return InputBindResult::Bound;
				}
				(void)UnbindEntity(entityId);
				break;
			}
		}

		Binding binding{ .entity = entityId, .playerIndex = index, .contexts = {} };
		for (const TResourcePtr<ResInputMappingContext>& ref : component->Contexts())
		{
			// 参照は解決済みポインタ優先。未解決(id のみ)は ResourceManager を観測する(ロードは起こさない=
			// レベル閉包 / Prefab 閉包の Hard ロードで届いている前提。届いていなければ警告して飛ばす)。
			const ResInputMappingContext* context{ ref.Get() };
			TResourcePtr<ResInputMappingContext> pinned{};
			if (context == nullptr && _resources != nullptr && ref.GetResourceId().IsValid())
			{
				pinned = _resources->TryGet<ResInputMappingContext>(ResourceId{ ref.GetResourceId() });
				context = pinned.Get();
			}
			if (context == nullptr)
			{
				ZEN_LOG(LogWorldInput, Warning, u8"PlayerInputComponent: InputMappingContext {High}-{Low} が未ロードのため積めません",
					ref.GetResourceId().high, ref.GetResourceId().low);
				continue;
			}
			// id はアセット Guid(Res の SourceGuid)。手組み(SetSettings)でも同じ規約で通す。
			input::InputContextDesc desc{ context->Context() };
			desc.id = context->SourceGuid().IsValid() ? context->SourceGuid() : ref.GetResourceId();
			binding.contexts.push_back(desc.id);

			Activated* found{ nullptr };
			for (Activated& activated : _activated)
			{
				if (activated.playerIndex == index && activated.contextId == desc.id)
				{
					found = &activated;
					break;
				}
			}
			if (found != nullptr)
			{
				++found->references; // 他のエンティティが既に積んでいる(差し替えない=相手の分を壊さない)
				continue;
			}
			player->Mappings().AddContext(desc, Span<const input::InputActionDesc>{
				context->Settings().actions.data(), context->Settings().actions.size() }, /*activeByDefault*/ true);
			(void)player->Mappings().SetContextActive(desc.id, true);
			_activated.push_back(Activated{ .playerIndex = index, .contextId = desc.id, .references = 1 });
		}
		_bindings.push_back(std::move(binding));
		return InputBindResult::Bound;
	}

	bool WorldInputAttachment::UnbindEntity(const EntityHandle entityId)
	{
		for (size_t i = 0; i < _bindings.size(); ++i)
		{
			if (_bindings[i].entity == entityId)
			{
				const Binding binding{ std::move(_bindings[i]) };
				_bindings.erase(_bindings.begin() + static_cast<std::ptrdiff_t>(i));
				Release(binding);
				return true;
			}
		}
		return false;
	}

	bool WorldInputAttachment::IsBound(const EntityHandle entityId) const noexcept
	{
		for (const Binding& binding : _bindings)
		{
			if (binding.entity == entityId)
			{
				return true;
			}
		}
		return false;
	}

	void WorldInputAttachment::Release(const Binding& binding)
	{
		input::PlayerInput* const player{ _registry != nullptr ? _registry->Get(binding.playerIndex) : nullptr };
		for (const Guid& contextId : binding.contexts)
		{
			for (size_t i = 0; i < _activated.size(); ++i)
			{
				Activated& activated{ _activated[i] };
				if (activated.playerIndex != binding.playerIndex || activated.contextId != contextId)
				{
					continue;
				}
				if (--activated.references == 0)
				{
					if (player != nullptr)
					{
						(void)player->Mappings().RemoveContext(contextId);
					}
					_activated.erase(_activated.begin() + static_cast<std::ptrdiff_t>(i));
				}
				break;
			}
		}
	}
}
