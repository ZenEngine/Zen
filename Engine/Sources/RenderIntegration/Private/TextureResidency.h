#pragma once
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResTextureCube.h>

namespace zen
{
	class RenderTextureSystem; // ZnRenderer/RenderTextureSystem.h

	/**
	* Engine の Res*(純 CPU データ)→ RenderTextureSystem(renderer 側 GPU 実体所有者)の薄い翻訳層。
	* リソースの identity(Guid+世代)からキーを、CPU フィールドから Desc を組んで委譲するだけで、
	* 状態は持たない(GPU 実体の所有・retire は全て RenderTextureSystem 側)。
	* Renderer が Engine 型を知らずに済むための片方向アダプタ(依存は Integration→両者のみ)。
	*/
	class TextureResidency final
	{
	public:
		explicit TextureResidency(RenderTextureSystem& textures);

		TextureResidency(const TextureResidency&) = delete;
		TextureResidency& operator=(const TextureResidency&) = delete;

		/**
		* 常駐化して bindless SRV を返す(失敗/CPU ピクセル無しは InvalidBindlessIndex)。
		* 常駐済み(同 Guid+世代)なら既存 SRV を返すだけ(アップロードなし)。
		*/
		[[nodiscard]] uint32_t Ensure(const ResTexture& texture);

		/** キューブ版(6-slice + TextureCube ビュー SRV)。 */
		[[nodiscard]] uint32_t EnsureCube(const ResTextureCube& texture);

	private:
		RenderTextureSystem& _textures;
	};
}
