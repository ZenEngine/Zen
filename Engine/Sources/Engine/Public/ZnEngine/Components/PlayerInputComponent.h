#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResInputMappingContext.h> // TResourcePtr<ResInputMappingContext> は kTypeId/基底に完全型が要る
#include <ZnCore/Containers/Array.h>
#include <cstdint>

namespace zen
{
	/**
	* 「このエンティティが表すプレイヤーに、実行中どの入力コンテキストを積むか」(純データ。Docs/Design/Input.md)。
	* Player プレハブ(徒歩/乗り物/観戦で差し替わる)やタイトル画面のメニュー用エンティティに付ける。
	* play 開始時に WorldInputAttachment が walk し、playerIndex のローカルプレイヤー(PlayerInputRegistry)の
	* マッピング集合へ contexts を積む(既定コンテキスト)。play 終了で降ろす。状態依存の切替(メニュー/乗り物)は
	* C# Input.SetContextActive が行い、ここには書かない。
	*/
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Gameplay/Player Input") // 1 Entity = 1 プレイヤー入力
	class ZNENGINE_API PlayerInputComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] int32_t GetPlayerIndex() const noexcept { return _playerIndex; }
		void SetPlayerIndex(int32_t index) noexcept { _playerIndex = index; MarkChanged(); }

		[[nodiscard]] const TArray<TResourcePtr<ResInputMappingContext>>& Contexts() const noexcept { return _contexts; }
		[[nodiscard]] TArray<TResourcePtr<ResInputMappingContext>>& Contexts() noexcept { return _contexts; }

	private:
		/** ローカルプレイヤー番号(0=メインビューポート)。 */
		ZNPROPERTY()
		int32_t _playerIndex{ 0 };

		/** 実行開始時に積むコンテキスト(InputMappingContext アセット)。順序は意味を持たない(priority はアセット側)。 */
		ZNPROPERTY()
		TArray<TResourcePtr<ResInputMappingContext>> _contexts{};
	};
}
