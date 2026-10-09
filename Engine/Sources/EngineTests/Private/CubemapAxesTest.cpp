// キューブマップの向き(TextureCube の取り込み = 緯度経度 .hdr → cook で 6 面)。
// 面の持ち方は D3D の規約(+X, -X, +Y, -Y, +Z, -Z。GPU はこの並びと面内の向きで方向を引く)、ワールドは右手系・Y が上。
// 1) 方向そのものを色にした緯度経度を cook し、各面の画素が D3D の写像の方向と一致するか(cook の写像の検査)。
// 2) 方向確認用の画像(Engine/Content/Debug/CubemapAxes.hdr。Engine/Tools/CubemapAxes/make_cubemap_axes.py で作る)を
//    cook し、ワールドの方向で引いたとき、その方向の面の色・上の矢印・右の矢印が見えるか(画像が Zen の向きで描かれているか)。
#include <gtest/gtest.h>

#include <ZenTesting/RepositoryPaths.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnImage/HdrImageDecode.h>
#include <ZnImage/Image2D.h>
#include <ZnTextureCook/EquirectToCube.h>
#include <ZnTextureCook/HalfFloat.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

using namespace zen;

namespace
{
	// D3D のキューブの面の表(面 index と面内の uv[0,1] → 方向)。GPU のサンプリングの規約そのもの。
	Vector3f D3dCubeDirection(const uint32_t face, const float u, const float v)
	{
		const float s{ u * 2.0f - 1.0f };
		const float t{ v * 2.0f - 1.0f };
		switch (face)
		{
		case 0:  return Vector3f{ 1.0f, -t, -s }.NormalizedUnsafe();
		case 1:  return Vector3f{ -1.0f, -t, s }.NormalizedUnsafe();
		case 2:  return Vector3f{ s, 1.0f, t }.NormalizedUnsafe();
		case 3:  return Vector3f{ s, -1.0f, -t }.NormalizedUnsafe();
		case 4:  return Vector3f{ s, -t, 1.0f }.NormalizedUnsafe();
		default: return Vector3f{ -s, -t, -1.0f }.NormalizedUnsafe();
		}
	}

	// 方向 → D3D の面と面内の uv(D3dCubeDirection の逆)。
	void D3dCubeFaceUv(const Vector3f& d, uint32_t& face, float& u, float& v)
	{
		const float x{ d.GetX() };
		const float y{ d.GetY() };
		const float z{ d.GetZ() };
		const float ax{ std::fabs(x) };
		const float ay{ std::fabs(y) };
		const float az{ std::fabs(z) };
		float s{ 0.0f };
		float t{ 0.0f };
		if (ax >= ay && ax >= az)
		{
			face = x > 0.0f ? 0u : 1u;
			s = x > 0.0f ? -z / ax : z / ax;
			t = -y / ax;
		}
		else if (ay >= az)
		{
			face = y > 0.0f ? 2u : 3u;
			s = x / ay;
			t = y > 0.0f ? z / ay : -z / ay;
		}
		else
		{
			face = z > 0.0f ? 4u : 5u;
			s = z > 0.0f ? x / az : -x / az;
			t = -y / az;
		}
		u = (s + 1.0f) * 0.5f;
		v = (t + 1.0f) * 0.5f;
	}

	// cook の結果(mip なし)の 1 画素(最近傍)。
	std::array<float, 3> Texel(const CubeBuildResult& cube, const uint32_t face, const float u, const float v)
	{
		const uint32_t n{ cube.faceSize };
		const uint32_t x{ std::min(static_cast<uint32_t>(u * static_cast<float>(n)), n - 1u) };
		const uint32_t y{ std::min(static_cast<uint32_t>(v * static_cast<float>(n)), n - 1u) };
		const size_t offset{ ((static_cast<size_t>(face) * n + y) * n + x) * 4u * sizeof(uint16_t) };
		std::array<uint16_t, 4> half{};
		std::memcpy(half.data(), cube.pixels.data() + offset, sizeof(half));
		return { HalfToFloat(half[0]), HalfToFloat(half[1]), HalfToFloat(half[2]) };
	}

	std::array<float, 3> SampleDirection(const CubeBuildResult& cube, const Vector3f& direction)
	{
		uint32_t face{ 0 };
		float u{ 0.0f };
		float v{ 0.0f };
		D3dCubeFaceUv(direction.NormalizedUnsafe(), face, u, v);
		return Texel(cube, face, u, v);
	}

	void ExpectColor(const std::array<float, 3>& actual, const std::array<float, 3>& expected, const char* what)
	{
		for (uint32_t c{ 0 }; c < 3u; ++c)
		{
			EXPECT_NEAR(actual[c], expected[c], 0.05f) << what << " の成分 " << c;
		}
	}
}

