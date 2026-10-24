#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)
#include <cstdint>
#include <vector>

namespace zen
{
	class ResourceManager;
	namespace input
	{
		class PlayerInputRegistry;
	}

	/** <see cref="WorldInputAttachment::BindEntity"/> の結果。 */
	enum class InputBindResult : int32_t
	{
		Failed = -1,          // エンティティが無い / プレイヤーが存在しない / 入力未結線(ヘッドレス)
		NoInputComponent = 0, // PlayerInputComponent を持たない(積むものが無い。失敗ではない)
		Bound = 1,            // 積んだ(既に同じプレイヤーで結線済みなら何もしないで Bound)
	};

	/**
	* World の入力アスペクト(Docs/Design/Input.md / GameFramework.md §4)。PlayerInputComponent を持つ
	* エンティティ単位で、参照する InputMappingContext アセット(ResInputMappingContext)をローカルプレイヤー
	* (PlayerInputRegistry)のマッピング集合へ「既定コンテキスト」として積む/降ろす。
	*
	* - play 開始(BeginPlay): World 内の PlayerInputComponent を走査して全部 BindEntity する(レベルに置いた
	*   メニュー用エンティティ・Experience の参加者用コンテキストはこの経路)。
	* - play 中: Possess(C# GameSession)が Body ごとに BindEntity / UnbindEntity する。途中で湧いた Body・
	*   乗り物への乗り換え・リスポーンはこの経路。
	* - play 終了(EndPlay): 残っている結線を全部降ろす。
	*
	* 同じコンテキストを複数のエンティティが積んでいても(Experience と Body の両方に Pause 等)、
	* (プレイヤー, コンテキスト)ごとの参照数で管理するので、片方を外しても他方の分は残る。
	* 破棄済みエンティティの UnbindEntity も通る(結線はハンドルで覚えている=破棄後の後始末が可能)。
	*
	* 未ロード(TryGet で Ready でない)参照は警告して飛ばす(レベル閉包 / Prefab 閉包で Hard ロードされる前提)。
	* registry は合成ルート(EngineLoop)所有で、この添付より長生きする。null なら何もしない(ヘッドレス)。
	*/
	class ZNENGINE_API WorldInputAttachment final : public WorldSubsystem
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)
	public:
		WorldInputAttachment(World& world, input::PlayerInputRegistry* registry, ResourceManager* resources);
		~WorldInputAttachment() override;

		WorldInputAttachment(const WorldInputAttachment&) = delete;
		WorldInputAttachment& operator=(const WorldInputAttachment&) = delete;

		void BeginPlay() override;
		void EndPlay() override;

		/**
		* entity の PlayerInputComponent のコンテキストを積む。playerIndex &gt;= 0 はコンポーネントの番号より優先する
		* (Possess した参加者のローカルプレイヤー。Body Prefab 側は番号を知らない)。-1 = コンポーネントの番号。
		* 既に別のプレイヤーで結線済みなら付け替える。
		*/
		InputBindResult BindEntity(EntityHandle entity, int32_t playerIndex = -1);

		/** BindEntity で積んだ分を降ろす(参照数が 0 になったコンテキストだけ取り除く)。結線が無ければ false。 */
		bool UnbindEntity(EntityHandle entity);

		/** entity が結線中か(テスト/診断用)。 */
		[[nodiscard]] bool IsBound(EntityHandle entity) const noexcept;

		/** 積んでいる(プレイヤー番号, コンテキスト id)の数(テスト/診断用)。 */
		[[nodiscard]] size_t ActivatedCount() const noexcept { return _activated.size(); }

	private:
		struct Activated final
		{
			int32_t playerIndex{ 0 };
			Guid contextId{};
			uint32_t references{ 0 };
		};

		struct Binding final
		{
			EntityHandle entity{};
			int32_t playerIndex{ 0 };
			std::vector<Guid> contexts{};
		};

		void Release(const Binding& binding);

		input::PlayerInputRegistry* _registry{ nullptr };
		ResourceManager* _resources{ nullptr };
		std::vector<Activated> _activated{};
		std::vector<Binding> _bindings{};
	};
}
