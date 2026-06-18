#pragma once
#include <ZnImage/ImageApi.h>
#include <ZnCore/CoreTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	class ImageView2D;
	inline constexpr uint32_t ddsFileSignature = 0x20534444; ///< "DDS "
	inline constexpr uint32_t ddsHeaderSize = 124;
	inline constexpr uint32_t ddsPixelFormatSize = 32;

	struct DdsHeaderFlags final
	{
		enum Type : uint32_t
		{
			Texture = 0x00001007, ///< DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT 
			Mipmap = 0x00020000, ///< DDSD_MIPMAPCOUNT
			Volume = 0x00800000, ///< DDSD_DEPTH
			Pitch = 0x00000008, ///< DDSD_PITCH
			LinearSize = 0x00080000, ///< DDSD_LINEARSIZE
			Height = 0x00000002, ///< DDSD_HEIGHT
			Width = 0x00000004, ///< DDSD_WIDTH
		};
	};

	struct DdsSurfaceFlags final
	{
		enum Type : uint32_t
		{
			Texture = 0x00001000, ///< DDSCAPS_TEXTURE
			Mipmap = 0x00400008,  ///< DDSCAPS_COMPLEX | DDSCAPS_MIPMAP
			Cubemap = 0x00000008, ///< DDSCAPS_COMPLEX
		};
	};

	struct DdsCubemapFlags final
	{
		enum Type : uint32_t
		{
			CubeMap = 0x00000200, // DDSCAPS2_CUBEMAP
			Volume = 0x00200000, // DDSCAPS2_VOLUME
			PositiveX = 0x00000600, // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_POSITIVEX
			NegativeX = 0x00000a00, // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_NEGATIVEX
			PositiveY = 0x00001200, // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_POSITIVEY
			NegativeY = 0x00002200, // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_NEGATIVEY
			PositiveZ = 0x00004200, // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_POSITIVEZ
			NegativeZ = 0x00008200, // DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_NEGATIVEZ

			AllFaces = PositiveX | NegativeX | PositiveY | NegativeY | PositiveZ | NegativeZ,
		};
	};

	struct DdsPixelFormatFlags final
	{
		enum Type
		{
			FourCC = 0x00000004, // DDPF_FOURCC
			Rgb = 0x00000040, // DDPF_RGB
			Rgba = 0x00000041, // DDPF_RGB | DDPF_ALPHAPIXELS
			Luminance = 0x00020000, // DDPF_LUMINANCE
			LuminanceAlpha = 0x00020001, // DDPF_LUMINANCE | DDPF_ALPHAPIXELS
			Alpha = 0x00000002, // DDPF_ALPHA
			Pal8 = 0x00000020, // DDPF_PALETTEINDEXED8   
		};
	};

	inline constexpr uint32_t DdsMakeFourCc(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
	{
		return  ((a) | ((b) << 8U) | ((c) << 16U) | ((d) << 24U));
	}

#pragma pack(push,1)
    struct DdsPixelFormat
    {
        uint32_t size;
        uint32_t flags;
        uint32_t fourCC;
        uint32_t rgbBitCount;
        uint32_t redBitMask;
        uint32_t greenBitMask;
        uint32_t blueBitMask;
        uint32_t alphaBitMask;
    };
#pragma pack(pop)
	static_assert(sizeof(DdsPixelFormat) == ddsPixelFormatSize, "DDS pixel format size mismatch");

#pragma pack(push,1)
    struct DdsHeader
    {
		uint32_t size{};
        uint32_t flags{};
        uint32_t height{};
        uint32_t width{};
        uint32_t pitchOrLinearSize{};
        uint32_t depth{};
        uint32_t mipMapCount{};
        uint32_t reserved1[11];
		DdsPixelFormat ddspf{};
        uint32_t capsSurfaceFlags{};
        uint32_t caps2CubemapFlags{};
        uint32_t caps3{};
        uint32_t caps4{};
        uint32_t reserved2{};
    };
#pragma pack(pop)
	static_assert(sizeof(DdsHeader) == ddsHeaderSize, "DDS Header size mismatch");


	enum class DdsDxgiFormat : uint32_t
	{
		DXGI_FORMAT_UNKNOWN = 0,
		DXGI_FORMAT_R32G32B32A32_TYPELESS = 1,
		DXGI_FORMAT_R32G32B32A32_FLOAT = 2,
		DXGI_FORMAT_R32G32B32A32_UINT = 3,
		DXGI_FORMAT_R32G32B32A32_SINT = 4,
		DXGI_FORMAT_R32G32B32_TYPELESS = 5,
		DXGI_FORMAT_R32G32B32_FLOAT = 6,
		DXGI_FORMAT_R32G32B32_UINT = 7,
		DXGI_FORMAT_R32G32B32_SINT = 8,
		DXGI_FORMAT_R16G16B16A16_TYPELESS = 9,
		DXGI_FORMAT_R16G16B16A16_FLOAT = 10,
		DXGI_FORMAT_R16G16B16A16_UNORM = 11,
		DXGI_FORMAT_R16G16B16A16_UINT = 12,
		DXGI_FORMAT_R16G16B16A16_SNORM = 13,
		DXGI_FORMAT_R16G16B16A16_SINT = 14,
		DXGI_FORMAT_R32G32_TYPELESS = 15,
		DXGI_FORMAT_R32G32_FLOAT = 16,
		DXGI_FORMAT_R32G32_UINT = 17,
		DXGI_FORMAT_R32G32_SINT = 18,
		DXGI_FORMAT_R32G8X24_TYPELESS = 19,
		DXGI_FORMAT_D32_FLOAT_S8X24_UINT = 20,
		DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS = 21,
		DXGI_FORMAT_X32_TYPELESS_G8X24_UINT = 22,
		DXGI_FORMAT_R10G10B10A2_TYPELESS = 23,
		DXGI_FORMAT_R10G10B10A2_UNORM = 24,
		DXGI_FORMAT_R10G10B10A2_UINT = 25,
		DXGI_FORMAT_R11G11B10_FLOAT = 26,
		DXGI_FORMAT_R8G8B8A8_TYPELESS = 27,
		DXGI_FORMAT_R8G8B8A8_UNORM = 28,
		DXGI_FORMAT_R8G8B8A8_UNORM_SRGB = 29,
		DXGI_FORMAT_R8G8B8A8_UINT = 30,
		DXGI_FORMAT_R8G8B8A8_SNORM = 31,
		DXGI_FORMAT_R8G8B8A8_SINT = 32,
		DXGI_FORMAT_R16G16_TYPELESS = 33,
		DXGI_FORMAT_R16G16_FLOAT = 34,
		DXGI_FORMAT_R16G16_UNORM = 35,
		DXGI_FORMAT_R16G16_UINT = 36,
		DXGI_FORMAT_R16G16_SNORM = 37,
		DXGI_FORMAT_R16G16_SINT = 38,
		DXGI_FORMAT_R32_TYPELESS = 39,
		DXGI_FORMAT_D32_FLOAT = 40,
		DXGI_FORMAT_R32_FLOAT = 41,
		DXGI_FORMAT_R32_UINT = 42,
		DXGI_FORMAT_R32_SINT = 43,
		DXGI_FORMAT_R24G8_TYPELESS = 44,
		DXGI_FORMAT_D24_UNORM_S8_UINT = 45,
		DXGI_FORMAT_R24_UNORM_X8_TYPELESS = 46,
		DXGI_FORMAT_X24_TYPELESS_G8_UINT = 47,
		DXGI_FORMAT_R8G8_TYPELESS = 48,
		DXGI_FORMAT_R8G8_UNORM = 49,
		DXGI_FORMAT_R8G8_UINT = 50,
		DXGI_FORMAT_R8G8_SNORM = 51,
		DXGI_FORMAT_R8G8_SINT = 52,
		DXGI_FORMAT_R16_TYPELESS = 53,
		DXGI_FORMAT_R16_FLOAT = 54,
		DXGI_FORMAT_D16_UNORM = 55,
		DXGI_FORMAT_R16_UNORM = 56,
		DXGI_FORMAT_R16_UINT = 57,
		DXGI_FORMAT_R16_SNORM = 58,
		DXGI_FORMAT_R16_SINT = 59,
		DXGI_FORMAT_R8_TYPELESS = 60,
		DXGI_FORMAT_R8_UNORM = 61,
		DXGI_FORMAT_R8_UINT = 62,
		DXGI_FORMAT_R8_SNORM = 63,
		DXGI_FORMAT_R8_SINT = 64,
		DXGI_FORMAT_A8_UNORM = 65,
		DXGI_FORMAT_R1_UNORM = 66,
		DXGI_FORMAT_R9G9B9E5_SHAREDEXP = 67,
		DXGI_FORMAT_R8G8_B8G8_UNORM = 68,
		DXGI_FORMAT_G8R8_G8B8_UNORM = 69,
		DXGI_FORMAT_BC1_TYPELESS = 70,
		DXGI_FORMAT_BC1_UNORM = 71,
		DXGI_FORMAT_BC1_UNORM_SRGB = 72,
		DXGI_FORMAT_BC2_TYPELESS = 73,
		DXGI_FORMAT_BC2_UNORM = 74,
		DXGI_FORMAT_BC2_UNORM_SRGB = 75,
		DXGI_FORMAT_BC3_TYPELESS = 76,
		DXGI_FORMAT_BC3_UNORM = 77,
		DXGI_FORMAT_BC3_UNORM_SRGB = 78,
		DXGI_FORMAT_BC4_TYPELESS = 79,
		DXGI_FORMAT_BC4_UNORM = 80,
		DXGI_FORMAT_BC4_SNORM = 81,
		DXGI_FORMAT_BC5_TYPELESS = 82,
		DXGI_FORMAT_BC5_UNORM = 83,
		DXGI_FORMAT_BC5_SNORM = 84,
		DXGI_FORMAT_B5G6R5_UNORM = 85,
		DXGI_FORMAT_B5G5R5A1_UNORM = 86,
		DXGI_FORMAT_B8G8R8A8_UNORM = 87,
		DXGI_FORMAT_B8G8R8X8_UNORM = 88,
		DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM = 89,
		DXGI_FORMAT_B8G8R8A8_TYPELESS = 90,
		DXGI_FORMAT_B8G8R8A8_UNORM_SRGB = 91,
		DXGI_FORMAT_B8G8R8X8_TYPELESS = 92,
		DXGI_FORMAT_B8G8R8X8_UNORM_SRGB = 93,
		DXGI_FORMAT_BC6H_TYPELESS = 94,
		DXGI_FORMAT_BC6H_UF16 = 95,
		DXGI_FORMAT_BC6H_SF16 = 96,
		DXGI_FORMAT_BC7_TYPELESS = 97,
		DXGI_FORMAT_BC7_UNORM = 98,
		DXGI_FORMAT_BC7_UNORM_SRGB = 99,
		DXGI_FORMAT_AYUV = 100,
		DXGI_FORMAT_Y410 = 101,
		DXGI_FORMAT_Y416 = 102,
		DXGI_FORMAT_NV12 = 103,
		DXGI_FORMAT_P010 = 104,
		DXGI_FORMAT_P016 = 105,
		DXGI_FORMAT_420_OPAQUE = 106,
		DXGI_FORMAT_YUY2 = 107,
		DXGI_FORMAT_Y210 = 108,
		DXGI_FORMAT_Y216 = 109,
		DXGI_FORMAT_NV11 = 110,
		DXGI_FORMAT_AI44 = 111,
		DXGI_FORMAT_IA44 = 112,
		DXGI_FORMAT_P8 = 113,
		DXGI_FORMAT_A8P8 = 114,
		DXGI_FORMAT_B4G4R4A4_UNORM = 115,
		DXGI_FORMAT_P208 = 130,
		DXGI_FORMAT_V208 = 131,
		DXGI_FORMAT_V408 = 132,
		DXGI_FORMAT_FORCE_UINT = 0xffffffff
	};

	enum class DdsD3d10ResourceDimension : uint32_t
	{
		Texture1D = 2,
		Texture2D = 3,
		Texture3D = 4
	};

	struct ResourceMiscFlags
	{
		enum Type : uint32_t
		{
			None = 0,
			GenerateMipMaps = 1,
			Shared = 2,
			TextureCube = 4,
			DrawindirectArgs = 16,
			BufferAllowRawViews = 32,
			BufferStructured = 64,
			ResourceClamp = 128,
			SharedKeyedmutex = 256,
			GdiCompatible = 512
		};
	};

	enum class DdsAlphaMode : uint32_t
	{
		Unknown = 0,
		Straight = 1,
		Premultiplied = 2,
		Opaque = 3,
		Custom = 4,
	};

#pragma pack(push,1)
	struct DdsHeaderDxt10
	{
		DdsDxgiFormat dxgiFormat;
		uint32_t resourceDimension;
		uint32_t miscFlag;
		uint32_t arraySize;
		uint32_t alphaMode;
	};
#pragma pack(pop)
	static_assert(sizeof(DdsHeaderDxt10) == 20, "DDS DX10 Extended Header size mismatch");


	class ZNIMAGE_API DdsImage
	{
	public:
		DdsImage() = default;
		~DdsImage();
		DdsImage(const DdsImage&) = delete;
		DdsImage& operator=(const DdsImage&) = delete;
		DdsImage(DdsImage&&) noexcept;
		DdsImage& operator=(DdsImage&&) noexcept;

		[[nodiscard]] std::size_t GetSerializedSize() const noexcept;
		[[nodiscard]] bool WriteTo(Span<std::byte> output) const;

		void FillMip(ImageView2D imageView, uint32_t mipIndex);

		[[nodiscard]] static DdsImage CreateImage2D(
			uint32_t width,
			uint32_t height,
			uint32_t mipmapCount,
			DdsDxgiFormat dxgiFormat);

		[[nodiscard]] uint32_t GetWidth() const noexcept { return _width; }
		[[nodiscard]] uint32_t GetHeight() const noexcept { return _height; }
		[[nodiscard]] uint32_t GetMipmapCount() const noexcept { return _mipmapCount; }
		[[nodiscard]] std::size_t GetDataSize() const noexcept { return _data.size(); }

	private:
		struct DdsMipmapView
		{
			std::size_t dataOffset{};
			std::size_t dataSizeInBytes{};
		};

		std::vector<DdsMipmapView> _mips{};
		std::vector<std::byte> _data{};
		uint32_t _width{};
		uint32_t _height{};
		uint32_t _depth{};
		uint32_t _mipmapCount{};
		uint32_t _arraySize{};
		DdsDxgiFormat _dxgiFormat{ DdsDxgiFormat::DXGI_FORMAT_UNKNOWN };
	};
}
