#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnUi/UiLayoutHost.h>

#include <ZnCore/Logging/Log.h>
#include <ZnEngine/Assets/ResUiLayout.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnUiCore/Serialization/UiLayoutSerializer.h>
#include <ZnUiCore/Widgets/UiScreenStack.h>
#include <ZnUiCore/Widgets/UiWidget.h>

#include <cstdint>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogUiLayout, Info, All);

		/** ホットリロードの監視間隔(秒)。ファイルを読み直して内容比較するだけなので軽い。 */
		constexpr float kPollIntervalSeconds{ 0.5f };
	}

	UiLayoutHost::UiLayoutHost(ui::UiScreenStack& screens, const StringView layer)
		: _screens{ &screens }
		, _layer{ layer }
	{
	}

	void UiLayoutHost::Show(std::unique_ptr<ui::UiWidget> tree)
	{
		// 画面の張り替え(diff/reconcile はしない=このフレームワークの規約)。前回このホストが積んだ画面だけを外す。
		if (_screen != nullptr)
		{
			_screens->Remove(*_screen);
			_screen = nullptr;
			_content = nullptr;
		}
		if (tree == nullptr)
		{
			return;
		}
		ui::UiWidget* const content{ tree.get() };
		std::unique_ptr<ui::UiScreen> screen{};
		if (tree->IsA<ui::UiScreen>())
		{
			screen.reset(static_cast<ui::UiScreen*>(tree.release()));
		}
		else
		{
			// 画面でないルート(従来の HUD 等): 既定の画面で包む(入力はゲームにも届き、ナビでフォーカスできる)。
			screen = ui::UiScreen::Wrap(std::move(tree));
		}
		_screen = _screens->Push(_layer.ToView(), std::move(screen));
		_content = _screen != nullptr ? content : nullptr;
	}

	bool UiLayoutHost::ReadFileText(const PathView path, String& outText)
	{
		IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
		std::unique_ptr<IFileHandle> handle{ files.OpenRead(path) };
		if (handle == nullptr)
		{
			_lastError = String{ u8"ファイルを開けない" };
			return false;
		}
		const int64_t size{ handle->Size() };
		if (size <= 0)
		{
			_lastError = String{ u8"ファイルが空" };
			return false;
		}
		std::vector<std::byte> bytes(static_cast<size_t>(size));
		if (!handle->ReadExactly(Span<std::byte>{ bytes.data(), bytes.size() }))
		{
			_lastError = String{ u8"ファイルを読めない" };
			return false;
		}
		outText = StringView{ reinterpret_cast<const char8_t*>(bytes.data()), bytes.size() };
		return true;
	}

	bool UiLayoutHost::LoadMarkup(const StringView markup)
	{
		String error{};
		std::unique_ptr<ui::UiWidget> tree{ ui::UiLayoutSerializer::LoadFromJson(markup, &error) };
		if (tree == nullptr)
		{
			_lastError = error;
			ZEN_LOG(LogUiLayout, Error, u8"UI マークアップの読み込みに失敗: {Error}", error.GetData());
			return false;
		}

		Show(std::move(tree));
		_loadedMarkup = markup;
		_lastError.Reset();
		return true;
	}

	bool UiLayoutHost::LoadFile(const PathView path)
	{
		String markup{};
		if (!ReadFileText(path, markup))
		{
			ZEN_LOG(LogUiLayout, Error, u8"UI レイアウトを読めない: {Path}", path.data());
			return false;
		}
		_watchedPath = Path{ path };
		if (!LoadMarkup(markup.ToView()))
		{
			return false;
		}
		ZEN_LOG(LogUiLayout, Info, u8"UI レイアウトを読み込み: {Path}", path.data());
		return true;
	}

	bool UiLayoutHost::LoadAsset(ResourceManager& resources, const PathView path)
	{
		// path しか無い供給(起動引数): envelope から identity を読んで登録し、id でロードする
		// (path はランタイム API の identity ではない=AssetSystemV2)。
		const ResourceId id{ resources.RegisterAssetFile(path.data()) };
		const TResourcePtr<ResUiLayout> layout{ id.IsValid()
			? resources.LoadSync<ResUiLayout>(id) : TResourcePtr<ResUiLayout>{} };
		if (!layout.IsValid())
		{
			_lastError = String{ u8"ResUiLayout をロードできない" };
			ZEN_LOG(LogUiLayout, Error, u8"UI 資産をロードできない: {Path}", path.data());
			return false;
		}
		_watchedPath = Path{};	// cooked 経路の再読込は ResourceManager の Reload 側で駆動する

		// cooked = ID駆動のタグ付きバイナリ。**JSON パースは走らない**(シッピングの経路)。
		String error{};
		std::unique_ptr<ui::UiWidget> tree{
			ui::UiLayoutSerializer::LoadFromBinary(layout->CookedMarkup(), &error) };
		if (tree == nullptr)
		{
			_lastError = error;
			ZEN_LOG(LogUiLayout, Error, u8"cooked UI レイアウトの実体化に失敗: {Error}", error.GetData());
			return false;
		}
		Show(std::move(tree));
		_loadedMarkup.Reset();	// cooked 経路はファイル監視しない
		return true;
	}

	void UiLayoutHost::Clear()
	{
		Show(nullptr);
		_loadedMarkup.Reset();
		_watchedPath = Path{};
	}

	void UiLayoutHost::PollHotReload(const float deltaSeconds)
	{
		if (!_watchEnabled || _watchedPath.IsEmpty())
		{
			return;
		}
		_pollTimer += deltaSeconds;
		if (_pollTimer < kPollIntervalSeconds)
		{
			return;
		}
		_pollTimer = 0.0f;

		String markup{};
		if (!ReadFileText(_watchedPath.ToView(), markup))
		{
			return;	// 保存中で読めない等は次のポーリングで拾う
		}
		if (markup.Equals(_loadedMarkup.ToView()))
		{
			return;	// 変化なし
		}
		ZEN_LOG(LogUiLayout, Info, u8"UI レイアウトの変更を検出。再構築: {Path}", _watchedPath.c_str());
		(void)LoadMarkup(markup.ToView());
	}
}
