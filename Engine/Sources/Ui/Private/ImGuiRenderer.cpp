#include <ZnUi/ImGuiRenderer.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnFileSystem/FileHandle.h>

#include <imgui.h>

#include "Shaders/ImGuiVS.h"
#include "Shaders/ImGuiPS.h"
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Windows/WindowsInstant.h>

#include <cstring>
#include <vector>

namespace zen
{
	namespace
	{
		/** シェーダ(ImGui.hlsl)のPushConstantsと一致させること。 */
		struct ImGuiPushConstants final
		{
			float scale[2];
			float translate[2];
			uint32_t vertexBufferIndex;
			uint32_t vertexOffsetBytes;
			uint32_t textureIndex;
			uint32_t padding;
		};
		static_assert(sizeof(ImDrawVert) == 20, "シェーダの頂点ストライドと一致しない");

		static_assert(sizeof(ImDrawIdx) == 2, "IndexFormat::Uint16前提");
	}

	void ImGuiRenderer::SetupAllocator()
	{
		IMGUI_CHECKVERSION();
		// ImGui の全確保(コンテキスト/描画リスト/アトラス)を Zen の Memory::Allocate(Tag::Ui)へ向ける。
		// **プロセス全体の設定**なので、最初の CreateContext より前に 1 回だけ呼ぶ。
		ImGui::SetAllocatorFunctions(
			[](size_t size, void*) -> void* { return Memory::Allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__, Memory::Tag::Ui); },
			[](void* pointer, void*) { Memory::Deallocate(pointer); },
			nullptr);
	}

	ImGuiContextScope::ImGuiContextScope(ImGuiContext* const context)
		: _previous{ ImGui::GetCurrentContext() }
	{
		ImGui::SetCurrentContext(context);
	}

	ImGuiContextScope::~ImGuiContextScope()
	{
		ImGui::SetCurrentContext(_previous);
	}

	ImGuiRenderer::ImGuiRenderer(rhi::Device& device, ImGuiContext* const context, float dpiScale)
		: _device{ device }
		, _context{ context }
	{
		// コンテキストは**所有しない**。生成/破棄は呼び出し側(UiRenderer 等)の責任で、
		// ここは渡されたコンテキストへバックエンドの状態を取り付けるだけ(本家バックエンドと同形)。
		ZEN_CHECK(context != nullptr);
		CheckCurrentContext();
		ImGuiIO& io{ ImGui::GetIO() };
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
		io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures; // 動的テクスチャ(1.92)に対応
		io.BackendFlags |= ImGuiBackendFlags_HasMouseCursors;    // カーソル形状をHAL経由で変更する
		io.BackendRendererName = "ZenRhi(bindless)";
		io.BackendPlatformName = "ZenAppCore(HAL)";
		ImGui::StyleColorsDark();

		// モニタのDPIスケールに合わせてUI全体とフォントを拡大する(物理ピクセルで鮮明に描く)。
		// プロセスはPer-Monitor-V2 DPI対応(Entry)なので、クライアント領域は物理ピクセル。
		ImGuiStyle& style{ ImGui::GetStyle() };
		style.ScaleAllSizes(dpiScale);   // 余白・角丸などのサイズ
		style.FontScaleDpi = dpiScale;   // 動的フォントを拡大率に応じた解像度でラスタライズ(1.92)

		SetupFonts();
		CreatePipeline();
	}

	ImGuiRenderer::~ImGuiRenderer()
	{
		// GPUが使用中でもRHIの遅延破棄が寿命を保証する。
		for (const auto& [textureData, texture] : _textures)
		{
			_device.DestroyTexture(texture);
		}
		_textures.clear();
		if (_pipeline.IsValid())
		{
			_device.DestroyPipeline(_pipeline);
		}
		if (_pipeline10Bit.IsValid())
		{
			_device.DestroyPipeline(_pipeline10Bit);
		}
		// DestroyContext は呼ばない(所有者の仕事)。
	}

	void ImGuiRenderer::CheckCurrentContext() const
	{
		ZEN_CHECK_MSG(ImGui::GetCurrentContext() == _context,
			u8"ImGuiRenderer: 初期化時のコンテキストがカレントでない。ImGuiContextScope で囲むこと");
	}

	namespace
	{
		/**
		* Noto Sans CJK JP のファイル実体(プロセスで 1 本)。
		*
		* コンテキストは窓ごとに分かれるが、**フォントのバイト列だけは共有する**。
		* AddFontFromFileTTF は読み込んだ全バイトをアトラス所有のメモリへ置くので、窓ごとに呼ぶと
		* 16MB 級の CJK フォントがその数だけ載る。ラスタライズ結果(アトラステクスチャ)は 1.92 の
		* 動的生成で「実際に要求されたグリフ」しか持たないため小さく、共有する必要がない
		* (むしろ ImTextureData を共有すると複数バックエンドが同じテクスチャの生成要求を奪い合う)。
		* 分け方は「重い入力データは共有・軽い生成物は各自」。
		*
		* 寿命はプロセス終了まで。FontDataOwnedByAtlas = false で渡すので、アトラス破棄では解放されない。
		*/
		std::vector<std::byte>& SharedFontFileData()
		{
			static std::vector<std::byte> data{ []
			{
				IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
				Path fontPath{ PathOps::Combine(Paths::AssetDirectory(), u8"Fonts/NotoSansCJKjp-Regular.otf") };
				if (!files.FileExists(fontPath))
				{
					fontPath = PathOps::Combine(Paths::ExecutableDirectory(), u8"../../Assets/Fonts/NotoSansCJKjp-Regular.otf");
				}
				std::vector<std::byte> bytes{};
				if (const std::unique_ptr<IFileHandle> handle{ files.OpenRead(fontPath.c_str()) })
				{
					const int64_t size{ handle->Size() };
					if (size > 0)
					{
						bytes.resize(static_cast<size_t>(size));
						if (!handle->ReadExactly(Span<std::byte>{ bytes.data(), bytes.size() }))
						{
							bytes.clear();
						}
					}
				}
				return bytes;
			}() };
			return data;
		}
	}

	void ImGuiRenderer::SetupFonts()
	{
		ImGuiIO& io{ ImGui::GetIO() };

		// 日本語対応フォント(Noto Sans CJK JP / OFL-1.1)。1.92の動的テクスチャにより
		// グリフ範囲を事前指定せずとも、必要な文字が要求時に遅延ラスタライズされる。
		std::vector<std::byte>& fontData{ SharedFontFileData() };
		if (!fontData.empty())
		{
			ImFontConfig config{};
			config.FontDataOwnedByAtlas = false; // 実体は SharedFontFileData が持つ(コンテキスト間で共有)
			io.Fonts->AddFontFromMemoryTTF(fontData.data(), static_cast<int>(fontData.size()), 18.0f, &config);
		}
		else
		{
			// 見つからなければ既定フォント(英数字のみ)にフォールバックする。
			io.Fonts->AddFontDefault();
		}
	}

	void ImGuiRenderer::UpdateTexture(ImTextureData* textureData)
	{
		switch (textureData->Status)
		{
		case ImTextureStatus_WantCreate:
		{
			ZEN_ASSERT(textureData->Format == ImTextureFormat_RGBA32);
			rhi::TextureCreateDesc desc{};
			desc.width = static_cast<uint32_t>(textureData->Width);
			desc.height = static_cast<uint32_t>(textureData->Height);
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.debugName = u8"ImGuiFontAtlas";
			const rhi::TextureHandle texture{ _device.CreateTexture(desc) };
			ZEN_ASSERT(texture.IsValid());

			UploadTexturePixels(texture, textureData, /*firstCreate*/ true);
			_textures.emplace(textureData, texture);

			// bindless SRVインデックスがそのままImTextureIDになる。
			textureData->SetTexID(static_cast<ImTextureID>(_device.GetSrvIndex(texture)));
			textureData->SetStatus(ImTextureStatus_OK);
			break;
		}
		case ImTextureStatus_WantUpdates:
		{
			// 部分更新はテクスチャ全体を再アップロードして反映する(更新は稀)。
			const rhi::TextureHandle texture{ _textures.at(textureData) };
			UploadTexturePixels(texture, textureData, /*firstCreate*/ false);
			textureData->SetStatus(ImTextureStatus_OK);
			break;
		}
		case ImTextureStatus_WantDestroy:
		{
			// RHIの遅延破棄がGPU使用中でも寿命を保証するため、即時破棄してよい。
			if (const auto it{ _textures.find(textureData) }; it != _textures.end())
			{
				_device.DestroyTexture(it->second);
				_textures.erase(it);
			}
			textureData->SetTexID(ImTextureID_Invalid);
			textureData->SetStatus(ImTextureStatus_Destroyed);
			break;
		}
		default:
			break;
		}
	}

	void ImGuiRenderer::UploadTexturePixels(rhi::TextureHandle texture, ImTextureData* textureData, bool firstCreate)
	{
		const uint32_t width{ static_cast<uint32_t>(textureData->Width) };

		// ステージングバッファへ行ピッチを合わせてコピーし、テクスチャへ転送する。
		const rhi::TextureUploadLayout layout{ _device.GetTextureUploadLayout(texture, 0) };
		const rhi::BufferDesc stagingDesc
		{
			.sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::Upload,
			.debugName = u8"ImGuiFontUpload"
		};
		const rhi::BufferHandle staging{ _device.CreateBuffer(stagingDesc) };

		uint8_t* mapped{ static_cast<uint8_t*>(_device.GetMappedAddress(staging)) };
		const uint8_t* pixels{ static_cast<const uint8_t*>(textureData->GetPixels()) };
		const uint32_t sourceRowBytes{ width * static_cast<uint32_t>(textureData->BytesPerPixel) };
		for (uint32_t row{ 0 }; row < layout.numRows; ++row)
		{
			std::memcpy(mapped + row * layout.rowPitchInBytes, pixels + row * sourceRowBytes, sourceRowBytes);
		}

		rhi::CommandContext* commandContext{ _device.AcquireContext(rhi::CommandQueueType::Graphics) };
		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{
				.texture = texture,
				.before = firstCreate ? rhi::PipelineAccess::Undefined : rhi::PipelineAccess::SrvPixel,
				.after = rhi::PipelineAccess::CopyDst
			});
		commandContext->CopyBufferToTexture(texture, 0, 0, staging, 0);
		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{
				.texture = texture,
				.before = rhi::PipelineAccess::CopyDst,
				.after = rhi::PipelineAccess::SrvPixel
			});

		rhi::CommandContext* contexts[]{ commandContext };
		const rhi::SyncPoint syncPoint{ _device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts) };
		_device.WaitCpu(syncPoint);
		_device.DestroyBuffer(staging);
	}

	void ImGuiRenderer::CreatePipeline()
	{
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(g_ImGuiVS), sizeof(g_ImGuiVS) };
		desc.pixelShader = zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(g_ImGuiPS), sizeof(g_ImGuiPS) };
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.blend[0] = rhi::RenderTargetBlendDesc
		{
			.blendEnable = true,
			.srcColor = rhi::BlendFactor::SrcAlpha,
			.dstColor = rhi::BlendFactor::InvSrcAlpha,
			.colorOp = rhi::BlendOp::Add,
			.srcAlpha = rhi::BlendFactor::One,
			.dstAlpha = rhi::BlendFactor::InvSrcAlpha,
			.alphaOp = rhi::BlendOp::Add,
			.writeMask = 0xF
		};
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.debugName = u8"ImGuiPipeline";

		_pipeline = _device.CreateGraphicsPipeline(desc);
		ZEN_ASSERT(_pipeline.IsValid());
		desc.colorFormats[0] = rhi::TextureFormat::R10G10B10A2_Unorm; // SDR の 10 bit のバックバッファ
		desc.debugName = u8"ImGuiPipeline10Bit";
		_pipeline10Bit = _device.CreateGraphicsPipeline(desc);
		ZEN_ASSERT(_pipeline10Bit.IsValid());
	}

	void ImGuiRenderer::NewFrame(uint32_t framebufferWidth, uint32_t framebufferHeight)
	{
		CheckCurrentContext();
		_drawData = nullptr; // このフレームの draw data は PrepareRender で確定する
		ImGuiIO& io{ ImGui::GetIO() };

		// 表示サイズ(物理ピクセル)。マウス座標もクライアント物理ピクセルなので1:1。
		io.DisplaySize = ImVec2{ static_cast<float>(framebufferWidth), static_cast<float>(framebufferHeight) };
		io.DisplayFramebufferScale = ImVec2{ 1.0f, 1.0f };

		// 経過時間(単調増加クロック)。
		const PlatformInstant now{ PlatformInstant::Now() };
		const float delta{ static_cast<float>(now.DurationSince(_lastFrameTime).AsNanoSeconds()) * 1e-9f };
		_lastFrameTime = now;
		io.DeltaTime = delta > 0.0f ? delta : 1.0f / 60.0f;

		ImGui::NewFrame();
	}

	void ImGuiRenderer::ProcessTextureRequests()
	{
		CheckCurrentContext();
		// platform_io.Textures = 登録済み全テクスチャ(drawData->Textures と同じ集合の上位集合)。
		for (ImTextureData* textureData : ImGui::GetPlatformIO().Textures)
		{
			if (textureData->Status != ImTextureStatus_OK)
			{
				UpdateTexture(textureData);
			}
		}
	}

	void ImGuiRenderer::PrepareRender()
	{
		CheckCurrentContext();
		ImGui::Render();
		// draw data はここ(単一スレッド)で掴む。Render はカレントコンテキストを見ない
		// — 記録ラムダは並列ワーカーで走り得るが、ImGui のカレントは単なるグローバル変数なので、
		//   そこで GetDrawData() を引くと他窓のコンテキストを読みかねない。
		_drawData = ImGui::GetDrawData();

		// 動的テクスチャの生成/更新/破棄要求(DynamicFont)をここ=**グラフ構築時(単一スレッド)**で
		// 処理する。record ラムダ内で行うと並列記録ワーカーからの CreateTexture/Submit になり、
		// デバイスのスレッディング契約違反(THandlePool 再配置で他スレッドの slot 参照が死ぬ=
		// 間欠クラッシュ)。platform_io.Textures は drawData->Textures の上位集合なので、
		// UiBatchRenderer が相乗りする atlas 更新もまとめて反映される。
		ProcessTextureRequests();
	}

	void ImGuiRenderer::Render(rhi::CommandContext& commandContext, const rhi::TextureFormat targetFormat)
	{
		// PrepareRender(ImGui::Render + テクスチャ要求処理)済みが前提。ここは記録スレッドで
		// 走り得るため、デバイス操作はトランジェント確保と描画コマンドのみ。
		const ImDrawData* drawData{ _drawData };
		if (!drawData)
		{
			return;
		}

		if (drawData->CmdListsCount == 0 || drawData->TotalVtxCount == 0
			|| drawData->DisplaySize.x <= 0.0f || drawData->DisplaySize.y <= 0.0f)
		{
			return;
		}

		// 頂点・インデックスをフレームのトランジェントメモリへまとめてコピーする。
		const uint64_t vertexBytes{ static_cast<uint64_t>(drawData->TotalVtxCount) * sizeof(ImDrawVert) };
		const uint64_t indexBytes{ static_cast<uint64_t>(drawData->TotalIdxCount) * sizeof(ImDrawIdx) };
		const rhi::TransientAllocation vertexMemory{ _device.AllocateTransient(vertexBytes, 4) };
		const rhi::TransientAllocation indexMemory{ _device.AllocateTransient(indexBytes, 4) };

		{
			uint8_t* vertexDst{ static_cast<uint8_t*>(vertexMemory.cpuAddress) };
			uint8_t* indexDst{ static_cast<uint8_t*>(indexMemory.cpuAddress) };
			for (int listIndex{ 0 }; listIndex < drawData->CmdListsCount; ++listIndex)
			{
				const ImDrawList* drawList{ drawData->CmdLists[listIndex] };
				std::memcpy(vertexDst, drawList->VtxBuffer.Data, drawList->VtxBuffer.Size * sizeof(ImDrawVert));
				std::memcpy(indexDst, drawList->IdxBuffer.Data, drawList->IdxBuffer.Size * sizeof(ImDrawIdx));
				vertexDst += drawList->VtxBuffer.Size * sizeof(ImDrawVert);
				indexDst += drawList->IdxBuffer.Size * sizeof(ImDrawIdx);
			}
		}

		commandContext.SetPipeline(targetFormat == rhi::TextureFormat::R10G10B10A2_Unorm ? _pipeline10Bit : _pipeline);
		commandContext.SetIndexBuffer(indexMemory.gpuAddress, indexBytes, rhi::IndexFormat::Uint16);

		ImGuiPushConstants pushConstants{};
		pushConstants.scale[0] = 2.0f / drawData->DisplaySize.x;
		pushConstants.scale[1] = -2.0f / drawData->DisplaySize.y;
		pushConstants.translate[0] = -1.0f - drawData->DisplayPos.x * pushConstants.scale[0];
		pushConstants.translate[1] = 1.0f - drawData->DisplayPos.y * pushConstants.scale[1];
		pushConstants.vertexBufferIndex = vertexMemory.srvIndex;

		const ImVec2 clipOffset{ drawData->DisplayPos };
		uint32_t vertexBase{ 0 };
		uint32_t indexBase{ 0 };
		for (int listIndex{ 0 }; listIndex < drawData->CmdListsCount; ++listIndex)
		{
			const ImDrawList* drawList{ drawData->CmdLists[listIndex] };
			for (int commandIndex{ 0 }; commandIndex < drawList->CmdBuffer.Size; ++commandIndex)
			{
				const ImDrawCmd& command{ drawList->CmdBuffer[commandIndex] };
				if (command.UserCallback)
				{
					command.UserCallback(drawList, &command);
					continue;
				}

				const float clipLeft{ command.ClipRect.x - clipOffset.x };
				const float clipTop{ command.ClipRect.y - clipOffset.y };
				const float clipRight{ command.ClipRect.z - clipOffset.x };
				const float clipBottom{ command.ClipRect.w - clipOffset.y };
				if (clipRight <= clipLeft || clipBottom <= clipTop)
				{
					continue;
				}

				commandContext.SetScissorRect(rhi::ScissorRect
					{
						.left = static_cast<int32_t>(clipLeft > 0.0f ? clipLeft : 0.0f),
						.top = static_cast<int32_t>(clipTop > 0.0f ? clipTop : 0.0f),
						.right = static_cast<int32_t>(clipRight),
						.bottom = static_cast<int32_t>(clipBottom)
					});

				pushConstants.vertexOffsetBytes = vertexMemory.offsetInBytes + (vertexBase + command.VtxOffset) * sizeof(ImDrawVert);
				pushConstants.textureIndex = static_cast<uint32_t>(command.GetTexID());
				commandContext.SetPushConstants(pushConstants);

				commandContext.DrawIndexed(command.ElemCount, 1, indexBase + command.IdxOffset, 0, 0);
			}
			vertexBase += static_cast<uint32_t>(drawList->VtxBuffer.Size);
			indexBase += static_cast<uint32_t>(drawList->IdxBuffer.Size);
		}
	}
}
