// UI レイアウトの cook を C ABI で公開する cooker DLL。エディタ(UiLayoutCooker.cs)が P/Invoke する。
//
// 変換は **JSON(オーサリング) → タグ付きバイナリ(cooked)**。マークアップの意味論(フィールドID・
// kind・継承順・Transient)の真実は C++ の TypeInfo ただ1つなので、変換は必ずここを通す
// (C# 側でタグ付きフォーマットを再実装すると「2つ目の真実」ができる)。
// .znasset のエンベロープ(AssetId/型ID)管理は従来どおり C# 側が持つため、本 DLL は
// **payload バイト列だけ**を出力する。
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Strings/String.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Serialization/UiWidgetCatalog.h>
#include <ZnUiCore/Widgets/UiWidget.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// ツール DLL のモジュール宣言(DLL 時のメモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, UiLayoutCookHost)

namespace
{
	[[nodiscard]] bool ReadTextFile(const char8_t* path, zen::String& outText)
	{
		zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
		const std::unique_ptr<zen::IFileHandle> handle{ files.OpenRead(path) };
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
		if (!handle->ReadExactly(zen::Span<std::byte>{ bytes.data(), bytes.size() }))
		{
			return false;
		}
		outText = zen::StringView{ reinterpret_cast<const char8_t*>(bytes.data()), bytes.size() };
		return true;
	}
}

extern "C"
{
	/**
	* UI レイアウトの JSON(オーサリング)を cook し、payload(タグ付きバイナリ)を outputPath へ書く。
	* 戻り値: 0=成功 / 1=引数不正 / 2=入力読込失敗 / 3=マークアップ不正 / 4=書込失敗。
	*
	* JSON が不正(未登録ウィジェット型・型不一致など)ならここで失敗する = cook がバリデーションを兼ねる。
	*/
	__declspec(dllexport) int ZenCookUiLayout(const char* inputJsonPath, const char* outputPayloadPath)
	{
		if (inputJsonPath == nullptr || outputPayloadPath == nullptr)
		{
			return 1;
		}
		const char8_t* in8{ reinterpret_cast<const char8_t*>(inputJsonPath) };
		const char8_t* out8{ reinterpret_cast<const char8_t*>(outputPayloadPath) };

		zen::String json{};
		if (!ReadTextFile(in8, json))
		{
			return 2;
		}

		// 型名→ファクトリ、プロパティ→TypeInfo でツリーへ実体化(ここで妥当性が検証される)。
		zen::String error{};
		const std::unique_ptr<zen::ui::UiWidget> tree{
			zen::ui::UiLayoutSerializer::LoadFromJson(json.ToView(), &error) };
		if (tree == nullptr)
		{
			return 3;
		}

		// cooked = ID駆動のタグ付きバイナリ(ランタイムはパース無しでこれを読む)。
		const std::vector<std::byte> cooked{ zen::ui::UiLayoutSerializer::SaveToBinary(*tree) };

		zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
		const std::unique_ptr<zen::IFileHandle> handle{ files.OpenWrite(out8) };
		if (handle == nullptr
			|| !handle->Write(zen::Span<const std::byte>{ cooked.data(), cooked.size() }))
		{
			return 4;
		}
		return 0;
	}

	/**
	* 登録済みウィジェットの作法(パレット・子の数・子の配置パラメータ)を UTF-8 JSON で返す
	* (形式は UiWidgetCatalog.h)。エディタのパレットと配置判定はこれだけを見る。
	*
	* 戻り値 = JSON のバイト数(終端 NUL を含まない)。buffer が null / capacity が足りなければ書かずに
	* 必要量だけ返す(呼び出し側は capacity = 戻り値 + 1 で呼び直す)。失敗時は -1。
	*/
	__declspec(dllexport) int ZenDescribeUiWidgets(char* buffer, int capacity)
	{
		const zen::String json{ zen::ui::UiWidgetCatalog::DescribeToJson() };
		if (json.IsEmpty())
		{
			return -1;
		}
		const zen::StringView view{ json.ToView() };
		const int length{ static_cast<int>(view.size()) };
		if (buffer != nullptr && capacity > length)
		{
			std::memcpy(buffer, view.data(), static_cast<size_t>(length));
			buffer[length] = '\0';
		}
		return length;
	}
}
