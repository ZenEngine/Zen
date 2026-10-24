#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <cstdint>

namespace zen
{
	/**
	* 「プレイヤーをここから始める」地点のマーカ(純データ)。**engine はこれを見て何も湧かさない** —
	* 実体を作るのはゲーム側(C# のスクリプト)で、ここは位置・向き・宛先のプレイヤー番号を置いておくだけ。
	* 向きは TransformComponent の回転がそのまま初期の向きになる(component 側に yaw を持たない)。
	*
	* 引く側は ZnEngine/Gameplay/PlayerStart.h の FindPlayerStart / CollectPlayerStarts
	* (C# は World.FindPlayerStart)。play 開始とリスポーンで撃つ低頻度 API で、毎フレーム引くものではない。
	*/
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Gameplay/Player Start") // 1 Entity = 1 地点
	class ZNENGINE_API PlayerStartComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] int32_t GetPlayerIndex() const noexcept { return _playerIndex; }
		void SetPlayerIndex(const int32_t index) noexcept { _playerIndex = index; MarkChanged(); }

		[[nodiscard]] bool IsEnabled() const noexcept { return _enabled; }
		void SetEnabled(const bool enabled) noexcept { _enabled = enabled; MarkChanged(); }

	private:
		/** 受け入れるローカルプレイヤー番号(PlayerInputComponent と同じ番号空間)。-1 = 誰でも。 */
		ZNPROPERTY()
		int32_t _playerIndex{ -1 };

		/** false = 選ばれない(レベル進行で塞ぐ・デバッグで一時的に外す)。地点は消さずに残る。 */
		ZNPROPERTY()
		bool _enabled{ true };
	};
}
