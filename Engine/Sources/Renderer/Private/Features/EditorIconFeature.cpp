#include <ZnRenderer/EditorIconFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/DrawList.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnImage/Image2D.h>
#include <ZnImage/ImageUtils.h>
#include <ZnRhi/Rhi.h>
// EditorIcon.slang の push 定数(b0)の生成ミラー(レイアウトは static_assert 済み)。
#include <Passes/EditorIcon.VsEditorIcon.g.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEditorIcons, Info, All);

	namespace
	{
		using IconPushConstants = generated::targets::windows_dx12::IconPushConstantsCB;
		static_assert(sizeof(IconPushConstants) == 64, "push 定数のサイズがシェーダと一致しない");

		// ---- アトラス構成: 64px セル × 4 列(セル 0 = プレースホルダ、以降はファイル名昇順)。 ----
		constexpr uint32_t kCellSize{ 64 };
		constexpr uint32_t kAtlasCols{ 4 };

		[[nodiscard]] constexpr uint32_t AtlasRows(const uint32_t cells) noexcept
		{
			return (cells + kAtlasCols - 1) / kAtlasCols;
		}

		/**
		* プレースホルダ(セル 0)= 角丸枠+中央ドット。PNG 欠落/未知名でもアイコンの存在と位置は
		* 見える(かつ「絵が出ていない」ことが分かる)ようにする最小の手続き生成。
		*/
		void RasterizePlaceholder(uint8_t* pixels, const uint32_t atlasWidth)
		{
			const auto sdBox = [](const float px, const float py, const float half, const float round) noexcept
			{
				const float qx{ std::fabs(px - 32.0f) - (half - round) };
				const float qy{ std::fabs(py - 32.0f) - (half - round) };
				const float ox{ (std::max)(qx, 0.0f) };
				const float oy{ (std::max)(qy, 0.0f) };
				return std::sqrt(ox * ox + oy * oy) + (std::min)((std::max)(qx, qy), 0.0f) - round;
			};
			constexpr float kEdgeRamp{ 1.2f };
			for (uint32_t y{ 0 }; y < kCellSize; ++y)
			{
				uint8_t* row{ pixels + static_cast<size_t>(y) * atlasWidth };
				for (uint32_t x{ 0 }; x < kCellSize; ++x)
				{
					const float px{ static_cast<float>(x) + 0.5f };
					const float py{ static_cast<float>(y) + 0.5f };
					float d{ std::fabs(sdBox(px, py, 15.0f, 3.0f)) - 2.5f }; // 枠(リング)
					const float dot{ std::hypot(px - 32.0f, py - 32.0f) - 4.0f }; // 中央ドット
					d = (std::min)(d, dot);
					const float coverage{ std::clamp(0.5f - d / kEdgeRamp, 0.0f, 1.0f) };
					row[x] = static_cast<uint8_t>(coverage * 255.0f + 0.5f);
				}
			}
		}

		/** アイコン PNG 1 枚のカバレッジ抽出(RGBA=アルファ / グレースケール=輝度)。64x64 固定契約。 */
		[[nodiscard]] bool ExtractCoverage(const Image2D& image, std::vector<uint8_t>& outCoverage)
		{
			if (image.GetWidth() != static_cast<int32_t>(kCellSize) ||
				image.GetHeight() != static_cast<int32_t>(kCellSize))
			{
				return false;
			}
			outCoverage.resize(static_cast<size_t>(kCellSize) * kCellSize);
			switch (image.GetImageFormat())
			{
			case RawImageFormat::Rgba8:
			{
				const Span<const Color> pixels{ image.AsRgba8() };
				for (size_t i{ 0 }; i < outCoverage.size(); ++i)
				{
					outCoverage[i] = pixels[i].GetA();
				}
				return true;
			}
			case RawImageFormat::G8:
			{
				const Span<const uint8_t> pixels{ image.AsG8() };
				std::copy(pixels.begin(), pixels.end(), outCoverage.begin());
				return true;
			}
			case RawImageFormat::G16:
			{
				const Span<const uint16_t> pixels{ image.AsG16() };
				for (size_t i{ 0 }; i < outCoverage.size(); ++i)
				{
					outCoverage[i] = static_cast<uint8_t>(pixels[i] >> 8);
				}
				return true;
			}
			default:
				return false;
			}
		}

		/** アイコンディレクトリ(フォントと同じ解決規約: AssetDirectory → 実行ファイル相対フォールバック)。 */
		[[nodiscard]] std::filesystem::path ResolveIconDirectory()
		{
			const Path primary{ PathOps::Combine(Paths::AssetDirectory(), u8"Icons/Editor") };
			if (std::filesystem::exists(std::filesystem::path{ primary.c_str() }))
			{
				return std::filesystem::path{ primary.c_str() };
			}
			const Path fallback{ PathOps::Combine(Paths::ExecutableDirectory(), u8"../../Assets/Icons/Editor") };
			return std::filesystem::path{ fallback.c_str() };
		}

		/** セル index → アトラス UV 矩形(にじみ防止に 1 テクセル内側へ寄せる)。 */
		void CellUvRect(const uint32_t cell, const uint32_t atlasWidth, const uint32_t atlasHeight,
			float& uMin, float& vMin, float& uMax, float& vMax) noexcept
		{
			const float cellX{ static_cast<float>((cell % kAtlasCols) * kCellSize) };
			const float cellY{ static_cast<float>((cell / kAtlasCols) * kCellSize) };
			const float width{ static_cast<float>(atlasWidth) };
			const float height{ static_cast<float>(atlasHeight) };
			uMin = (cellX + 1.0f) / width;
			vMin = (cellY + 1.0f) / height;
			uMax = (cellX + kCellSize - 1.0f) / width;
			vMax = (cellY + kCellSize - 1.0f) / height;
		}
	}

	EditorIconFeature::EditorIconFeature(rhi::Device& device, GpuUploadManager& uploads,
		ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		CreateAtlas(uploads);

		// LDR カラー合成 PSO。深度ターゲットは持たず(深度は PS で SRV 手動テスト = DebugPrimitives 規約)、
		// tonemap 後の LDR(B8G8R8A8)へプリマルチプライドアルファで合成する(GridPass と同じブレンド式)。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.EditorIcon", "VsEditorIcon");
			desc.pixelShader = shaders.GetBytecode("Passes.EditorIcon", "PsEditorIcon");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.blend[0].blendEnable = true;
			desc.blend[0].srcColor = rhi::BlendFactor::One;
			desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
			desc.blend[0].colorOp = rhi::BlendOp::Add;
			desc.blend[0].srcAlpha = rhi::BlendFactor::One;
			desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
			desc.blend[0].alphaOp = rhi::BlendOp::Add;
			desc.debugName = u8"EditorIconPipeline";
			_colorPipeline = CreateLdrPipelines(psoCache, desc);
		}

		// ピッキング ID PSO。PickingPass の ID ターゲット(R32_Uint)+シーン深度(DSV)構成に一致させる。
		// メッシュの depth EQUAL と違い、ビルボードは深度を書いていないので GreaterEqual(reverse-Z の
		// 可視判定)で「シーンに隠されていないアイコン」だけ ID を残す。メッシュ packet の後に実行される
		// (feature 登録順)ため、見えているアイコンはメッシュ ID を上書きする = アイコンクリック優先。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.EditorIcon", "VsEditorIcon");
			desc.pixelShader = shaders.GetBytecode("Passes.EditorIcon", "PsEditorIconId");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = true;
			desc.depthStencil.depthWriteEnable = false;
			desc.depthStencil.depthCompareOp = rhi::CompareOp::GreaterEqual;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R32_Uint;
			desc.depthFormat = rhi::TextureFormat::D32_Float;
			desc.debugName = u8"EditorIconIdPipeline";
			_idPipeline = psoCache.GetOrCreate(desc);
		}

		// 選択マスク PSO。SelectionOutlinePass のマスクターゲット(R8_Unorm・深度なし)構成に一致させる。
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.EditorIcon", "VsEditorIcon");
			desc.pixelShader = shaders.GetBytecode("Passes.EditorIcon", "PsEditorIconMask");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R8_Unorm;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = u8"EditorIconMaskPipeline";
			_maskPipeline = psoCache.GetOrCreate(desc);
		}
	}

	EditorIconFeature::~EditorIconFeature()
	{
		if (_atlas.IsValid())
		{
			_device.DestroyTexture(_atlas);
		}
	}

	void EditorIconFeature::CreateAtlas(GpuUploadManager& uploads)
	{
		// Engine/Assets/Icons/Editor/*.png を走査してカバレッジ(アルファ)を読む。ファイル名(拡張子
		// なし)がアイコン名。走査順はファイル名昇順に固定(セル割当を決定的にする)。
		struct LoadedIcon final
		{
			std::u8string name{};
			std::vector<uint8_t> coverage{};
		};
		std::vector<LoadedIcon> icons{};

		const std::filesystem::path directory{ ResolveIconDirectory() };
		std::error_code ec{};
		for (const std::filesystem::directory_entry& entry :
			std::filesystem::directory_iterator{ directory, ec })
		{
			std::error_code fileEc{};
			if (!entry.is_regular_file(fileEc))
			{
				continue;
			}
			std::u8string extension{ entry.path().extension().u8string() };
			std::transform(extension.begin(), extension.end(), extension.begin(),
				[](const char8_t c) { return static_cast<char8_t>(std::tolower(static_cast<unsigned char>(c))); });
			if (extension != u8".png")
			{
				continue;
			}

			std::ifstream file{ entry.path(), std::ios::binary };
			std::vector<char> bytes{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
			Image2D image{};
			if (bytes.empty() || !ImageUtils::DecompressImage(
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(bytes.data()), bytes.size() },
				ImageFormat::Png, image))
			{
				ZEN_LOG(LogEditorIcons, Warning, u8"アイコン PNG のデコードに失敗: {Path}",
					entry.path().u8string().c_str());
				continue;
			}
			LoadedIcon icon{ entry.path().stem().u8string(), {} };
			if (!ExtractCoverage(image, icon.coverage))
			{
				ZEN_LOG(LogEditorIcons, Warning,
					u8"アイコン PNG は 64x64(RGBA/グレースケール)契約: {Path}({Width}x{Height})",
					entry.path().u8string().c_str(), image.GetWidth(), image.GetHeight());
				continue;
			}
			icons.push_back(std::move(icon));
		}
		if (ec)
		{
			ZEN_LOG(LogEditorIcons, Warning, u8"アイコンディレクトリを開けない: {Path}",
				directory.u8string().c_str());
		}
		std::sort(icons.begin(), icons.end(),
			[](const LoadedIcon& a, const LoadedIcon& b) { return a.name < b.name; });

		// セル 0 = プレースホルダ、1..N = 読めた PNG。
		_atlasCells = 1 + static_cast<uint32_t>(icons.size());
		const uint32_t atlasWidth{ kAtlasCols * kCellSize };
		const uint32_t atlasHeight{ AtlasRows(_atlasCells) * kCellSize };
		std::vector<uint8_t> pixels(static_cast<size_t>(atlasWidth) * atlasHeight, 0);
		RasterizePlaceholder(pixels.data(), atlasWidth);
		for (uint32_t index{ 0 }; index < icons.size(); ++index)
		{
			const uint32_t cell{ 1 + index };
			const uint32_t cellX{ (cell % kAtlasCols) * kCellSize };
			const uint32_t cellY{ (cell / kAtlasCols) * kCellSize };
			for (uint32_t y{ 0 }; y < kCellSize; ++y)
			{
				std::memcpy(pixels.data() + static_cast<size_t>(cellY + y) * atlasWidth + cellX,
					icons[index].coverage.data() + static_cast<size_t>(y) * kCellSize, kCellSize);
			}
			_iconCells.emplace(StringId{ StringView{ icons[index].name.data(), icons[index].name.size() } }, cell);
		}
		ZEN_LOG(LogEditorIcons, Info, u8"エディタアイコン {Count} 件をアトラス化({Dir})",
			static_cast<int32_t>(icons.size()), directory.u8string().c_str());

		rhi::TextureCreateDesc desc{};
		desc.width = atlasWidth;
		desc.height = atlasHeight;
		desc.format = rhi::TextureFormat::R8_Unorm;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = u8"EditorIconAtlas";
		_atlas = _device.CreateTexture(desc);
		_atlasSrv = _device.GetSrvIndex(_atlas);

		// 行ピッチ整形・レイアウト遷移・転送は GpuUploadManager のバッチに委ねる(描画前 Flush で 1 submit)。
		uploads.UploadTexture(_atlas, 0, 0, Span<const std::byte>{
			reinterpret_cast<const std::byte*>(pixels.data()), pixels.size() });
	}

	uint32_t EditorIconFeature::ResolveCell(const StringId icon)
	{
		if (const auto it{ _iconCells.find(icon) }; it != _iconCells.end())
		{
			return it->second;
		}
		if (_warnedIcons.insert(icon).second)
		{
			ZEN_LOG(LogEditorIcons, Warning,
				u8"アイコン PNG が見つからない(プレースホルダ表示): {Name}", icon.ToString().GetData());
		}
		return 0; // プレースホルダ
	}

	EditorIconHandle EditorIconFeature::AcquireIcon(const EditorIconDesc& desc)
	{
		return _icons.emplace(EditorIconInstance{ desc });
	}

	void EditorIconFeature::UpdateIcon(const EditorIconHandle handle, const EditorIconDesc& desc)
	{
		if (EditorIconInstance* icon{ _icons.get(handle) })
		{
			icon->desc = desc;
		}
	}

	void EditorIconFeature::ReleaseIcon(const EditorIconHandle handle)
	{
		const EditorIconInstance* icon{ _icons.get(handle) };
		if (icon == nullptr)
		{
			return; // 無効/解放済みハンドルは no-op(冪等)
		}
		if (icon->selected)
		{
			--_selectedCount; // 選択中のまま消えるアイコンのぶんカウントを戻す
		}
		(void)_icons.erase(handle);
	}

	void EditorIconFeature::SetPickingId(const EditorIconHandle handle, const uint32_t pickingId)
	{
		if (EditorIconInstance* icon{ _icons.get(handle) })
		{
			icon->pickingId = pickingId;
		}
	}

	void EditorIconFeature::SetSelected(const EditorIconHandle handle, const bool selected)
	{
		if (EditorIconInstance* icon{ _icons.get(handle) })
		{
			if (icon->selected != selected)
			{
				icon->selected = selected;
				_selectedCount += selected ? 1u : static_cast<uint32_t>(-1);
			}
		}
	}

	void EditorIconFeature::ClearSelection()
	{
		if (_selectedCount == 0)
		{
			return;
		}
		for (EditorIconInstance& icon : _icons)
		{
			icon.selected = false;
		}
		_selectedCount = 0;
	}

	void EditorIconFeature::CollectDrawPackets(RenderView& view)
	{
		// 表示の真実は per-view 設定。false なら 3 リストとも提出しない(非表示アイコンはクリックも奪わない)。
		if (!view.GetSettings().showEditorIcons || _icons.size() == 0)
		{
			return;
		}
		const bool wantIcons{ view.NeedsDrawList(DrawListTags::EditorIcon) };
		const bool wantPicking{ view.NeedsDrawList(DrawListTags::Picking) };
		const bool wantSelection{ view.NeedsDrawList(DrawListTags::SelectionMask) && _selectedCount > 0 };
		if (!wantIcons && !wantPicking && !wantSelection)
		{
			return;
		}

		const float viewportWidth{ static_cast<float>(view.GetWidth()) };
		const float viewportHeight{ static_cast<float>(view.GetHeight()) };
		const uint32_t atlasWidth{ kAtlasCols * kCellSize };
		const uint32_t atlasHeight{ AtlasRows(_atlasCells) * kCellSize };

		for (const EditorIconInstance& icon : _icons)
		{
			float uMin{ 0.0f };
			float vMin{ 0.0f };
			float uMax{ 0.0f };
			float vMax{ 0.0f };
			CellUvRect(ResolveCell(icon.desc.icon), atlasWidth, atlasHeight, uMin, vMin, uMax, vMax);

			IconPushConstants push{};
			push.gIconWorldPos = icon.desc.position;
			push.gIconSizePx = _iconSizePx;
			push.gUvMin = Vector2f{ uMin, vMin };
			push.gUvMax = Vector2f{ uMax, vMax };
			push.gTint = Vector4f{ icon.desc.tint.GetR(), icon.desc.tint.GetG(),
				icon.desc.tint.GetB(), icon.desc.tint.GetA() };
			push.gAtlasSrv = _atlasSrv;
			push.gIconPickingId = icon.pickingId;
			push.gViewportSize = Vector2f{ viewportWidth, viewportHeight };

			if (wantIcons)
			{
				// sortKey = 奥→手前(アルファ合成順)。view 深度 = clip.w(正の float はビットパターンが
				// 大小順を保つ)を反転して昇順ソートに乗せる。カメラ背後(w<=0)は VS 側で退化する。
				const Vector4f clip{ view.GetViewProj() * Vector4f{
					icon.desc.position.GetX(), icon.desc.position.GetY(), icon.desc.position.GetZ(), 1.0f } };
				const float depth{ (std::max)(clip.GetW(), 0.0f) };
				uint32_t depthBits{ 0 };
				std::memcpy(&depthBits, &depth, sizeof(depthBits));
				// PSO は packet が運ぶので、描く先(SceneOverlay の FinalColor = view の表示先の形式)をここで決める。
				// 描く側(EditorIconPass)が描く先の形式と一致することを確かめる。
				DrawPacket packet{ DrawPacket::CreateDraw(StringId{ u8"EditorIcon" },
					_colorPipeline.For(LdrOutputFormat(view.GetDisplayOutput())), 6, ~static_cast<uint64_t>(depthBits)) };
				packet.SetPushConstants(push);
				view.AddDrawPacket(DrawListTags::EditorIcon, std::move(packet));
			}
			if (wantPicking && icon.pickingId != 0)
			{
				// パケットが専用 PSO を運ぶ(ID パスの set-once メッシュ PSO を上書き)。b1 はパス側の
				// set-once が生きている(SetPipeline は root CBV を無効化しない)。
				DrawPacket packet{ DrawPacket::CreateDraw(StringId{ u8"EditorIconPicking" }, _idPipeline, 6) };
				packet.SetPushConstants(push);
				view.AddDrawPacket(DrawListTags::Picking, std::move(packet));
			}
			if (wantSelection && icon.selected)
			{
				DrawPacket packet{ DrawPacket::CreateDraw(StringId{ u8"EditorIconMask" }, _maskPipeline, 6) };
				packet.SetPushConstants(push);
				view.AddDrawPacket(DrawListTags::SelectionMask, std::move(packet));
			}
		}
	}
}
