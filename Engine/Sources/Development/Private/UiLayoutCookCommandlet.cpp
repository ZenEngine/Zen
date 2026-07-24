#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Commandlet/Commandlet.h>

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Strings/String.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Widgets/UiWidget.h>

#include <cstdint>
#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

// UI レイアウトの cook: **オーサリング形式(JSON)→ cooked(タグ付きバイナリ)** の変換。
//
// マークアップの意味論の真実は TypeInfo ただ1つなので、変換はエンジン側で行う ── C# 側で
// タグ付きフォーマット(fieldId ハッシュ/kind/size)を再実装すると「2つ目の真実」ができるため、
// C# のクッカーは本コマンドレットを外部プロセスとして呼び、出てきた payload を .znasset へ包む
// (Guid identity と ZNAS エンベロープの管理は従来どおり C# 側が一元的に持つ)。
//
//   Zen-Entry --run=CookUiLayout --in=<layout.json> --out=<payload.bin>
//
// JSON が不正/未登録ウィジェット型を含む場合はここで失敗する(= cook がバリデーションを兼ねる)。
namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogUiLayoutCook, Info, All);

		[[nodiscard]] bool ReadTextFile(const PathView path, String& outText)
		{
			IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
			const std::unique_ptr<IFileHandle> handle{ files.OpenRead(path) };
			if (handle == nullptr)
			{
				return false;
			}
			const int64_t size{ handle->Size() };
			if (size <= 0)
			{
				return false;
			}
			std::vector<std::byte> bytes(static_cast<size_t>(size));
			if (!handle->ReadExactly(Span<std::byte>{ bytes.data(), bytes.size() }))
			{
				return false;
			}
			outText = StringView{ reinterpret_cast<const char8_t*>(bytes.data()), bytes.size() };
			return true;
		}

		// 匿名 namespace 内で手書き登録する(コマンドレットは reflection 経由でのみ発見される。
		// ZNCLASS + HeaderTool 生成だと内部リンケージと衝突するため、SchemaDump と同じ作法)。
		class UiLayoutCookCommandlet final : public Commandlet
		{
			ZEN_REFLECT_BODY()
		public:
			[[nodiscard]] const char8_t* Description() const override
			{
				return u8"UI レイアウト(JSON)を cook して payload(タグ付きバイナリ)を書き出す (--in <json> --out <bin>)";
			}

			[[nodiscard]] int Run(const CommandLine& args) override
			{
				const std::optional<StringView> in{ args.GetOptionValue(u8"in") };
				const std::optional<StringView> out{ args.GetOptionValue(u8"out") };
				if (!in || !out)
				{
					ZEN_LOG(LogUiLayoutCook, Error, u8"--in <json> と --out <bin> が必要です。");
					return 1;
				}

				// 1) オーサリング形式(JSON)を読む。
				const Path inPath{ *in };
				String json{};
				if (!ReadTextFile(inPath.ToView(), json))
				{
					ZEN_LOG(LogUiLayoutCook, Error, u8"入力を読めません: {Path}", inPath.c_str());
					return 1;
				}

				// 2) ツリーへ実体化(型名→ファクトリ、プロパティ→TypeInfo)。ここで妥当性が検証される。
				String error{};
				const std::unique_ptr<ui::UiWidget> tree{ ui::UiLayoutSerializer::LoadFromJson(json.ToView(), &error) };
				if (tree == nullptr)
				{
					ZEN_LOG(LogUiLayoutCook, Error, u8"マークアップが不正です: {Error}", error.GetData());
					return 1;
				}

				// 3) cooked = ID駆動のタグ付きバイナリ(ランタイムはパース無しでこれを読む)。
				const std::vector<std::byte> cooked{ ui::UiLayoutSerializer::SaveToBinary(*tree) };

				const Path outPath{ *out };
				IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
				files.MakeDirectoryTree(PathOps::Parent(outPath.ToView()));
				const std::unique_ptr<IFileHandle> handle{ files.OpenWrite(outPath.ToView()) };
				if (handle == nullptr
					|| !handle->Write(Span<const std::byte>{ cooked.data(), cooked.size() }))
				{
					ZEN_LOG(LogUiLayoutCook, Error, u8"出力を書けません: {Path}", outPath.c_str());
					return 1;
				}

				ZEN_LOG(LogUiLayoutCook, Info, u8"cook 完了: {Out} ({Size} バイト)",
					outPath.c_str(), static_cast<uint64_t>(cooked.size()));
				return 0;
			}
		};

		ZEN_BEGIN_REFLECT(UiLayoutCookCommandlet)
			ZEN_REFLECT_SUPER(Commandlet)
		ZEN_END_REFLECT(UiLayoutCookCommandlet)
	}
}

// この TU の静的登録子を消させないリンクアンカー(<Module>Module.cpp が ZEN_PULL_TU で参照)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_STATIC_REGISTRATION_TU(DevelopmentUiLayoutCookCommandlet)
