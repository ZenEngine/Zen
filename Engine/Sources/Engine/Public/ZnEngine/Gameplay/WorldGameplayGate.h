#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)

namespace zen
{
	class World;

	/**
	* World ごとの「ゲーム用シミュレーションの門」(Docs/Design/GameFramework.md §4)。閉じている間は物理の固定ステップ
	* (スクリプトの FixedStep を含む)とアニメーションの時間が進まない(通常のスクリプトの開始の保留は C# 側が同じ判断で行う)。
	* 描画・資産のロード・起動処理・エディタとの同期は門に関係なく動く。
	*
	* 書き手は C# の GameSession(native api): Play 開始で構成があれば閉じ、準備完了で開く。起動に失敗したら閉じたまま。
	* 門を持たない World・誰も閉じない構成では常に開いている(<see cref="IsGameplayOpen"/>)。
	*/
	class ZNENGINE_API WorldGameplayGate final : public WorldSubsystem
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)
	public:
		explicit WorldGameplayGate(World& world) noexcept;
		~WorldGameplayGate() override;

		WorldGameplayGate(const WorldGameplayGate&) = delete;
		WorldGameplayGate& operator=(const WorldGameplayGate&) = delete;

		[[nodiscard]] bool IsOpen() const noexcept { return _open; }
		void SetOpen(bool open) noexcept { _open = open; }

	private:
		bool _open{ true };
	};

	/** その World のゲーム用シミュレーションが進んでよいか(門が無ければ true)。 */
	[[nodiscard]] ZNENGINE_API bool IsGameplayOpen(const World& world) noexcept;
}
