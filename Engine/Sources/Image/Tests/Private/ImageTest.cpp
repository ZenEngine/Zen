#include <ZnCore/Math/Color.h>
#include <ZnImage/Dds.h>
#include <ZnImage/Image2D.h>
#include <ZnImage/ImageUtils.h>

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <array>
#include <cstring>
#include <vector>

namespace
{
	[[nodiscard]] std::vector<std::byte> MakeTopLeftTga24()
	{
		std::vector<std::byte> bytes(18 + 2 * 3);
		bytes[2] = std::byte{ 2 }; // Uncompressed true-color image.
		bytes[12] = std::byte{ 2 };
		bytes[14] = std::byte{ 1 };
		bytes[16] = std::byte{ 24 };
		bytes[17] = std::byte{ 0x20 }; // Top-left origin.

		// TGA stores 24-bit true-color pixels as BGR.
		bytes[18] = std::byte{ 0 };
		bytes[19] = std::byte{ 0 };
		bytes[20] = std::byte{ 255 };
		bytes[21] = std::byte{ 0 };
		bytes[22] = std::byte{ 255 };
		bytes[23] = std::byte{ 0 };
		return bytes;
	}
}

TEST(Image2DTest, RepresentsExactlyOne2DImage)
{
	zen::Image2D image{ 4, 2, zen::RawImageFormat::Rgba8 };

	EXPECT_EQ(image.GetWidth(), 4);
	EXPECT_EQ(image.GetHeight(), 2);
	EXPECT_EQ(image.GetData().size(), 32u);
	EXPECT_EQ(image.AsRgba8().size(), 8u);

	zen::Span<zen::Color> pixels{ image.AsRgba8() };
	pixels[0] = zen::Color(255, 0, 0, 255);
	pixels[7] = zen::Color(0, 0, 255, 255);

	const zen::ImageView2D view{ image.GetView() };
	EXPECT_EQ(view.GetWidth(), 4);
	EXPECT_EQ(view.GetHeight(), 2);
	EXPECT_EQ(view.GetSize(), 32u);
	EXPECT_EQ(view.GetData(), image.GetData().data());
	EXPECT_EQ(view.GetRgba8Pixel(0, 0), zen::Color(255, 0, 0, 255));
	EXPECT_EQ(view.GetRgba8Pixel(3, 1), zen::Color(0, 0, 255, 255));
}

TEST(ImageUtilsTest, CalculatesMipCountIncludingBaseLevel)
{
	EXPECT_EQ(zen::ImageUtils::CalcNumMipmaps(0, 0, 0, false), 0u);
	EXPECT_EQ(zen::ImageUtils::CalcNumMipmaps(1, 1, 1, false), 1u);
	EXPECT_EQ(zen::ImageUtils::CalcNumMipmaps(2, 1, 1, false), 2u);
	EXPECT_EQ(zen::ImageUtils::CalcNumMipmaps(4, 4, 1, false), 3u);
	EXPECT_EQ(zen::ImageUtils::CalcNumMipmaps(7, 3, 1, false), 3u);
	EXPECT_EQ(zen::ImageUtils::CalcNumMipmaps(4, 4, 8, true), 4u);
}

TEST(ImageUtilsTest, DecodesSmallTgaFromMemoryAsSingleImage2D)
{
	const std::vector<std::byte> bytes{ MakeTopLeftTga24() };
	zen::Image2D image{};

	ASSERT_TRUE(zen::ImageUtils::DecompressImage(bytes, zen::ImageFormat::Tga, image));
	ASSERT_EQ(image.GetImageFormat(), zen::RawImageFormat::Rgba8);
	ASSERT_EQ(image.GetWidth(), 2);
	ASSERT_EQ(image.GetHeight(), 1);

	const zen::Span<const zen::Color> pixels{ image.AsRgba8() };
	ASSERT_EQ(pixels.size(), 2u);
	EXPECT_EQ(pixels[0], zen::Color(255, 0, 0, 255));
	EXPECT_EQ(pixels[1], zen::Color(0, 255, 0, 255));
}

TEST(ImageUtilsTest, RejectsInvalidCompressedDataAndClearsOutput)
{
	zen::Image2D image{ 2, 2, zen::RawImageFormat::Rgba8 };
	const std::array<std::byte, 3> invalid{};

	EXPECT_FALSE(zen::ImageUtils::DecompressImage(invalid, zen::ImageFormat::Tga, image));
	EXPECT_TRUE(image.IsEmpty());
	EXPECT_EQ(image.GetWidth(), 0);
	EXPECT_EQ(image.GetHeight(), 0);
}

