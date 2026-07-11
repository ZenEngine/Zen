#pragma once
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRhi/RhiFwd.h>
#include <unordered_map>
#include <vector>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h

	/**
	* Guid → テクスチャ GPU 実体(`TextureRenderResource`=テクスチャ+bindless SRV)のブリッジキャッシュ。
	* Engine の `ResTexture` は CPU ピクセルのみを持ち、GPU 化はここが担う(Engine は Renderer を知らない)。
	*
	* hot-reload: `Invalidate(guid)` はエントリを retire 列へ移すだけ。呼び側(binder)が同一呼び出し内で
	* 参照マテリアルの結線を引き直し(SRV 再焼き込み)、旧実体は `DrainRetired`(フレーム末)で Destroy
	* される(RHI の遅延破棄がフェンスで守る=stale SRV 読みのインフライトも安全)。
	*/
	class TextureRenderCache final
	{
	public:
		TextureRenderCache(rhi::Device& device, GpuUploadManager& uploads);
		~TextureRenderCache();

		TextureRenderCache(const TextureRenderCache&) = delete;
		TextureRenderCache& operator=(const TextureRenderCache&) = delete;

		/**
		* ResTexture(CPU ピクセル)から GPU 実体を解決する(Guid キャッシュ)。
		* ピクセル無し/GPU 生成失敗は nullptr(呼び側は SRV 未解決として扱う)。
		*/
		[[nodiscard]] const TextureRenderResource* Resolve(const ResTexture& texture);

		/** エントリを retire 列へ移す(hot-reload)。true = エントリがあった(呼び側が結線を引き直す)。 */
		bool Invalidate(const Guid& guid);

		/** retire 済みの旧実体を破棄する(フレーム末に 1 回)。 */
		void DrainRetired();

	private:
		rhi::Device& _device;
		GpuUploadManager& _uploads;
		std::unordered_map<Guid, TextureRenderResource> _entries{};
		std::vector<TextureRenderResource> _retired{};
	};
}
