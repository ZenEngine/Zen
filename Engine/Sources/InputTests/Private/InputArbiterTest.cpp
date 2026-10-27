// 入力文脈の調停者(InputArbiter。Docs/Design/Input.md「調停者」): 供給元の活性 / 要求 / 割り当て(Possess)の 3 軸が
// (プレイヤー, 文脈)の参照数の上で 1 本に畳まれることを固定する。持ち主は割り当てだけが決める(要求だけでは積まれない)。
#include <ZnInput/InputArbiter.h>
#include <ZnInput/InputSettings.h>
#include <ZnInput/PlayerInputRegistry.h>
#include <ZnCore/Misc/Guid.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <initializer_list>
#include <vector>

namespace
{
	using namespace zen;
	using namespace zen::input;

	/** 文脈の定義(バインド無し。積み降ろしだけを見る)。 */
	struct ContextSet final
	{
		std::vector<InputActionDesc> actions{};
		InputContextDesc walk{};
		InputContextDesc drive{};
		InputContextDesc common{};
		const Guid walkId{ 0x51u, 0x1u };
		const Guid driveId{ 0x52u, 0x1u };
		const Guid commonId{ 0x53u, 0x1u };

		ContextSet()
		{
			actions.push_back(InputActionDesc{ .name = u8"Move", .valueType = InputActionValueType::Axis2D });
			walk.name = u8"Walk";
			drive.name = u8"Drive";
			common.name = u8"Common";
		}

		[[nodiscard]] InputArbiter::ContextProvision Provision(const Guid& id) const
		{
			const InputContextDesc& desc{ id == walkId ? walk : id == driveId ? drive : common };
			return InputArbiter::ContextProvision{ .id = id, .context = &desc,
				.actions = Span<const InputActionDesc>{ actions.data(), actions.size() } };
		}
	};

	struct Stage final
	{
		PlayerInputRegistry players{};
		InputArbiter arbiter{ players };
		ContextSet contexts{};
		InputArbiter::SourceId source{};

		Stage()
		{
			(void)players.Add(PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 });
			(void)players.Add(PlayerInputDesc{ .keyboardMouse = false, .gamepadMask = 0x02 });
			source = arbiter.AddSource();
		}

		void Claim(const uint64_t entity, std::initializer_list<const Guid*> ids)
		{
			std::vector<InputArbiter::ContextProvision> provisions{};
			for (const Guid* id : ids)
			{
				provisions.push_back(contexts.Provision(*id));
			}
			arbiter.SetClaim(source, entity, Span<const InputArbiter::ContextProvision>{ provisions.data(), provisions.size() });
		}

		[[nodiscard]] bool Active(const int32_t player, const Guid& id) { return players.Get(player)->Mappings().IsContextActive(id); }
	};
}