// 方向を色にした緯度経度(写像は cook と同じ: u = atan2(z, x) / 2π + 0.5、v = acos(y) / π)を cook し、
// 各面の画素の色(= 緯度経度で引いた方向)が、D3D の表でその画素が表す方向と一致すること。
TEST(CubemapAxesTest, CookedFacesFollowD3dFaceTable)
{
	constexpr uint32_t width{ 512 };
	constexpr uint32_t height{ 256 };
	std::vector<float> equirect(static_cast<size_t>(width) * height * 4u);
	for (uint32_t y{ 0 }; y < height; ++y)
	{
		for (uint32_t x{ 0 }; x < width; ++x)
		{
			const float phi{ ((static_cast<float>(x) + 0.5f) / width - 0.5f) * Math::TwoPi };
			const float theta{ (static_cast<float>(y) + 0.5f) / height * Math::Pi };
			float* p{ equirect.data() + (static_cast<size_t>(y) * width + x) * 4u };
			p[0] = std::sin(theta) * std::cos(phi) * 0.5f + 0.5f;
			p[1] = std::cos(theta) * 0.5f + 0.5f;
			p[2] = std::sin(theta) * std::sin(phi) * 0.5f + 0.5f;
			p[3] = 1.0f;
		}
	}
	CubeBuildResult cube{};
	ASSERT_TRUE(BuildCubeFromEquirectRgba32f(equirect.data(), width, height, 64u, false, cube));
	ASSERT_EQ(cube.faceSize, 64u);

	for (uint32_t face{ 0 }; face < 6u; ++face)
	{
		for (const float u : { 0.2f, 0.5f, 0.8f })
		{
			for (const float v : { 0.2f, 0.5f, 0.8f })
			{
				const Vector3f d{ D3dCubeDirection(face, u, v) };
				ExpectColor(Texel(cube, face, u, v), { d.GetX() * 0.5f + 0.5f, d.GetY() * 0.5f + 0.5f, d.GetZ() * 0.5f + 0.5f },
					"cook の面の画素");
			}
		}
	}
}

// 方向確認用の画像を cook し、ワールドの各軸の方向を「内側から見た」ときの見え方を確かめる。
// 画像の約束(make_cubemap_axes.py): 右 = 前方 × 上(右手系)、上 = 横の面は +Y・+Y の面は +Z・-Y の面は -Z。
// 右端の中央に右向きの矢印、上端の中央に上向きの矢印(文字の色)。左端・下端の同じ位置は地の色(鏡写し・上下反転なら逆になる)。
TEST(CubemapAxesTest, AxesImageShowsEachFaceInZenOrientation)
{
	const std::filesystem::path root{ test::RepositoryRoot() };
	ASSERT_FALSE(root.empty()) << "リポジトリのルートが見つからない";
	const std::filesystem::path path{ root / "Engine" / "Content" / "Debug" / "CubemapAxes.hdr" };
	std::ifstream file{ path, std::ios::binary };
	ASSERT_TRUE(file.is_open()) << "開けない: " << path.string();
	const std::vector<char> raw{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
	Image2D image{};
	ASSERT_TRUE(DecodeHdrOrExrImage(Span<const std::byte>{ reinterpret_cast<const std::byte*>(raw.data()), raw.size() }, image));
	static_assert(sizeof(LinearColor) == sizeof(float) * 4u);
	CubeBuildResult cube{};
	ASSERT_TRUE(BuildCubeFromEquirectRgba32f(reinterpret_cast<const float*>(image.AsRgba32f().data()),
		static_cast<uint32_t>(image.GetWidth()), static_cast<uint32_t>(image.GetHeight()), 0u, false, cube));

	struct Face final
	{
		const char* name;
		Vector3f forward;
		Vector3f up;
		std::array<float, 3> background; // リニア(make_cubemap_axes.py の FACES の色を 8bit sRGB に通したもの)
		std::array<float, 3> text;
	};
	const std::array<Face, 6> faces{ {
		{ "+X", Vector3f{ 1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }, { 0, 0, 0 } },
		{ "-X", Vector3f{ -1.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 0, 0, 0 } },
		{ "+Y", Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 0.0f, 0.0f, 1.0f }, { 0.0f, 0.05f, 1.0f }, { 1, 1, 1 } },
		{ "-Y", Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 0.0f, 0.0f, -1.0f }, { 0.05f, 1.0f, 0.0f }, { 0, 0, 0 } },
		{ "+Z", Vector3f{ 0.0f, 0.0f, 1.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }, { 1.0f, 0.85f, 0.0f }, { 0, 0, 0 } },
		{ "-Z", Vector3f{ 0.0f, 0.0f, -1.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }, { 0.08f, 0.08f, 0.08f }, { 1, 1, 1 } },
	} };
	for (const Face& face : faces)
	{
		SCOPED_TRACE(face.name);
		const Vector3f right{ Vector3f::Cross(face.forward, face.up) };
		const auto at = [&](const float s, const float t)
		{
			return SampleDirection(cube, face.forward + right * s + face.up * t);
		};
		ExpectColor(at(-0.7f, -0.7f), face.background, "左下の地");
		ExpectColor(at(0.88f, 0.0f), face.text, "右端の矢印");
		ExpectColor(at(-0.88f, 0.0f), face.background, "左端(右の矢印の鏡写しの位置)");
		ExpectColor(at(0.0f, 0.85f), face.text, "上端の矢印");
		ExpectColor(at(0.0f, -0.85f), face.background, "下端(上の矢印の上下反転の位置)");
	}
}
