#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResInputMappingContext.h> // TResourcePtr<ResInputMappingContext> は kTypeId/基底に完全型が要る
#include <ZnCore/Containers/Array.h>
#include <cstdint>
#include <utility>

namespace zen
{
	/**
	* 「このエンティティを操作する人に、どの入力コンテキストを積むか」(純データ。Docs/Design/Input.md)。
	* Player プレハブ(徒歩/乗り物/観戦で差し替わる)やタイトル画面のメニュー用エンティティに付ける。
	* WorldInputAttachment が Ready で**要求**として調停者(InputArbiter)へ宣言する。**誰が持つかはここには書かない**(UE の憑依と同じ):
	* GameSession.Possess(Body)/ AttachInput(メニュー・Experience の参加者用)が参加者のローカルプレイヤーへ割り当てたときだけ、
	* Play 中に積まれる。状態依存の切替(メニュー/乗り物)は C# Input.SetContextActive が行い、ここには書かない。
	* 旧 `_playerIndex`(既定のプレイヤー)は 2026-10-26 に廃止(保存済みの欄は読み飛ばされる)。
	*/
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Gameplay/Player Input") // 1 Entity = 1 プレイヤー入力
	class ZNENGINE_API PlayerInputComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TArray<TResourcePtr<ResInputMappingContext>>& Contexts() const noexcept { return _contexts; }
		[[nodiscard]] TArray<TResourcePtr<ResInputMappingContext>>& Contexts() noexcept { return _contexts; }
		/** 文脈を 1 つ足す(変更として記録 = 結線層が要求を作り直す)。 */
		void AddContext(TResourcePtr<ResInputMappingContext> context) { _contexts.Add(std::move(context)); MarkChanged(); }

	private:
		/** 積むコンテキスト(InputMappingContext アセット)。順序は意味を持たない(priority はアセット側)。 */
		ZNPROPERTY()
		TArray<TResourcePtr<ResInputMappingContext>> _contexts{};
	};
}