// 要求だけでは積まれない。割り当てても供給元が非活性の間は積まれず、活性にした瞬間に積まれ、非活性で全部降りて割り当ても捨てる。
TEST(InputArbiterTest, SourceActivationGatesAssignedClaims)
{
	Stage s{};
	s.Claim(1, { &s.contexts.walkId, &s.contexts.commonId });
	s.Claim(2, { &s.contexts.driveId });
	s.Claim(3, { &s.contexts.walkId });
	s.Claim(4, { &s.contexts.driveId }); // 持ち主無しのまま
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 1, 0), InputArbiter::AssignResult::Assigned);
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 2, 1), InputArbiter::AssignResult::Assigned);
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 3, 5), InputArbiter::AssignResult::NoSuchPlayer); // 存在しないプレイヤー = 何も変えない
	EXPECT_EQ(s.arbiter.ActivatedCount(), 0u); // 非活性
	EXPECT_EQ(s.arbiter.EffectivePlayer(s.source, 1), InputArbiter::kNoPlayer);

	s.arbiter.SetSourceActive(s.source, true);
	EXPECT_EQ(s.arbiter.ActivatedCount(), 3u);
	EXPECT_TRUE(s.Active(0, s.contexts.walkId));
	EXPECT_TRUE(s.Active(0, s.contexts.commonId));
	EXPECT_TRUE(s.Active(1, s.contexts.driveId));
	EXPECT_FALSE(s.Active(0, s.contexts.driveId));
	EXPECT_EQ(s.arbiter.EffectivePlayer(s.source, 1), 0);
	EXPECT_EQ(s.arbiter.EffectivePlayer(s.source, 3), InputArbiter::kNoPlayer);
	EXPECT_EQ(s.arbiter.EffectivePlayer(s.source, 4), InputArbiter::kNoPlayer);

	s.arbiter.SetSourceActive(s.source, false);
	EXPECT_EQ(s.arbiter.ActivatedCount(), 0u);
	EXPECT_EQ(s.players.Get(0)->Mappings().ContextCount(), 0u);
	EXPECT_EQ(s.players.Get(1)->Mappings().ContextCount(), 0u);
	EXPECT_EQ(s.arbiter.ClaimCount(s.source), 4u); // 要求そのものは残る

	s.arbiter.SetSourceActive(s.source, true); // 割り当ては捨てられている = 何も積まれない
	EXPECT_EQ(s.arbiter.ActivatedCount(), 0u);
}

// 割り当て(Possess): 乗り換えは新を先に積むので共通文脈が途切れない。存在しないプレイヤーへの割り当ては何も変えない。
// Release は持ち主無し。要求を消せば降りる。
TEST(InputArbiterTest, AssignKeepsSharedContextsAcrossSwitch)
{
	Stage s{};
	s.arbiter.SetSourceActive(s.source, true);
	s.Claim(10, { &s.contexts.walkId, &s.contexts.commonId });
	s.Claim(11, { &s.contexts.driveId, &s.contexts.commonId });
	EXPECT_EQ(s.arbiter.ActivatedCount(), 0u);

	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 10, 1), InputArbiter::AssignResult::Assigned);
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 10, 1), InputArbiter::AssignResult::Assigned); // 冪等
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 99, 1), InputArbiter::AssignResult::NoSuchClaim);
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 10, 7), InputArbiter::AssignResult::NoSuchPlayer);
	EXPECT_EQ(s.arbiter.EffectivePlayer(s.source, 10), 1);
	EXPECT_TRUE(s.Active(1, s.contexts.walkId));
	EXPECT_TRUE(s.Active(1, s.contexts.commonId));
	EXPECT_EQ(s.players.Get(0)->Mappings().ContextCount(), 0u);

	// 乗り換え: 新(11)を積んでから旧(10)を外す。共通文脈は参照数で残る。
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 11, 1), InputArbiter::AssignResult::Assigned);
	EXPECT_TRUE(s.arbiter.ReleasePlayer(s.source, 10));
	EXPECT_FALSE(s.Active(1, s.contexts.walkId));
	EXPECT_TRUE(s.Active(1, s.contexts.driveId));
	EXPECT_TRUE(s.Active(1, s.contexts.commonId));
	EXPECT_EQ(s.arbiter.ActivatedCount(), 2u);
	EXPECT_EQ(s.arbiter.EffectivePlayer(s.source, 10), InputArbiter::kNoPlayer);

	// 別プレイヤーへの付け替え。
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 11, 0), InputArbiter::AssignResult::Assigned);
	EXPECT_EQ(s.players.Get(1)->Mappings().ContextCount(), 0u);
	EXPECT_TRUE(s.Active(0, s.contexts.driveId));

	// 要求を消す = 降りる。Release は要求が無ければ false。
	EXPECT_TRUE(s.arbiter.RemoveClaim(s.source, 11));
	EXPECT_FALSE(s.arbiter.ReleasePlayer(s.source, 11));
	EXPECT_EQ(s.arbiter.ActivatedCount(), 0u);
}