namespace
{
	// 2x1 RGBA8 PNG(pixel0 = (255,0,0,255)、pixel1 = (0,255,0,128))。
	[[nodiscard]] std::vector<std::byte> MakeTinyPng()
	{
		constexpr unsigned char kBytes[]{
			0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
			0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0xf4, 0x22, 0x7f,
			0x8a, 0x00, 0x00, 0x00, 0x01, 0x73, 0x52, 0x47, 0x42, 0x00, 0xae, 0xce, 0x1c, 0xe9, 0x00, 0x00,
			0x00, 0x04, 0x67, 0x41, 0x4d, 0x41, 0x00, 0x00, 0xb1, 0x8f, 0x0b, 0xfc, 0x61, 0x05, 0x00, 0x00,
			0x00, 0x09, 0x70, 0x48, 0x59, 0x73, 0x00, 0x00, 0x0e, 0xc3, 0x00, 0x00, 0x0e, 0xc3, 0x01, 0xc7,
			0x6f, 0xa8, 0x64, 0x00, 0x00, 0x00, 0x11, 0x49, 0x44, 0x41, 0x54, 0x18, 0x57, 0x63, 0xf8, 0xcf,
			0xc0, 0xf0, 0x9f, 0xe1, 0x3f, 0x43, 0x03, 0x00, 0x10, 0x79, 0x03, 0x7e, 0x7a, 0x7d, 0x9a, 0x30,
			0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82 };
		std::vector<std::byte> bytes(sizeof(kBytes));
		std::memcpy(bytes.data(), kBytes, sizeof(kBytes));
		return bytes;
	}
}

TEST(ImageUtilsTest, DecodesSmallPngFromMemoryAsSingleImage2D)
{
	const std::vector<std::byte> bytes{ MakeTinyPng() };
	zen::Image2D image{};

	ASSERT_TRUE(zen::ImageUtils::DecompressImage(bytes, zen::ImageFormat::Png, image));
	ASSERT_EQ(image.GetImageFormat(), zen::RawImageFormat::Rgba8);
	ASSERT_EQ(image.GetWidth(), 2);
	ASSERT_EQ(image.GetHeight(), 1);

	const zen::Span<const zen::Color> pixels{ image.AsRgba8() };
	ASSERT_EQ(pixels.size(), 2u);
	EXPECT_EQ(pixels[0], zen::Color(255, 0, 0, 255));
	EXPECT_EQ(pixels[1], zen::Color(0, 255, 0, 128));
}

TEST(ImageUtilsTest, RejectsInvalidPngAndClearsOutput)
{
	zen::Image2D image{ 2, 2, zen::RawImageFormat::Rgba8 };
	const std::array<std::byte, 3> invalid{};

	EXPECT_FALSE(zen::ImageUtils::DecompressImage(invalid, zen::ImageFormat::Png, image));
	EXPECT_TRUE(image.IsEmpty());
	EXPECT_EQ(image.GetWidth(), 0);
	EXPECT_EQ(image.GetHeight(), 0);
}

TEST(DdsImageTest, WritesDxt10HeaderAndMipPayloadFromSeparateImage2DViews)
{
	zen::Image2D mip0{ 4, 4, zen::RawImageFormat::Rgba8 };
	zen::Image2D mip1{ 2, 2, zen::RawImageFormat::Rgba8 };

	std::vector<std::byte> expectedPayload{};
	expectedPayload.reserve(mip0.GetData().size() + mip1.GetData().size());

	zen::Span<std::byte> mip0Data{ mip0.GetMutableData() };
	for (size_t index{}; index < mip0Data.size(); ++index)
	{
		mip0Data[index] = static_cast<std::byte>(index + 1);
		expectedPayload.push_back(mip0Data[index]);
	}

	zen::Span<std::byte> mip1Data{ mip1.GetMutableData() };
	for (size_t index{}; index < mip1Data.size(); ++index)
	{
		mip1Data[index] = static_cast<std::byte>(index + 65);
		expectedPayload.push_back(mip1Data[index]);
	}

	zen::DdsImage dds{
		zen::DdsImage::CreateImage2D(
			4,
			4,
			2,
			zen::DdsDxgiFormat::DXGI_FORMAT_R8G8B8A8_UNORM)
	};
	ASSERT_EQ(dds.GetDataSize(), expectedPayload.size());

	dds.FillMip(mip0.GetView(), 0);
	dds.FillMip(mip1.GetView(), 1);

	constexpr size_t headerSize{
		sizeof(zen::ddsFileSignature)
		+ sizeof(zen::DdsHeader)
		+ sizeof(zen::DdsHeaderDxt10)
	};
	std::vector<std::byte> output(dds.GetSerializedSize());
	ASSERT_TRUE(dds.WriteTo(output));

	ASSERT_EQ(output.size(), headerSize + expectedPayload.size());

	uint32_t signature{};
	std::memcpy(&signature, output.data(), sizeof(signature));
	EXPECT_EQ(signature, zen::ddsFileSignature);

	zen::DdsHeader header{};
	std::memcpy(&header, output.data() + sizeof(signature), sizeof(header));
	EXPECT_EQ(header.size, zen::ddsHeaderSize);
	EXPECT_EQ(header.width, 4u);
	EXPECT_EQ(header.height, 4u);
	EXPECT_EQ(header.mipMapCount, 2u);
	EXPECT_EQ(header.ddspf.fourCC, zen::DdsMakeFourCc('D', 'X', '1', '0'));

	zen::DdsHeaderDxt10 dxt10{};
	std::memcpy(&dxt10, output.data() + sizeof(signature) + sizeof(header), sizeof(dxt10));
	EXPECT_EQ(dxt10.dxgiFormat, zen::DdsDxgiFormat::DXGI_FORMAT_R8G8B8A8_UNORM);
	EXPECT_EQ(dxt10.resourceDimension, static_cast<uint32_t>(zen::DdsD3d10ResourceDimension::Texture2D));

	EXPECT_EQ(
		std::memcmp(output.data() + headerSize, expectedPayload.data(), expectedPayload.size()),
		0);
}
