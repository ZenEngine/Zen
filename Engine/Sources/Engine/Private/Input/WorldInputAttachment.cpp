#include <ZnEngine/Input/WorldInputAttachment.h>
#include <ZnEngine/Components/PlayerInputComponent.h>
#include <ZnEngine/Assets/ResInputMappingContext.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Reflection/Cast.h>

#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogWorldInput, Info, All);
	}

	ZEN_BEGIN_REFLECT_CLASS(WorldInputAttachment)
	ZEN_END_REFLECT(WorldInputAttachment)

	WorldInputAttachment::WorldInputAttachment(World& world, input::InputArbiter* arbiter, ResourceManager* resources)
		: WorldBindingSubsystem{ world } // 観測者と変更の購読は基底(RAII)
		, _arbiter{ arbiter }
		, _resources{ resources }
	{
		if (_arbiter != nullptr)
		{
			_source = _arbiter->AddSource();
		}
	}

	WorldInputAttachment::~WorldInputAttachment()
	{
		if (_arbiter != nullptr)
		{
			_arbiter->RemoveSource(_source); // 要求は全部降りて消える
		}
	}

	void WorldInputAttachment::BeginPlay()
	{
		if (_arbiter == nullptr)
		{
			return;
		}
		ProcessBindRequests(); // 既に Ready な Entity の要求を揃えてから活性にする(同じフレームの Ready → Play)
		_arbiter->SetSourceActive(_source, true);
		ZEN_LOG(LogWorldInput, Info, u8"[input] play 開始: 要求 {Claims} 件 / 積んだ文脈 {Count} 件",
			_arbiter->ClaimCount(_source), _arbiter->ActivatedCount());
	}

	void WorldInputAttachment::EndPlay()
	{
		if (_arbiter != nullptr)
		{
			_arbiter->SetSourceActive(_source, false); // 全部降ろし、割り当て(Possess)も捨てる
		}
	}

	InputBindResult WorldInputAttachment::AssignPlayer(const EntityHandle entity, const int32_t playerIndex)
	{
		if (_arbiter == nullptr || GetWorld().GetEntity(entity) == nullptr)
		{
			return InputBindResult::Failed;
		}
		ProcessBindRequests(); // 同じフレームの spawn → Possess: Ready の結線要求はまだ同期点を通っていない
		switch (_arbiter->AssignPlayer(_source, static_cast<uint64_t>(entity), playerIndex))
		{
		case input::InputArbiter::AssignResult::Assigned:
			ZEN_LOG(LogWorldInput, Info, u8"[input] Entity {Entity} の入力をプレイヤー {Index} へ(積んだ文脈 {Count} 件{Note})",
				static_cast<uint64_t>(entity), playerIndex, _arbiter->ActivatedCount(),
				_arbiter->IsSourceActive(_source) ? u8"" : u8"。Play 前なので BeginPlay で積む");
			return InputBindResult::Bound;
		case input::InputArbiter::AssignResult::NoSuchClaim: return InputBindResult::NoInputComponent;
		case input::InputArbiter::AssignResult::NoSuchPlayer: break;
		}
		return InputBindResult::Failed;
	}

	bool WorldInputAttachment::ReleasePlayer(const EntityHandle entity)
	{
		return _arbiter != nullptr && _arbiter->ReleasePlayer(_source, static_cast<uint64_t>(entity));
	}

	bool WorldInputAttachment::IsActive(const EntityHandle entity) const noexcept
	{
		return _arbiter != nullptr
			&& _arbiter->EffectivePlayer(_source, static_cast<uint64_t>(entity)) != input::InputArbiter::kNoPlayer;
	}

	size_t WorldInputAttachment::ActivatedCount() const noexcept
	{
		return _arbiter != nullptr ? _arbiter->ActivatedCount() : 0u;
	}

	//--- 結線層の契約 ---

	bool WorldInputAttachment::IsRelevant(const EntityComponent& component) const
	{
		return Cast<const PlayerInputComponent>(&component) != nullptr;
	}

	WorldBindingSubsystem::BindResult WorldInputAttachment::Bind(const EntityHandle id, Entity& entity)
	{
		if (_arbiter == nullptr)
		{
			return BindResult::NotNeeded;
		}
		const PlayerInputComponent* const component{ entity.FindComponentByType<PlayerInputComponent>() };
		if (component == nullptr)
		{
			Unbind(id); // 最後の PlayerInputComponent が外れた後の結線し直し = 要求は消す
			return BindResult::NotNeeded;
		}
		const uint64_t raw{ static_cast<uint64_t>(id) };
		Pinned pinned{};
		std::vector<input::InputArbiter::ContextProvision> provisions{};
		for (const TResourcePtr<ResInputMappingContext>& ref : component->Contexts())
		{
			// 参照は解決済みポインタ優先。未解決(id のみ)は ResourceManager を観測する(ロードは起こさない=
			// レベル閉包 / Prefab 閉包の Hard ロードで届いている前提。届いていなければ警告して飛ばす)。
			TResourcePtr<ResInputMappingContext> pin{ ref };
			if (pin.Get() == nullptr && _resources != nullptr && ref.GetResourceId().IsValid())
			{
				pin = _resources->TryGet<ResInputMappingContext>(ResourceId{ ref.GetResourceId() });
			}
			const ResInputMappingContext* const context{ pin.Get() };
			if (context == nullptr)
			{
				ZEN_LOG(LogWorldInput, Warning, u8"PlayerInputComponent: InputMappingContext {High}-{Low} が未ロードのため積めません",
					ref.GetResourceId().high, ref.GetResourceId().low);
				continue;
			}
			// id はアセット Guid(Res の SourceGuid)。手組み(SetSettings)でも同じ規約で通す。
			const Guid contextId{ context->SourceGuid().IsValid() ? context->SourceGuid() : ref.GetResourceId() };
			provisions.push_back(input::InputArbiter::ContextProvision{
				.id = contextId,
				.context = &context->Context(),
				.actions = Span<const input::InputActionDesc>{ context->Settings().actions.data(), context->Settings().actions.size() },
			});
			pinned.resources.push_back(std::move(pin));
		}
		// 新しいピンを先に置いてから要求を差し替える(調停者が新しい定義を読んだ後で古いピンを捨てる)。
		Pinned previous{ std::move(_pins[raw]) };
		_pins[raw] = std::move(pinned);
		_arbiter->SetClaim(_source, raw, Span<const input::InputArbiter::ContextProvision>{ provisions.data(), provisions.size() });
		return BindResult::Bound;
	}

	void WorldInputAttachment::Unbind(const EntityHandle id)
	{
		const uint64_t raw{ static_cast<uint64_t>(id) };
		if (_arbiter != nullptr)
		{
			(void)_arbiter->RemoveClaim(_source, raw);
		}
		_pins.erase(raw);
	}

	WorldBindingSubsystem::ChangeAction WorldInputAttachment::OnBoundEntityChanged(const EntityHandle /*id*/, Entity& entity,
		const EntityChangeRecord& change)
	{
		// 文脈の一覧が変わったら要求を作り直す(割り当ては調停者が保つ)。姿勢だけなら何もしない。
		return AnyRelevantChanged(entity, change) ? ChangeAction::Rebind : ChangeAction::None;
	}
}
