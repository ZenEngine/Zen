#pragma once
#include <ZnUi/UiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <unordered_map>

struct ImTextureData;

namespace zen
{
	/**
	* Dear ImGuiの描画バックエンド(自前RHI / bindless実装)。
	*
	* - 頂点・インデックスはフレームのトランジェントメモリに書き、頂点はByteAddressBufferの
	*   vertex pullingで読む(InputLayoutなし)。
	* - テクスチャはbindless SRVインデックスをそのままImTextureIDとして使う。
	*   エンジンのテクスチャをImGuiで表示したい場合は Device::GetSrvIndex(handle) を渡せばよい。
	* - ImGui 1.92の動的テクスチャ(ImGuiBackendFlags_RendererHasTextures)に対応。フォント
	*   アトラスはグリフ要求に応じて遅延生成・拡張され、毎フレームImTextureDataの要求を処理する。
	*   これにより日本語など広範な文字を事前範囲指定なしで表示できる(DynamicFont)。
	* - 入力・ウィンドウイベントはHAL(AppCoreのIWindowEventListener)経由で受け取り、UiRendererが
	*   ImGui IOへ変換する(imgui_impl_win32は不使用。全プラットフォームで同一経路)。
	*/
	class ZNUI_API ImGuiRenderer final
	{
	public:
		/** dpiScaleはウィンドウのモニタDPIスケール(HALのGetDpiScale由来)。 */
		ImGuiRenderer(rhi::Device& device, float dpiScale);
		~ImGuiRenderer();

		ImGuiRenderer(const ImGuiRenderer&) = delete;
		ImGuiRenderer& operator=(const ImGuiRenderer&) = delete;

		/**
		* フレーム先頭で呼ぶ。以降ImGui::*でUIを構築できる。
		* framebufferWidth/Heightはスワップチェーン(物理ピクセル)のサイズ。
		*/
		void NewFrame(uint32_t framebufferWidth, uint32_t framebufferHeight);

		/**
		* 構築したUIを描画する。RenderGraphのRasterパス(BeginRendering中)から呼ぶこと。
		* 内部でImGui::Render()を呼ぶ。
		*/
		void Render(rhi::CommandContext& commandContext);

		/**
		* ImGuiの動的テクスチャ要求(フォントatlasの生成/更新/破棄)を全て処理する。
		* ゲームUI(UiBatchRenderer)はImGuiパスより先に実行されるため、atlasに相乗りする
		* テキストを描く前に呼ぶこと(Render 内でも同処理が走る=二重呼びは無害)。
		*/
		void ProcessTextureRequests();

	private:
		void SetupFonts();
		void CreatePipeline();

		/** ImGuiのテクスチャ要求(生成/更新/破棄)を1つ処理する。 */
		void UpdateTexture(ImTextureData* textureData);
		/** ImTextureDataのピクセルをRHIテクスチャ全体へアップロードする(同期)。 */
		void UploadTexturePixels(rhi::TextureHandle texture, ImTextureData* textureData, bool firstCreate);

		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		std::unordered_map<ImTextureData*, rhi::TextureHandle> _textures{};
		PlatformInstant _lastFrameTime{ PlatformInstant::Now() };
	};
}