// 2 つの要求が同じプレイヤーに積まれているとき、片方を Release しても他方の分は残る。
TEST(InputArbiterTest, ReleaseKeepsOtherClaimsOfSamePlayer)
{
	Stage s{};
	s.arbiter.SetSourceActive(s.source, true);
	s.Claim(20, { &s.contexts.walkId, &s.contexts.commonId });
	s.Claim(21, { &s.contexts.commonId }); // Experience 相当(参加者の寿命で有効)
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 20, 0), InputArbiter::AssignResult::Assigned);
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 21, 0), InputArbiter::AssignResult::Assigned);
	EXPECT_EQ(s.arbiter.ActivatedCount(), 2u);
	EXPECT_TRUE(s.arbiter.ReleasePlayer(s.source, 20));
	EXPECT_FALSE(s.Active(0, s.contexts.walkId));
	EXPECT_TRUE(s.Active(0, s.contexts.commonId));
	EXPECT_EQ(s.arbiter.ActivatedCount(), 1u);
}

// 要求の作り直し(文脈の一覧の変更)は割り当てを保ち、増えた文脈だけ積み、減った文脈だけ降ろす。
TEST(InputArbiterTest, SetClaimAgainKeepsAssignmentAndDiffsContexts)
{
	Stage s{};
	s.arbiter.SetSourceActive(s.source, true);
	s.Claim(30, { &s.contexts.walkId });
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 30, 1), InputArbiter::AssignResult::Assigned);
	EXPECT_TRUE(s.Active(1, s.contexts.walkId));

	s.Claim(30, { &s.contexts.walkId, &s.contexts.commonId });
	EXPECT_EQ(s.arbiter.EffectivePlayer(s.source, 30), 1);
	EXPECT_TRUE(s.Active(1, s.contexts.walkId));
	EXPECT_TRUE(s.Active(1, s.contexts.commonId));

	s.Claim(30, { &s.contexts.commonId });
	EXPECT_FALSE(s.Active(1, s.contexts.walkId));
	EXPECT_TRUE(s.Active(1, s.contexts.commonId));

	std::vector<InputArbiter::ClaimInfo> info{};
	s.arbiter.DescribeClaims(info);
	ASSERT_EQ(info.size(), 1u);
	EXPECT_EQ(info[0].entity, 30u);
	EXPECT_EQ(info[0].assignedPlayer, 1);
	EXPECT_EQ(info[0].effectivePlayer, 1);
	EXPECT_EQ(info[0].contextCount, 1u);
}

// 供給元を外すと、その要求は全部降りて消える。別の供給元の要求は残る。
TEST(InputArbiterTest, RemoveSourceRetractsOnlyItsClaims)
{
	Stage s{};
	const InputArbiter::SourceId other{ s.arbiter.AddSource() };
	s.arbiter.SetSourceActive(s.source, true);
	s.arbiter.SetSourceActive(other, true);
	s.Claim(40, { &s.contexts.walkId, &s.contexts.commonId });
	EXPECT_EQ(s.arbiter.AssignPlayer(s.source, 40, 0), InputArbiter::AssignResult::Assigned);
	const InputArbiter::ContextProvision common{ s.contexts.Provision(s.contexts.commonId) };
	s.arbiter.SetClaim(other, 41, Span<const InputArbiter::ContextProvision>{ &common, 1 });
	EXPECT_EQ(s.arbiter.AssignPlayer(other, 41, 0), InputArbiter::AssignResult::Assigned);
	EXPECT_EQ(s.arbiter.ActivatedCount(), 2u);

	s.arbiter.RemoveSource(s.source);
	EXPECT_FALSE(s.arbiter.IsSourceActive(s.source));
	EXPECT_FALSE(s.Active(0, s.contexts.walkId));
	EXPECT_TRUE(s.Active(0, s.contexts.commonId)); // other の分は残る
	EXPECT_EQ(s.arbiter.ActivatedCount(), 1u);
	EXPECT_EQ(s.arbiter.ClaimCount(s.source), 0u);
}
