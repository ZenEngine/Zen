#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResInputMappingContext.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldBindingSubsystem.h> // 基底(結線層の共通契約。ComponentBinding.md §4)
#include <ZnInput/InputArbiter.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	class ResourceManager;

	/** <see cref="WorldInputAttachment::AssignPlayer"/> の結果(interop v24 の数値契約。C# GameSession.Possess)。 */
	enum class InputBindResult : int32_t
	{
		Failed = -1,          // エンティティが無い / プレイヤーが存在しない / 入力未結線(ヘッドレス)
		NoInputComponent = 0, // PlayerInputComponent を持たない(積むものが無い。失敗ではない)
		Bound = 1,            // 割り当てた(既に同じプレイヤーなら何もしないで Bound)
	};

	/**
	* World の入力アスペクト(Docs/Design/Input.md「調停者」/ GameFramework.md §7)。
	* PlayerInputComponent を持つ Entity ごとに「この Entity を操作する人にはこれらの InputMappingContext を積む」という**要求**を
	* 調停者(<see cref="input::InputArbiter"/>)へ宣言する結線層。文脈を実際に積み降ろしするのは調停者だけ。誰が持つかはここでは決めない。
	*
	* - 結線(Ready 〜 破棄)は基底 WorldBindingSubsystem の契約。Ready で要求を作り、コンポーネントの変更で作り直し、破棄で消す。
	*   編集中の World でも要求は作るが、供給元が非活性なので積まれない。
	* - Play(BeginPlay / EndPlay)= 供給元の活性 / 非活性。BeginPlay は先に同期点を通し、既に Ready な Entity の要求を揃える。
	*   Play 中に湧いた Entity は Ready で要求が作られる(持ち主が決まるまで積まれない)。
	* - 操作者(GameSession の Possess / AttachInput)が <see cref="AssignPlayer"/> で要求の持ち主を決め、<see cref="ReleasePlayer"/> で
	*   持ち主無しにする(UE の憑依と同じ: 誰が持つかはデータではなく操作者が決める)。
	*
	* 未ロード(TryGet で Ready でない)参照は警告して飛ばす(レベル閉包 / Prefab 閉包で Hard ロードされる前提)。
	* arbiter は合成ルート(EngineLoop)所有で、この添付より長生きする。null なら何もしない(ヘッドレス)。
	*/
	class ZNENGINE_API WorldInputAttachment final : public WorldBindingSubsystem
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)
	public:
		WorldInputAttachment(World& world, input::InputArbiter* arbiter, ResourceManager* resources);
		~WorldInputAttachment() override;

		WorldInputAttachment(const WorldInputAttachment&) = delete;
		WorldInputAttachment& operator=(const WorldInputAttachment&) = delete;

		void BeginPlay() override;
		void EndPlay() override;

		/**
		* entity の要求の持ち主を playerIndex にする(Possess / AttachInput)。同じフレームの spawn → Possess でも拾えるよう、先に同期点を通す。
		* 存在しないプレイヤーなら何も変えない(Failed)。要求が無い(PlayerInputComponent を持たない)なら NoInputComponent。
		*/
		InputBindResult AssignPlayer(EntityHandle entity, int32_t playerIndex);

		/** entity の要求の持ち主を無しにする(Release)。要求が無ければ false。 */
		bool ReleasePlayer(EntityHandle entity);

		/** entity の文脈が今どこかのプレイヤーに積まれているか(テスト / 診断用)。 */
		[[nodiscard]] bool IsActive(EntityHandle entity) const noexcept;

		/** 調停者が積んでいる(プレイヤー番号, 文脈 id)の数(テスト / 診断用。プロセス全体)。 */
		[[nodiscard]] size_t ActivatedCount() const noexcept;

		[[nodiscard]] input::InputArbiter* Arbiter() const noexcept { return _arbiter; }
		[[nodiscard]] input::InputArbiter::SourceId Source() const noexcept { return _source; }

	protected:
		//--- 結線層の契約(WorldBindingSubsystem。ComponentBinding.md §4.5)---
		[[nodiscard]] bool IsRelevant(const EntityComponent& component) const override;
		[[nodiscard]] BindResult Bind(EntityHandle id, Entity& entity) override;
		void Unbind(EntityHandle id) override;
		[[nodiscard]] ChangeAction OnBoundEntityChanged(EntityHandle id, Entity& entity, const EntityChangeRecord& change) override;

	private:
		/** 要求が指す文脈の資産を、要求が表にある間ピンする(調停者は定義をポインタで持つ)。 */
		struct Pinned final
		{
			std::vector<TResourcePtr<ResInputMappingContext>> resources{};
		};

		input::InputArbiter* _arbiter{ nullptr };
		input::InputArbiter::SourceId _source{ input::InputArbiter::kInvalidSource };
		ResourceManager* _resources{ nullptr };
		std::unordered_map<uint64_t, Pinned> _pins{};
	};
}
