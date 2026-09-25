#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)
#include <ZnCore/Strings/String.h>

#include <cstdint>

namespace zen
{
	/**
	* 起動構成の層ごとの Experience の指定(Docs/Design/GameFramework.md §2)。上の層から見て、最初に Inherit でない層で決まる。
	* 値は wire(SceneGameSettingsMsg / LevelProduct)と C#(GameSession)でも同じ数値を使う。
	*/
	enum class ExperienceChoice : uint8_t
	{
		Inherit = 0, // 下の層に任せる
		Use = 1,     // この Experience
		None = 2,    // 構成なし(明示)
	};

	/**
	* World の起動構成(Docs/Design/GameFramework.md §2・§3)。Play 開始時に C#(GameSession)が native API で読み、
	* Experience と GameRules を決める。値の決め方(起動時の指定 > レベル > プロジェクト)は C# 側が持ち、ここは
	* 届いた値をそのまま持つだけ。
	*
	* 書き手: スタンドアロン = 起動引数 / cook 済みのレベル・プロジェクト設定、PIE = エディタからの送信。いずれも
	* エディタの World に書き、Play 開始時に game world へ写す(CopyFrom)。
	*/
	class ZNENGINE_API WorldGameSettings final : public WorldSubsystem
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)
	public:
		explicit WorldGameSettings(World& world) noexcept;
		~WorldGameSettings() override;

		WorldGameSettings(const WorldGameSettings&) = delete;
		WorldGameSettings& operator=(const WorldGameSettings&) = delete;

		/** 起動時の指定(スタンドアロン --experience)。Use のとき launchExperience。 */
		ExperienceChoice launchChoice{ ExperienceChoice::Inherit };
		Guid launchExperience{};
		/** レベル設定。Use のとき levelExperience。 */
		ExperienceChoice levelChoice{ ExperienceChoice::Inherit };
		Guid levelExperience{};
		/** プロジェクト設定の既定の Experience(最下層。無効 = 構成なし)。 */
		Guid projectExperience{};
		/** プロジェクト設定の既定の GameRules(型の正典名。空 = エンジン標準)。 */
		String projectDefaultRules{};

		/** 別の World(エディタの World)の値を写す(Play 開始時)。 */
		void CopyFrom(const WorldGameSettings& other);
	};
}
