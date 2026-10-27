#pragma once

#include <ZnInput/InputApi.h>
#include <ZnInput/InputSettings.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen::input
{
	class PlayerInputRegistry;

	/**
	* 入力文脈の調停者(プロセスに 1 つ。Docs/Design/Input.md「調停者」)。
	* 「誰が(供給元 × Entity)どのプレイヤーにどの文脈(InputMappingContext)を要求しているか」= 要求の表を 1 か所で持ち、
	* (プレイヤー, 文脈)ごとの参照数で PlayerInput のマッピング集合へ積み降ろしする、既定文脈の唯一の書き手。
	*
	*  - 供給元(source): World ごとの WorldInputAttachment など。活性(Play 中)/ 非活性(編集中・停止)を持つ。
	*    非活性の供給元の要求は積まれない(編集中の World の要求がエディタのパッド操作を奪わない)。
	*  - 要求(claim): 供給元 × Entity につき 1 つ = 文脈の一覧(PlayerInputComponent)。要求は Entity の寿命(Ready 〜 破棄)に
	*    合わせて供給元が作り直す。要求だけでは積まれない(持ち主が居ない)。
	*  - 割り当て(assignment): 操作者(GameSession の Possess / AttachInput)が要求の持ち主を決める唯一の口。Assign = そのプレイヤーが
	*    持つ、Release = 持ち主無し。供給元が非活性になると割り当ては捨てる(次の Play は持ち主無しから。UE の憑依と同じく
	*    「誰が持つか」はデータではなく操作者が決める)。
	*  - 実効プレイヤー = 供給元が活性 ∧ 割り当てがある ∧ そのプレイヤーが存在する(存在しなければ無し扱い・警告)。
	*    実効プレイヤーや文脈が変わるたびに、新しい方を先に積んでから古い方を降ろす(共通の文脈が途切れない)。
	*
	* 文脈の定義(InputContextDesc / actions)は要求側が所有し、要求が表にある間は指す先を生かしておく(資産のピン)。
	* 呼び出しは全てゲームスレッド。
	*/
	class ZNINPUT_API InputArbiter final
	{
	public:
		using SourceId = uint32_t;
		static constexpr SourceId kInvalidSource{ 0 };
		static constexpr int32_t kNoPlayer{ -1 };

		/** 要求 1 件が積む文脈 1 つ(定義は要求側が所有)。 */
		struct ContextProvision final
		{
			Guid id{};
			const InputContextDesc* context{ nullptr };
			Span<const InputActionDesc> actions{};
		};

		enum class AssignResult : int32_t
		{
			NoSuchPlayer = -1, // 存在しないプレイヤー(何も変えない)
			NoSuchClaim = 0,   // その Entity の要求が無い(文脈を要求していない)
			Assigned = 1,
		};

		/** 診断用の要求の見え方。 */
		struct ClaimInfo final
		{
			SourceId source{ kInvalidSource };
			uint64_t entity{ 0 };
			int32_t assignedPlayer{ kNoPlayer };  // 持ち主(kNoPlayer = 無し)
			int32_t effectivePlayer{ kNoPlayer }; // 今積まれている先(kNoPlayer = 積まれていない)
			size_t contextCount{ 0 };
		};

		explicit InputArbiter(PlayerInputRegistry& players) noexcept;
		~InputArbiter();
		InputArbiter(const InputArbiter&) = delete;
		InputArbiter& operator=(const InputArbiter&) = delete;

		//--- 供給元 ---
		[[nodiscard]] SourceId AddSource();
		/** 供給元を外す(その要求は全部降りて消える)。 */
		void RemoveSource(SourceId source);
		/** 活性 = 要求を積む(Play 開始)。非活性 = 全部降ろし、割り当ても捨てる(Play 停止)。冪等。 */
		void SetSourceActive(SourceId source, bool active);
		[[nodiscard]] bool IsSourceActive(SourceId source) const noexcept;

		//--- 要求 ---
		/** 要求を作る / 作り直す(既にあれば文脈を差し替える。割り当ては保つ)。 */
		void SetClaim(SourceId source, uint64_t entity, Span<const ContextProvision> contexts);
		/** 要求を消す(積んでいた文脈は降りる)。無ければ false。 */
		bool RemoveClaim(SourceId source, uint64_t entity);
		[[nodiscard]] bool HasClaim(SourceId source, uint64_t entity) const noexcept;

		//--- 割り当て(操作者)---
		/** 要求の持ち主を player にする(Possess / AttachInput)。存在しないプレイヤーなら何も変えない。 */
		AssignResult AssignPlayer(SourceId source, uint64_t entity, int32_t player);
		/** 要求の持ち主を無しにする(Release)。要求が無ければ false。 */
		bool ReleasePlayer(SourceId source, uint64_t entity);

		//--- 観測 ---
		/** 今積まれている先のプレイヤー(kNoPlayer = 積まれていない)。 */
		[[nodiscard]] int32_t EffectivePlayer(SourceId source, uint64_t entity) const noexcept;
		[[nodiscard]] size_t ClaimCount(SourceId source) const noexcept;
		/** 積んでいる(プレイヤー, 文脈)の数。 */
		[[nodiscard]] size_t ActivatedCount() const noexcept { return _activated.size(); }
		/** 要求の一覧(診断・ダンプ用。要求を作った順)。 */
		void DescribeClaims(std::vector<ClaimInfo>& out) const;

	private:
		struct Claim final
		{
			SourceId source{ kInvalidSource };
			uint64_t entity{ 0 };
			std::vector<ContextProvision> contexts{};
			int32_t assignedPlayer{ kNoPlayer };  // 持ち主(kNoPlayer = 無し)
			int32_t appliedPlayer{ kNoPlayer };   // 今積んでいる先(kNoPlayer = 積んでいない)
			std::vector<Guid> appliedContexts{};  // 積んだ文脈(降ろすときの対)
		};

		struct Source final
		{
			SourceId id{ kInvalidSource };
			bool active{ false };
		};

		struct Activated final
		{
			int32_t player{ 0 };
			Guid contextId{};
			uint32_t references{ 0 };
		};

		[[nodiscard]] Source* FindSource(SourceId id) noexcept;
		[[nodiscard]] const Source* FindSource(SourceId id) const noexcept;
		[[nodiscard]] Claim* FindClaim(SourceId source, uint64_t entity) noexcept;
		[[nodiscard]] const Claim* FindClaim(SourceId source, uint64_t entity) const noexcept;
		/** 要求が積まれるべき先(供給元の活性・割り当て・プレイヤーの存在を畳む)。 */
		[[nodiscard]] int32_t DesiredPlayer(const Claim& claim) const;
		/** 積むべき先と今の差を埋める(新を積んでから旧を降ろす)。 */
		void Reconcile(Claim& claim);
		void Apply(Claim& claim, int32_t player);
		void Retract(int32_t player, const std::vector<Guid>& contexts);

		PlayerInputRegistry* _players{ nullptr };
		std::vector<Source> _sources{};
		std::vector<Claim> _claims{};
		std::vector<Activated> _activated{};
		SourceId _nextSource{ 1 };
	};
}
