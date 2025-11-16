#include <ZnTextureCompressorDxt/TextureCompressorBcN.h>
#include <ZnImage/Image.h>
#include <ZnMinimalCore/Math/MathUtility.h>
#include <bc7e_ispc.h>
#include <rgbcx.h>

namespace zen
{


	void TextureCompressorBcN::CompressImage(const Image& inImage, const TextureCookSettings& cookSettings)
	{
		const uint32_t mipCount{ Math::FloorLog2(inImage.GetWidth()) };
		ispc::bc7e_compress_block_init();

		ispc::bc7e_compress_block_params params;
		ispc::bc7e_compress_block_params_init_basic(&params, true);

		//ispc::bc7e_compress_blocks();


		//rgbcx::encode_bc1();
		//inImage.CopyTo();
	}
}