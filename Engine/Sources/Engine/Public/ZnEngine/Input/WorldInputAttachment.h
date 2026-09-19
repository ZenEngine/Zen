#pragma once
#include <ZnEngine/EngineApi.h>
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

	/**
	* World の入力アスペクト(Docs/Design/Input.md)。play 開始(BeginPlay)で World 内の PlayerInputComponent を
	* 走査し、参照する InputMappingContext アセット(ResInputMappingContext)を playerIndex のローカルプレイヤー
	* (PlayerInputRegistry)のマッピング集合へ「既定コンテキスト」として積む。play 終了(EndPlay)で降ろして取り除く。
	* PIE(複製 GameWorld)とスタンドアロン(cooked レベル)の両方が同じ経路になる。
	*
	* 未ロード(TryGet で Ready でない)参照は警告して飛ばす(レベル閉包で Hard ロードされる前提)。
	* play 中に生成されたエンティティは対象外(v1。必要なら WorldObserver で追従する)。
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

		/** BeginPlay で積んだ(プレイヤー番号, コンテキスト id)の数(テスト/診断用)。 */
		[[nodiscard]] size_t ActivatedCount() const noexcept { return _activated.size(); }

	private:
		struct Activated final
		{
			int32_t playerIndex{ 0 };
			Guid contextId{};
		};

		input::PlayerInputRegistry* _registry{ nullptr };
		ResourceManager* _resources{ nullptr };
		std::vector<Activated> _activated{};
	};
}
