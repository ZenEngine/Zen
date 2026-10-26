#include <ZnInput/InputArbiter.h>
#include <ZnInput/PlayerInputRegistry.h>
#include <ZnCore/Logging/Log.h>

#include <algorithm>
#include <cstddef>

namespace zen::input
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogInputArbiter, Info, All);
	}

	InputArbiter::InputArbiter(PlayerInputRegistry& players) noexcept
		: _players{ &players }
	{
	}

	InputArbiter::~InputArbiter()
	{
		// 残った要求は降ろす(供給元が先に外しているのが正常。残っていても台帳は生きている前提 = 所有者が順序を守る)。
		for (Claim& claim : _claims)
		{
			if (claim.appliedPlayer != kNoPlayer)
			{
				Retract(claim.appliedPlayer, claim.appliedContexts);
				claim.appliedPlayer = kNoPlayer;
				claim.appliedContexts.clear();
			}
		}
	}

	//--- 供給元 ---

	InputArbiter::SourceId InputArbiter::AddSource()
	{
		const SourceId id{ _nextSource++ };
		_sources.push_back(Source{ .id = id, .active = false });
		return id;
	}

	void InputArbiter::RemoveSource(const SourceId source)
	{
		for (Claim& claim : _claims)
		{
			if (claim.source == source && claim.appliedPlayer != kNoPlayer)
			{
				Retract(claim.appliedPlayer, claim.appliedContexts);
				claim.appliedPlayer = kNoPlayer;
				claim.appliedContexts.clear();
			}
		}
		std::erase_if(_claims, [source](const Claim& claim) { return claim.source == source; });
		std::erase_if(_sources, [source](const Source& entry) { return entry.id == source; });
	}

	void InputArbiter::SetSourceActive(const SourceId source, const bool active)
	{
		Source* const entry{ FindSource(source) };
		if (entry == nullptr || entry->active == active)
		{
			return;
		}
		entry->active = active;
		for (Claim& claim : _claims)
		{
			if (claim.source != source)
			{
				continue;
			}
			if (!active)
			{
				// Play 停止 = 割り当ては捨てる(次の Play は持ち主無しから。操作者の持ち分は GameSession が持ち越さない)。
				claim.assignedPlayer = kNoPlayer;
			}
			Reconcile(claim);
		}
	}

	bool InputArbiter::IsSourceActive(const SourceId source) const noexcept
	{
		const Source* const entry{ FindSource(source) };
		return entry != nullptr && entry->active;
	}

	//--- 要求 ---

	void InputArbiter::SetClaim(const SourceId source, const uint64_t entity, const Span<const ContextProvision> contexts)
	{
		if (FindSource(source) == nullptr)
		{
			ZEN_LOG(LogInputArbiter, Warning, u8"InputArbiter: 未登録の供給元 {Source} からの要求を無視しました", source);
			return;
		}
		Claim* claim{ FindClaim(source, entity) };
		if (claim == nullptr)
		{
			_claims.push_back(Claim{ .source = source, .entity = entity });
			claim = &_claims.back();
		}
		claim->contexts.assign(contexts.begin(), contexts.end());
		Reconcile(*claim);
	}

	bool InputArbiter::RemoveClaim(const SourceId source, const uint64_t entity)
	{
		for (size_t i = 0; i < _claims.size(); ++i)
		{
			Claim& claim{ _claims[i] };
			if (claim.source != source || claim.entity != entity)
			{
				continue;
			}
			if (claim.appliedPlayer != kNoPlayer)
			{
				Retract(claim.appliedPlayer, claim.appliedContexts);
			}
			_claims.erase(_claims.begin() + static_cast<std::ptrdiff_t>(i));
			return true;
		}
		return false;
	}

	bool InputArbiter::HasClaim(const SourceId source, const uint64_t entity) const noexcept
	{
		return FindClaim(source, entity) != nullptr;
	}

	//--- 割り当て ---

	InputArbiter::AssignResult InputArbiter::AssignPlayer(const SourceId source, const uint64_t entity, const int32_t player)
	{
		if (player < 0 || _players->Get(player) == nullptr)
		{
			ZEN_LOG(LogInputArbiter, Warning, u8"InputArbiter: プレイヤー {Index} は存在しません(登録数 {Count})",
				player, _players->Count());
			return AssignResult::NoSuchPlayer;
		}
		Claim* const claim{ FindClaim(source, entity) };
		if (claim == nullptr)
		{
			return AssignResult::NoSuchClaim;
		}
		claim->assignedPlayer = player;
		Reconcile(*claim);
		return AssignResult::Assigned;
	}

	bool InputArbiter::ReleasePlayer(const SourceId source, const uint64_t entity)
	{
		Claim* const claim{ FindClaim(source, entity) };
		if (claim == nullptr)
		{
			return false;
		}
		claim->assignedPlayer = kNoPlayer;
		Reconcile(*claim);
		return true;
	}

	//--- 観測 ---

	int32_t InputArbiter::EffectivePlayer(const SourceId source, const uint64_t entity) const noexcept
	{
		const Claim* const claim{ FindClaim(source, entity) };
		return claim != nullptr ? claim->appliedPlayer : kNoPlayer;
	}

	size_t InputArbiter::ClaimCount(const SourceId source) const noexcept
	{
		return static_cast<size_t>(std::count_if(_claims.begin(), _claims.end(),
			[source](const Claim& claim) { return claim.source == source; }));
	}

	void InputArbiter::DescribeClaims(std::vector<ClaimInfo>& out) const
	{
		out.clear();
		out.reserve(_claims.size());
		for (const Claim& claim : _claims)
		{
			out.push_back(ClaimInfo{
				.source = claim.source,
				.entity = claim.entity,
				.assignedPlayer = claim.assignedPlayer,
				.effectivePlayer = claim.appliedPlayer,
				.contextCount = claim.contexts.size(),
			});
		}
	}

	//--- 内部 ---

	InputArbiter::Source* InputArbiter::FindSource(const SourceId id) noexcept
	{
		for (Source& entry : _sources)
		{
			if (entry.id == id)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	const InputArbiter::Source* InputArbiter::FindSource(const SourceId id) const noexcept
	{
		for (const Source& entry : _sources)
		{
			if (entry.id == id)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	InputArbiter::Claim* InputArbiter::FindClaim(const SourceId source, const uint64_t entity) noexcept
	{
		for (Claim& claim : _claims)
		{
			if (claim.source == source && claim.entity == entity)
			{
				return &claim;
			}
		}
		return nullptr;
	}

	const InputArbiter::Claim* InputArbiter::FindClaim(const SourceId source, const uint64_t entity) const noexcept
	{
		for (const Claim& claim : _claims)
		{
			if (claim.source == source && claim.entity == entity)
			{
				return &claim;
			}
		}
		return nullptr;
	}

	int32_t InputArbiter::DesiredPlayer(const Claim& claim) const
	{
		const Source* const source{ FindSource(claim.source) };
		if (source == nullptr || !source->active)
		{
			return kNoPlayer;
		}
		const int32_t player{ claim.assignedPlayer };
		if (player < 0)
		{
			return kNoPlayer;
		}
		if (_players->Get(player) == nullptr)
		{
			ZEN_LOG(LogInputArbiter, Warning, u8"InputArbiter: Entity {Entity} の持ち主のプレイヤー {Index} は存在しません(登録数 {Count})",
				claim.entity, player, _players->Count());
			return kNoPlayer;
		}
		return player;
	}

	void InputArbiter::Reconcile(Claim& claim)
	{
		const int32_t desired{ DesiredPlayer(claim) };
		if (desired == claim.appliedPlayer)
		{
			if (desired == kNoPlayer)
			{
				return;
			}
			bool same{ claim.appliedContexts.size() == claim.contexts.size() };
			for (size_t i = 0; same && i < claim.contexts.size(); ++i)
			{
				same = claim.contexts[i].id == claim.appliedContexts[i];
			}
			if (same)
			{
				return;
			}
		}
		// 新を先に積んでから旧を降ろす(共通の文脈の参照数が 0 を踏まない = 途切れない)。
		const int32_t previousPlayer{ claim.appliedPlayer };
		std::vector<Guid> previousContexts{ std::move(claim.appliedContexts) };
		claim.appliedContexts.clear();
		claim.appliedPlayer = kNoPlayer;
		if (desired != kNoPlayer)
		{
			Apply(claim, desired);
		}
		if (previousPlayer != kNoPlayer)
		{
			Retract(previousPlayer, previousContexts);
		}
	}

	void InputArbiter::Apply(Claim& claim, const int32_t player)
	{
		PlayerInput* const target{ _players->Get(player) };
		if (target == nullptr)
		{
			return;
		}
		claim.appliedPlayer = player;
		for (const ContextProvision& provision : claim.contexts)
		{
			if (provision.context == nullptr)
			{
				continue;
			}
			Activated* found{ nullptr };
			for (Activated& activated : _activated)
			{
				if (activated.player == player && activated.contextId == provision.id)
				{
					found = &activated;
					break;
				}
			}
			if (found != nullptr)
			{
				++found->references; // 他の要求が既に積んでいる(差し替えない = 相手の分を壊さない)
			}
			else
			{
				InputContextDesc desc{ *provision.context };
				desc.id = provision.id;
				target->Mappings().AddContext(desc, provision.actions, /*activeByDefault*/ true);
				(void)target->Mappings().SetContextActive(provision.id, true);
				_activated.push_back(Activated{ .player = player, .contextId = provision.id, .references = 1 });
			}
			claim.appliedContexts.push_back(provision.id);
		}
	}

	void InputArbiter::Retract(const int32_t player, const std::vector<Guid>& contexts)
	{
		PlayerInput* const target{ _players->Get(player) };
		for (const Guid& contextId : contexts)
		{
			for (size_t i = 0; i < _activated.size(); ++i)
			{
				Activated& activated{ _activated[i] };
				if (activated.player != player || activated.contextId != contextId)
				{
					continue;
				}
				if (--activated.references == 0)
				{
					if (target != nullptr)
					{
						(void)target->Mappings().RemoveContext(contextId);
					}
					_activated.erase(_activated.begin() + static_cast<std::ptrdiff_t>(i));
				}
				break;
			}
		}
	}
}
