#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnInput/InputSettings.h>

#include <cstdint>

namespace zen
{
	/**
	* 入力マッピングコンテキスト資産(Resource 層・**純 CPU データ**・RenderResource 無し)。
	* cooked product(InputMappingContextProduct=自己完結)を input::InputSettings(アクション定義+
	* コンテキスト 1 つ)へ起こして保持する。積み降ろしは PlayerInput のマッピング集合が行う
	* (WorldInputAttachment が PlayerInputComponent から結線する。Docs/Design/Input.md)。
	*/
	class ResInputMappingContext : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.InputMappingContext");

		/** cooked product を開いて InputSettings へ起こす(control 文字列の不正・破損は false=再 cook 対象)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		/** 起こした定義(actions=このコンテキストが使う分、contexts=ちょうど 1 つ。id=このアセットの Guid)。 */
		[[nodiscard]] const input::InputSettings& Settings() const noexcept { return _settings; }
		[[nodiscard]] const input::InputContextDesc& Context() const noexcept { return _settings.contexts[0]; }

		/** 定義を直接与える(テスト/手組み用。contexts が空なら空のコンテキストを 1 つ作る)。 */
		ZNENGINE_API void SetSettings(input::InputSettings settings);

	private:
		input::InputSettings _settings{ .contexts = { input::InputContextDesc{} } };
	};
}
