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
		for (Entity& entity : GetWorld().Entities())
		{
			const PlayerInputComponent* const component{ entity.FindComponentByType<PlayerInputComponent>() };
			if (component == nullptr)
			{
				continue;
			}
			input::PlayerInput* const player{ _registry->Get(component->GetPlayerIndex()) };
			if (player == nullptr)
			{
				ZEN_LOG(LogWorldInput, Warning, u8"PlayerInputComponent: プレイヤー {Index} は存在しません(登録数 {Count})",
					component->GetPlayerIndex(), _registry->Count());
				continue;
			}
			for (const TResourcePtr<ResInputMappingContext>& ref : component->Contexts())
			{
				// 参照は解決済みポインタ優先。未解決(id のみ)は ResourceManager を観測する(ロードは起こさない=
				// レベル閉包の Hard ロードで届いている前提。届いていなければ警告して飛ばす)。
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
				player->Mappings().AddContext(desc, Span<const input::InputActionDesc>{
					context->Settings().actions.data(), context->Settings().actions.size() }, /*activeByDefault*/ true);
				(void)player->Mappings().SetContextActive(desc.id, true);
				_activated.push_back(Activated{ .playerIndex = player->Index(), .contextId = desc.id });
			}
		}
		ZEN_LOG(LogWorldInput, Info, u8"[input] play 開始: {Count} コンテキストを積みました", _activated.size());
	}

	void WorldInputAttachment::EndPlay()
	{
		if (_registry == nullptr || _activated.empty())
		{
			_activated.clear();
			return;
		}
		for (const Activated& activated : _activated)
		{
			if (input::PlayerInput* const player{ _registry->Get(activated.playerIndex) })
			{
				(void)player->Mappings().RemoveContext(activated.contextId);
			}
		}
		_activated.clear();
	}
}
