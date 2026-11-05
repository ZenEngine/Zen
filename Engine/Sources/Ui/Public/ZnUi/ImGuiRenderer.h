#pragma once
#include <ZnUi/UiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <unordered_map>

struct ImTextureData;
struct ImDrawData;
struct ImGuiContext;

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
	*
	* **コンテキストは所有しない**(本家バックエンドと同じ契約)。生成/破棄は呼び出し側が行い、
	* このクラスは渡されたコンテキストに対してバックエンド固有の状態(PSO/テクスチャ表/フォント)を
	* 取り付けるだけ。したがって窓ごとにコンテキストを分ければ、そのままマルチウィンドウにできる。
	*
	* 呼び出し規約: NewFrame / PrepareRender を呼ぶ前に、**このレンダラを初期化したコンテキストを
	* カレントにしておくこと**(ImGuiContextScope を使う)。ImGui の API は全てグローバルの
	* カレントコンテキストを見るため、UI 構築コードも同じスコープ内に入れる必要がある。
	* 各入口でカレントが一致するかを検査するので、設定漏れは即座に落ちる。
	* Render だけは例外で、カレントに依存しない(下記)。
	*/
	class ZNUI_API ImGuiRenderer final
	{
	public:
		/**
		* ImGui のアロケータを Zen の Memory(Tag::Ui)へ向ける。**プロセス全体の設定**なので
		* 最初の CreateContext より前に 1 回だけ呼ぶこと(同じ関数での再呼び出しは無害)。
		*/
		static void SetupAllocator();

		/**
		* @param context このレンダラが受け持つコンテキスト(呼び出し側が所有)。呼び出し時点で
		*                カレントである必要がある。IO/スタイル/フォントはここへ設定する。
		* @param dpiScale ウィンドウのモニタDPIスケール(HALのGetDpiScale由来)。
		*/
		ImGuiRenderer(rhi::Device& device, ImGuiContext* context, float dpiScale);
		~ImGuiRenderer();

		ImGuiRenderer(const ImGuiRenderer&) = delete;
		ImGuiRenderer& operator=(const ImGuiRenderer&) = delete;

		/**
		* フレーム先頭で呼ぶ。以降ImGui::*でUIを構築できる。
		* framebufferWidth/Heightはスワップチェーン(物理ピクセル)のサイズ。
		*/
		void NewFrame(uint32_t framebufferWidth, uint32_t framebufferHeight);

		/**
		* フレームの ImGui を確定する(ImGui::Render())+動的テクスチャ要求(フォント atlas の
		* 生成/更新/破棄)を全て処理する。**単一スレッド(グラフ構築時)で、Execute より前に呼ぶこと**
		* — テクスチャ生成/同期アップロードを伴うため、並列記録スレッド(Render)からは行えない
		* (デバイスのスレッディング契約)。UiBatchRenderer が相乗りする atlas 更新もここで反映される。
		*/
		void PrepareRender();

		/**
		* 構築済みの draw data を描画する。RenderGraphのRasterパス(BeginRendering中)から呼ぶこと。
		* PrepareRender 済みが前提(こちらは記録スレッド可: トランジェント確保と描画のみ)。
		*
		* **カレントコンテキストを参照しない**: 描画する draw data は PrepareRender が単一スレッドで
		* 掴んだものを使う。ImGui のカレントコンテキストはただのグローバル変数なので、並列記録
		* ワーカーから GetDrawData() を引くと「たまたま最後に設定されたコンテキスト」を読む。
		* コンテキストが 1 個のうちは偶然動くが、窓ごとに分けた瞬間に壊れる。
		* targetFormat = 描く先の形式(バックバッファ / UI の層。B8G8R8A8 か R10G10B10A2 = SDR の 10 bit 出力)。
		*/
		void Render(rhi::CommandContext& commandContext, rhi::TextureFormat targetFormat = rhi::TextureFormat::B8G8R8A8_Unorm);

		/** このレンダラが受け持つコンテキスト(非所有)。 */
		[[nodiscard]] ImGuiContext* Context() const { return _context; }

		/**
		* ImGuiの動的テクスチャ要求(フォントatlasの生成/更新/破棄)を全て処理する。
		* テクスチャ生成/破棄を伴うため単一スレッド(グラフ構築時)専用。通常は PrepareRender 経由。
		*/
		void ProcessTextureRequests();

	private:
		/** 各入口で「初期化時のコンテキストがカレントか」を検査する(設定漏れの即死)。 */
		void CheckCurrentContext() const;

		void SetupFonts();
		void CreatePipeline();

		/** ImGuiのテクスチャ要求(生成/更新/破棄)を1つ処理する。 */
		void UpdateTexture(ImTextureData* textureData);
		/** ImTextureDataのピクセルをRHIテクスチャ全体へアップロードする(同期)。 */
		void UploadTexturePixels(rhi::TextureHandle texture, ImTextureData* textureData, bool firstCreate);

		rhi::Device& _device;
		ImGuiContext* _context{};   // 非所有(所有者が生成/破棄する)。カレント検査にだけ使う
		ImDrawData* _drawData{};    // PrepareRender が掴む。Render はこれだけを見る
		rhi::PipelineHandle _pipeline{};       // B8G8R8A8
		rhi::PipelineHandle _pipeline10Bit{};  // R10G10B10A2(SDR の 10 bit のバックバッファ。HdrOutput.md §11)
		std::unordered_map<ImTextureData*, rhi::TextureHandle> _textures{};
		PlatformInstant _lastFrameTime{ PlatformInstant::Now() };
	};

	/**
	* ImGui のカレントコンテキストを差し替える RAII スコープ。
	*
	* ImGui の API は全てグローバルのカレントコンテキストを見るので、切り替えの責任は
	* 「NewFrame → UI 構築 → PrepareRender」を囲む**呼び出し側**にある(バックエンドの中には
	* 隠せない。隠すと UI 構築コードが素通りしてしまう)。窓ごとの処理をこれで包むこと。
	*
	* 入れ子にしても、抜けるときに元のコンテキストへ戻る。
	*/
	class ZNUI_API ImGuiContextScope final
	{
	public:
		explicit ImGuiContextScope(ImGuiContext* context);
		~ImGuiContextScope();

		ImGuiContextScope(const ImGuiContextScope&) = delete;
		ImGuiContextScope& operator=(const ImGuiContextScope&) = delete;

	private:
		ImGuiContext* _previous{};
	};
}
