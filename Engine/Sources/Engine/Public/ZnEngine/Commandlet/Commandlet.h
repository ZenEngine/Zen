#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Reflection/TypeInfo.h>

namespace zen
{
	class CommandLine;

	/**
	* バッチ実行コマンドの基底(UE UCommandlet 相当)。
	*
	* 派生型は `class FooCommandlet : public Commandlet` とし、ZEN_REFLECT_BODY() を本体に置き、
	* .cpp で ZEN_BEGIN_REFLECT/ZEN_REFLECT_SUPER(Commandlet)/ZEN_END_REFLECT を書いて登録する
	* (デフォルト構築可能であること)。CommandletHost が `--run=<Name>` から reflection で名前解決し、
	* 構築 → Run → 破棄する。単一継承前提(基底はオフセット0)。
	*
	* 注: 本基底はハンドライトでリフレクションする(ZNCLASS マーカーは付けない)。ZenHeaderTool 統合後も
	* ツールに二重生成させないため。クロスモジュール(別 DLL の派生コマンドレットが Super に使う)で
	* StaticTypeInfo を解決できるよう、クラスを ZNENGINE_API で export する。
	*/
	class ZNENGINE_API Commandlet
	{
		ZEN_REFLECT_BODY();
	public:
		virtual ~Commandlet() = default;

		/** コマンド本体。戻り値はプロセスの exit code。 */
		[[nodiscard]] virtual int Run(const CommandLine& args) = 0;

		/** `--run=help` の一覧表示などに使う1行説明。 */
		[[nodiscard]] virtual const char8_t* Description() const { return u8""; }
	};
}
