#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>

#include <ZnCore/Functional/InplaceFunction.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace zen
{
	class EditorLinkSubsystem;

	/**
	* エディタから委譲された operation(`RuntimeOperationMsg { requestId, name, paramsJson }`)を名前でハンドラへ配り、
	* `RuntimeOperationResultMsg { requestId, ok, resultJson, error }` で返す(Docs/Design/GameVerificationLoop.md §7.1)。
	*
	* - ハンドラは同期で返しても、後のフレームで <see cref="Reply"/> を呼んでもよい(`game.step` のように tick を待つもの)。
	*   要求は FrameBegin の受信ポンプで届く = 状態を触るのはフレームの同期点だけ(§2.1)。
	* - 未登録の名前は `unknown operation` で即座に失敗を返す(エディタ側の timeout に落とさない)。
	* - 登録は合成ルート(Launcher)が行う(EditorRuntime → Entry の逆依存を作らない。ScriptHost の C# ハンドラも同じ入口)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API RuntimeOperationSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		/** ハンドラ: (requestId, params JSON)。応答は Reply(requestId, ...) で(同期でも後でもよい)。 */
		using Handler = InplaceFunction<void(uint64_t requestId, std::u8string_view paramsJson), 64>;

		explicit RuntimeOperationSubsystem(EditorEngine& editor);
		~RuntimeOperationSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		/** 名前(`group.name`)にハンドラを登録する(同名は上書き)。 */
		void Register(std::u8string_view name, Handler handler);
		[[nodiscard]] bool Has(std::u8string_view name) const;

		/** 応答を送る。ok=false のときは error に理由(JSON ではなく文)。resultJson は省略可(空 = `{}`)。 */
		void Reply(uint64_t requestId, bool ok, std::u8string_view resultJson, std::u8string_view error = {});

	private:
		EditorLinkSubsystem* _link{ nullptr };
		std::unordered_map<std::u8string, Handler> _handlers{};
	};
}
