#include <ZnRenderCore/ShaderConstantSlot.h>
#include "VisBuffer/MeshletCullPass.h"
#include "VisBuffer/MeshletScene.h"
#include "VisBuffer/VisBufferPass.h"
#include "VisBuffer/VisBufferSwRasterPass.h"
#include "SwRasterTestCounters.h"
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Strings/String.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

// SW ラスタのスキャンライン版(r.VisBuffer.SwRaster.Scanline。Docs/Design/RenderPipeline.md §2-1-l)の GPU テスト。
// 正射影で 1 画素 = 256 固定小数点がそのまま格子に乗る場面(頂点の量子化の格子 2^-11 = 1/256 画素)を作り、頂点の固定小数点の位置を
// C++ が正確に知っている状態で、矩形版・スキャンライン版・HW の VisBuffer を、C++ の神託(int64 の辺関数 + top-left 規則)と画素ごとに比べる。
// 三角形ごとに頂点を分け、z を三角形ごとに変える(画面の位置は隣の三角形と共有したまま)ので、深度から「その画素を塗った三角形」が分かる。
// 二重塗りは手前の三角形しか残らないので、z の順を逆にした 2 回目でも比べる(どちらかの回で、余分に塗った三角形が手前になる)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kWidth{ 512 };  // 2 冪(正射影の変換を丸めなしにする)
		constexpr uint32_t kHeight{ 256 };
		constexpr float kDepthBase{ 0.25f };
		// 三角形 k の z(ローカル)= k · 2^-11、深度 = 0.25 + z / 16 → k = (深度 − 0.25) · 32768。
		constexpr double kDepthPerTriangle{ 1.0 / 32768.0 };

		struct Fp
		{
			int32_t x{ 0 };
			int32_t y{ 0 };
		};

		struct Tri
		{
			std::array<Fp, 3> v{};
		};

		int64_t Edge(const Fp a, const Fp b, const Fp p)
		{
			return int64_t{ b.x - a.x } * int64_t{ p.y - a.y } - int64_t{ b.y - a.y } * int64_t{ p.x - a.x };
		}

		bool TopLeft(const Fp a, const Fp b)
		{
			return (a.y == b.y && b.x < a.x) || (b.y > a.y);
		}

		Fp PixelPoint(const double x, const double y)
		{
			return Fp{ static_cast<int32_t>(std::lround(x * 256.0)), static_cast<int32_t>(std::lround(y * 256.0)) };
		}

		// 前面(画面の符号付き面積 < 0 = HW の CullMode::Back で残る向き)にそろえて足す。面積 0 は捨てる。
		void AddFront(std::vector<Tri>& out, const Fp a, Fp b, Fp c)
		{
			const int64_t area{ Edge(a, b, c) };
			if (area == 0)
			{
				return;
			}
			if (area > 0)
			{
				std::swap(b, c);
			}
			out.push_back(Tri{ { a, b, c } });
		}

		// 格子(左上 (x0, y0)・cells × cells・セル cellX × cellY 画素)。内側の頂点を jitter 画素まで揺らし、対角の向きは乱数。
		// pixelCenters = true なら頂点を画素中心へ丸める(辺が画素中心を通る・水平 / 垂直の辺)。
		void AddGrid(std::vector<Tri>& out, std::mt19937& rng, const double x0, const double y0, const uint32_t cells, const double cellX,
			const double cellY, const double jitter, const bool pixelCenters)
		{
			std::uniform_real_distribution<double> u{ -1.0, 1.0 };
			std::vector<Fp> points{};
			for (uint32_t j = 0; j <= cells; ++j)
			{
				for (uint32_t i = 0; i <= cells; ++i)
				{
					double x{ x0 + cellX * i };
					double y{ y0 + cellY * j };
					if (i > 0 && i < cells && j > 0 && j < cells)
					{
						x += jitter * u(rng);
						y += jitter * u(rng);
					}
					if (pixelCenters)
					{
						x = std::floor(x) + 0.5;
						y = std::floor(y) + 0.5;
					}
					points.push_back(PixelPoint(x, y));
				}
			}
			const auto at{ [&](const uint32_t i, const uint32_t j) { return points[j * (cells + 1) + i]; } };
			for (uint32_t j = 0; j < cells; ++j)
			{
				for (uint32_t i = 0; i < cells; ++i)
				{
					if ((rng() & 1u) != 0)
					{
						AddFront(out, at(i, j), at(i + 1, j), at(i + 1, j + 1));
						AddFront(out, at(i, j), at(i + 1, j + 1), at(i, j + 1));
					}
					else
					{
						AddFront(out, at(i, j), at(i + 1, j), at(i, j + 1));
						AddFront(out, at(i + 1, j), at(i + 1, j + 1), at(i, j + 1));
					}
				}
			}
		}

		// 扇(中心 + 円周 n 点 = 細い三角形)。pixelCenters = true なら点を画素中心へ丸める。
		void AddFan(std::vector<Tri>& out, const double cx, const double cy, const double radius, const uint32_t n, const double phase,
			const bool pixelCenters)
		{
			const auto snap{ [pixelCenters](const double v) { return pixelCenters ? std::floor(v) + 0.5 : v; } };
			const Fp center{ PixelPoint(snap(cx), snap(cy)) };
			std::vector<Fp> rim{};
			for (uint32_t i = 0; i < n; ++i)
			{
				const double a{ phase + 2.0 * Math::Pi * static_cast<double>(i) / static_cast<double>(n) };
				rim.push_back(PixelPoint(snap(cx + radius * std::cos(a)), snap(cy + radius * std::sin(a))));
			}
			for (uint32_t i = 0; i < n; ++i)
			{
				AddFront(out, center, rim[i], rim[(i + 1) % n]);
			}
		}

		// 球の手前の半球を正射影した円板(極 = 中心の扇、赤道へ向かって細くなる帯)。
		void AddHemisphere(std::vector<Tri>& out, const double cx, const double cy, const double radius, const uint32_t rings, const uint32_t segments)
		{
			std::vector<std::vector<Fp>> ring(rings + 1);
			for (uint32_t r = 1; r <= rings; ++r)
			{
				const double theta{ 0.5 * Math::Pi * static_cast<double>(r) / static_cast<double>(rings) };
				for (uint32_t s = 0; s < segments; ++s)
				{
					const double a{ 2.0 * Math::Pi * static_cast<double>(s) / static_cast<double>(segments) };
					ring[r].push_back(PixelPoint(cx + radius * std::sin(theta) * std::cos(a), cy + radius * std::sin(theta) * std::sin(a)));
				}
			}
			const Fp pole{ PixelPoint(cx, cy) };
			for (uint32_t s = 0; s < segments; ++s)
			{
				AddFront(out, pole, ring[1][s], ring[1][(s + 1) % segments]);
			}
			for (uint32_t r = 1; r < rings; ++r)
			{
				for (uint32_t s = 0; s < segments; ++s)
				{
					const uint32_t t{ (s + 1) % segments };
					AddFront(out, ring[r][s], ring[r + 1][s], ring[r + 1][t]);
					AddFront(out, ring[r][s], ring[r + 1][t], ring[r][t]);
				}
			}
		}

		// 細長い三角形の帯(水平な線の上に乱数の x の点。両端は全線で共通。隣の線の間をジグザグに)。
		void AddSliverBands(std::vector<Tri>& out, std::mt19937& rng, const double x0, const double y0, const double width,
			const uint32_t rows, const double rowHeight, const uint32_t pointsPerRow)
		{
			std::uniform_real_distribution<double> u{ 0.0, 1.0 };
			std::vector<std::vector<Fp>> lines(rows + 1);
			for (uint32_t r = 0; r <= rows; ++r)
			{
				std::vector<double> xs{ x0, x0 + width };
				for (uint32_t k = 0; k < pointsPerRow; ++k)
				{
					xs.push_back(x0 + width * (0.02 + 0.96 * u(rng)));
				}
				std::sort(xs.begin(), xs.end());
				for (const double x : xs)
				{
					lines[r].push_back(PixelPoint(x, y0 + rowHeight * r));
				}
			}
			for (uint32_t r = 0; r < rows; ++r)
			{
				const std::vector<Fp>& top{ lines[r] };
				const std::vector<Fp>& bottom{ lines[r + 1] };
				size_t i{ 0 };
				size_t j{ 0 };
				while (i + 1 < top.size() || j + 1 < bottom.size())
				{
					const bool advanceTop{ j + 1 >= bottom.size() || (i + 1 < top.size() && top[i + 1].x <= bottom[j + 1].x) };
					if (advanceTop)
					{
						AddFront(out, top[i], top[i + 1], bottom[j]);
						++i;
					}
					else
					{
						AddFront(out, top[i], bottom[j + 1], bottom[j]);
						++j;
					}
				}
			}
		}

		/** 1 つのメッシュ(StaticMeshRenderResource 1 つ)にする三角形の集まり。 */
		struct Patch
		{
			const char* name{ "" };
			std::vector<Tri> triangles{};
		};

		/** 場面の全パッチ。full = false は GBV 用の小さい場面。 */
		std::vector<Patch> BuildPatches(const bool full)
		{
			std::mt19937 rng{ 1015u };
			std::vector<Patch> patches{};
			const auto add = [&](const char* name, auto&& fill)
			{
				Patch p{};
				p.name = name;
				fill(p.triangles);
				patches.push_back(std::move(p));
			};
			add("grid-jitter", [&](std::vector<Tri>& t) { AddGrid(t, rng, 8.3, 8.7, 10, 12.3, 11.1, 3.0, false); });
			add("fan", [&](std::vector<Tri>& t) { AddFan(t, 192.3, 64.6, 50.0, 96, 0.011, false); });
			add("big-quad", [&](std::vector<Tri>& t)
				{
					// 矩形の辺が 64 画素を超える三角形(スキャンライン版のエントリでも矩形版で描く)。
					const Fp a{ PixelPoint(270.2, 60.3) }, b{ PixelPoint(390.7, 60.3) }, c{ PixelPoint(390.7, 125.6) }, d{ PixelPoint(270.2, 125.6) };
					AddFront(t, a, b, c);
					AddFront(t, a, c, d);
				});
			if (!full)
			{
				return patches;
			}
			add("grid-pixel-centers", [&](std::vector<Tri>& t) { AddGrid(t, rng, 8.0, 136.0, 16, 7.0, 7.0, 2.0, true); });
			add("slivers", [&](std::vector<Tri>& t) { AddSliverBands(t, rng, 268.37, 8.11, 60.0, 30, 1.3, 2); });
			add("hemisphere", [&](std::vector<Tri>& t) { AddHemisphere(t, 330.4, 190.2, 50.0, 12, 32); });
			add("grid-tiny", [&](std::vector<Tri>& t) { AddGrid(t, rng, 404.0, 8.0, 30, 3.1, 3.1, 0.6, false); });
			add("fan-pixel-centers", [&](std::vector<Tri>& t) { AddFan(t, 450.0, 190.0, 45.0, 40, 0.2, true); });
			add("slivers-dense", [&](std::vector<Tri>& t) { AddSliverBands(t, rng, 140.0, 150.0, 55.0, 40, 2.0, 10); });
			return patches;
		}

		/** C++ の神託: 画素ごとの被覆の数と塗る三角形(通し番号)。 */
		struct Oracle
		{
			std::vector<uint8_t> count{};
			std::vector<uint32_t> owner{};
			uint32_t maxCount{ 0 };
			uint32_t triangles{ 0 };
			uint32_t wideTriangles{ 0 };   // 矩形の x 幅 5 画素以上・辺 64 画素未満(スキャンライン版で描く)
			uint32_t bigTriangles{ 0 };    // 辺 64 画素以上(矩形版へ戻る)
			uint32_t horizontalEdges{ 0 };
			uint32_t pixelsOnEdge{ 0 };    // 塗る辺の辺関数が 0 の画素(top-left 規則が決める画素)
			uint32_t covered{ 0 };
		};

		int32_t FloorDiv256(const int32_t a)
		{
			return a >= 0 ? a / 256 : -((-a + 255) / 256);
		}

		Oracle BuildOracle(const std::vector<Patch>& patches)
		{
			Oracle o{};
			o.count.assign(size_t{ kWidth } * kHeight, 0);
			o.owner.assign(size_t{ kWidth } * kHeight, ~0u);
			uint32_t id{ 0 };
			for (const Patch& patch : patches)
			{
				for (const Tri& t : patch.triangles)
				{
					const Fp* v{ t.v.data() };
					const int32_t minX{ (std::min)({ v[0].x, v[1].x, v[2].x }) };
					const int32_t minY{ (std::min)({ v[0].y, v[1].y, v[2].y }) };
					const int32_t maxX{ (std::max)({ v[0].x, v[1].x, v[2].x }) };
					const int32_t maxY{ (std::max)({ v[0].y, v[1].y, v[2].y }) };
					const int32_t bx0{ (std::max)(FloorDiv256(minX - 128 + 255), 0) };
					const int32_t by0{ (std::max)(FloorDiv256(minY - 128 + 255), 0) };
					const int32_t bx1{ (std::min)(FloorDiv256(maxX - 128), static_cast<int32_t>(kWidth) - 1) };
					const int32_t by1{ (std::min)(FloorDiv256(maxY - 128), static_cast<int32_t>(kHeight) - 1) };
					const bool big{ maxX - minX >= 16384 || maxY - minY >= 16384 };
					o.bigTriangles += big ? 1u : 0u;
					o.wideTriangles += (!big && bx1 - bx0 + 1 >= 5) ? 1u : 0u;
					for (uint32_t e = 0; e < 3; ++e)
					{
						o.horizontalEdges += v[(e + 1) % 3].y == v[(e + 2) % 3].y ? 1u : 0u;
					}
					for (int32_t y = by0; y <= by1; ++y)
					{
						for (int32_t x = bx0; x <= bx1; ++x)
						{
							const Fp p{ x * 256 + 128, y * 256 + 128 };
							const int64_t e0{ Edge(v[1], v[2], p) };
							const int64_t e1{ Edge(v[2], v[0], p) };
							const int64_t e2{ Edge(v[0], v[1], p) };
							if (e0 + (TopLeft(v[1], v[2]) ? 0 : 1) > 0 || e1 + (TopLeft(v[2], v[0]) ? 0 : 1) > 0
								|| e2 + (TopLeft(v[0], v[1]) ? 0 : 1) > 0)
							{
								continue;
							}
							const size_t i{ static_cast<size_t>(y) * kWidth + static_cast<size_t>(x) };
							o.count[i] = static_cast<uint8_t>((std::min)(o.count[i] + 1, 255));
							o.owner[i] = id;
							o.pixelsOnEdge += (e0 == 0 || e1 == 0 || e2 == 0) ? 1u : 0u;
						}
					}
					++id;
				}
			}
			o.triangles = id;
			for (const uint8_t c : o.count)
			{
				o.maxCount = (std::max)(o.maxCount, uint32_t{ c });
				o.covered += c != 0 ? 1u : 0u;
			}
			return o;
		}

		/** 1 つの VisBuffer(payload・深度)を神託と比べた結果。 */
		struct Compare
		{
			uint32_t covered{ 0 };
			uint32_t holes{ 0 };       // 神託は塗るが GPU は塗らない
			uint32_t extra{ 0 };       // 神託は塗らないが GPU は塗る
			uint32_t wrongOwner{ 0 };  // 塗った三角形が違う(= 二重塗りで別の三角形が勝った)
		};

		Compare CompareWithOracle(const Oracle& o, const uint32_t* payload, const float* depth, const bool reversed)
		{
			Compare c{};
			for (size_t i = 0; i < size_t{ kWidth } * kHeight; ++i)
			{
				const bool gpu{ payload[i] != 0 };
				const bool expect{ o.count[i] != 0 };
				c.covered += gpu ? 1u : 0u;
				if (gpu != expect)
				{
					(gpu ? c.extra : c.holes) += 1u;
					continue;
				}
				if (!gpu)
				{
					continue;
				}
				const int64_t zIndex{ std::llround((static_cast<double>(depth[i]) - kDepthBase) / kDepthPerTriangle) };
				const int64_t id{ reversed ? int64_t{ o.triangles } - 1 - zIndex : zIndex };
				c.wrongOwner += id != int64_t{ o.owner[i] } ? 1u : 0u;
			}
			return c;
		}

		class SwRasterScanlineTest : public ::testing::Test
		{
		protected:
			[[nodiscard]] virtual rhi::ValidationLevel GetValidationLevel() const { return rhi::ValidationLevel::DebugLayer; }

			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = GetValidationLevel(),
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				if (!_device->SupportsInt64Atomics())
				{
					GTEST_SKIP() << "この GPU は 64bit アトミック非対応(SW ラスタが無い)。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_psoCache = std::make_unique<PsoCache>(*_device);
				_materialShaders = std::make_unique<MaterialShaderCache>(*_device, *_shaders);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_materialShaders.reset();
				_psoCache.reset();
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] MeshMaterialBinding MakeDefaultBinding() const
			{
				MeshMaterialBinding binding{};
				binding.pipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::Standard);
				binding.resolvePipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::VisBufferResolve);
				binding.paramOffset = 0;
				binding.rtDefaultMaterialLayout = true;
				return binding;
			}

			/** 1 回分の結果: [矩形版 payload | 深度 | スキャンライン版 payload | 深度 | HW payload | 深度]。 */
			struct Images
			{
				std::vector<uint32_t> rectPayload{}, scanPayload{}, hwPayload{};
				std::vector<float> rectDepth{}, scanDepth{}, hwDepth{};
				std::array<uint32_t, 2> rectLoops{}; // 描いたループ {スキャンライン版, 矩形版}(検証用カウンタ)
				std::array<uint32_t, 2> scanLoops{};
			};

			// パッチを三角形ごとに頂点を分けたメッシュにし(z = 通し番号 · 2^-11。reversed なら逆順)、3 つのラスタで描く。
			Images Render(const std::vector<Patch>& patches, const uint32_t triangleCount, const bool reversed)
			{
				std::vector<StaticMeshRenderResource> resources{};
				uint32_t id{ 0 };
				for (const Patch& patch : patches)
				{
					RenderMeshData mesh{};
					for (const Tri& t : patch.triangles)
					{
						const uint32_t zIndex{ reversed ? triangleCount - 1 - id : id };
						for (const Fp& p : t.v)
						{
							StaticMeshVertex vertex{};
							// ローカル = 固定小数点 / 2048(頂点の量子化の格子 2^-11 にちょうど乗る)。
							vertex.position[0] = static_cast<float>(p.x) / 2048.0f;
							vertex.position[1] = static_cast<float>(p.y) / 2048.0f;
							vertex.position[2] = static_cast<float>(zIndex) / 2048.0f;
							vertex.normal[2] = -1.0f;
							mesh.indices.push_back(static_cast<uint32_t>(mesh.vertices.size()));
							mesh.vertices.push_back(vertex);
						}
						++id;
					}
					mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
					Vector3f lo{ 1e30f, 1e30f, 1e30f };
					Vector3f hi{ -1e30f, -1e30f, -1e30f };
					for (const StaticMeshVertex& v : mesh.vertices)
					{
						const Vector3f p{ v.position[0], v.position[1], v.position[2] };
						lo = Vector3f{ (std::min)(lo.GetX(), p.GetX()), (std::min)(lo.GetY(), p.GetY()), (std::min)(lo.GetZ(), p.GetZ()) };
						hi = Vector3f{ (std::max)(hi.GetX(), p.GetX()), (std::max)(hi.GetY(), p.GetY()), (std::max)(hi.GetZ(), p.GetZ()) };
					}
					mesh.boundsMin = lo;
					mesh.boundsMax = hi;
					BuildMeshlets(mesh);
					resources.push_back(StaticMeshRenderResource::Create(*_device, *_uploads, mesh, u8"SwScanlinePatch"));
				}
				_uploads->Flush();

				MeshFeature meshes{ *_device };
				std::vector<MeshHandle> handles{};
				for (StaticMeshRenderResource& resource : resources)
				{
					handles.push_back(meshes.AcquireMesh(resource, { MakeDefaultBinding() }, Matrix44f::Identity));
				}
				MeshletScene scene{ *_device };
				scene.Update(meshes);

				// 正射影: 画素 x = 8 · ローカル x、画素 y = 8 · ローカル y(下向き)、深度 = 0.25 + ローカル z / 16(reverse-Z の値の向きは関係ない =
				// 三角形ごとに z が違うので、HW は深度テスト Greater・SW は 64bit 最大値で、どちらも大きい深度が勝つ)。
				const Matrix44f viewProj{ Matrix44f::FromRows(
					Vector4f{ 1.0f / 32.0f, 0.0f, 0.0f, -1.0f },
					Vector4f{ 0.0f, -1.0f / 16.0f, 0.0f, 1.0f },
					Vector4f{ 0.0f, 0.0f, 1.0f / 16.0f, kDepthBase },
					Vector4f{ 0.0f, 0.0f, 0.0f, 1.0f }) };
				MeshletCullViewParams view{};
				for (float(&plane)[4] : view.frustumPlanes)
				{
					plane[3] = 1.0e9f; // 全受理
				}
				view.coneCullEnabled = false;
				view.orthoLod = true;
				view.lodScale = 8.0f;
				view.lodPixelThreshold = 0.0f; // いちばん細かい段

				MeshletCullPass cull{ *_device, *_shaders, *_psoCache };
				VisBufferPass hwRaster{ *_device, *_shaders, *_psoCache };
				VisBufferSwRasterPass rectRaster{ *_device, *_shaders, *_psoCache };
				VisBufferSwRasterPass scanRaster{ *_device, *_shaders, *_psoCache };
				scanRaster.SetScanline(true);
				RenderGraph graph{ *_device, *_pool };
				SwRasterTestCounters rectCounters{};
				SwRasterTestCounters scanCounters{};
				rectRaster.SetTestCountersForTests(rectCounters.Begin(*_device, graph, u8"SwScanlineRectLoops"));
				scanRaster.SetTestCountersForTests(scanCounters.Begin(*_device, graph, u8"SwScanlineScanLoops"));
				const MeshletCullOutputs outputs{ cull.AddPasses(graph, scene, view) };
				const VisBufferOutput rect{ rectRaster.AddPass(graph, kWidth, kHeight, scene, outputs, viewProj) };
				const VisBufferOutput scan{ scanRaster.AddPass(graph, kWidth, kHeight, scene, outputs, viewProj) };
				rectCounters.AddReadback(graph);
				scanCounters.AddReadback(graph);
				const VisBufferOutput hw{ hwRaster.AddPass(graph, kWidth, kHeight, scene, outputs, viewProj) };

				constexpr uint64_t kImageBytes{ uint64_t{ kWidth } * kHeight * 4 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kImageBytes * 6,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SwScanlineReadback" }) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"SwScanlineReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = kImageBytes * 6, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				const std::array<RGTextureHandle, 6> textures{ rect.visBuffer, rect.depth, scan.visBuffer, scan.depth, hw.visBuffer, hw.depth };
				struct CopyData { std::array<RGTextureSRV, 6> textures{}; };
				graph.AddComputePass<CopyData>(u8"SwScanlineCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						for (size_t i = 0; i < textures.size(); ++i)
						{
							data.textures[i] = builder.Read(graph.CreateSRV(textures[i]), rhi::PipelineAccess::CopySrc);
						}
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, textures](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
					{
						for (size_t i = 0; i < textures.size(); ++i)
						{
							ctx.CopyTextureToBuffer(readback, kImageBytes * i, registry.GetTexture(textures[i]), 0, 0);
						}
					});
				graph.Compile();
				_device->WaitCpu(graph.Execute());

				const auto* bytes{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				Images images{};
				const size_t n{ size_t{ kWidth } * kHeight };
				const auto copyU = [&](std::vector<uint32_t>& dst, const size_t slot)
				{
					dst.resize(n);
					std::memcpy(dst.data(), bytes + kImageBytes * slot, kImageBytes);
				};
				const auto copyF = [&](std::vector<float>& dst, const size_t slot)
				{
					dst.resize(n);
					std::memcpy(dst.data(), bytes + kImageBytes * slot, kImageBytes);
				};
				copyU(images.rectPayload, 0);
				copyF(images.rectDepth, 1);
				copyU(images.scanPayload, 2);
				copyF(images.scanDepth, 3);
				copyU(images.hwPayload, 4);
				copyF(images.hwDepth, 5);
				images.rectLoops = rectCounters.ReadAndDestroy();
				images.scanLoops = scanCounters.ReadAndDestroy();

				for (const MeshHandle handle : handles)
				{
					meshes.ReleaseMesh(handle);
				}
				_device->WaitIdle();
				_device->DestroyBuffer(readback);
				for (StaticMeshRenderResource& resource : resources)
				{
					resource.Destroy(*_device);
				}
				return images;
			}

			// 場面を両方の z の順で描き、神託と比べる。
			void RunScene(const bool full)
			{
				const std::vector<Patch> patches{ BuildPatches(full) };
				const Oracle oracle{ BuildOracle(patches) };
				std::printf("[sw-scanline] 三角形 %u(スキャンライン版 x 幅 5 以上 %u・辺 64 画素以上 %u・水平な辺 %u)神託の被覆 %u 画素・辺上の画素 %u\n",
					oracle.triangles, oracle.wideTriangles, oracle.bigTriangles, oracle.horizontalEdges, oracle.covered, oracle.pixelsOnEdge);
				ASSERT_EQ(oracle.maxCount, 1u) << "前提: 場面のパッチが重ならない(神託で 2 回塗る画素がある)";
				ASSERT_LT(oracle.triangles, 24000u) << "前提: 深度が 1 未満に収まる";
				ASSERT_GT(oracle.wideTriangles, full ? 1000u : 200u) << "前提: スキャンライン版で描く三角形";
				ASSERT_GE(oracle.bigTriangles, 2u) << "前提: 矩形版へ戻る三角形";
				if (full)
				{
					ASSERT_GT(oracle.pixelsOnEdge, 300u) << "前提: 画素中心ちょうどを通る辺";
					ASSERT_GT(oracle.horizontalEdges, 200u) << "前提: 水平な辺";
				}
				for (const bool reversed : { false, true })
				{
					SCOPED_TRACE(reversed ? "z 逆順" : "z 正順");
					const Images images{ Render(patches, oracle.triangles, reversed) };
					const Compare rect{ CompareWithOracle(oracle, images.rectPayload.data(), images.rectDepth.data(), reversed) };
					const Compare scan{ CompareWithOracle(oracle, images.scanPayload.data(), images.scanDepth.data(), reversed) };
					const Compare hw{ CompareWithOracle(oracle, images.hwPayload.data(), images.hwDepth.data(), reversed) };
					uint32_t payloadDiff{ 0 };
					uint32_t depthDiff{ 0 };
					for (size_t i = 0; i < images.rectPayload.size(); ++i)
					{
						payloadDiff += images.rectPayload[i] != images.scanPayload[i] ? 1u : 0u;
						depthDiff += std::memcmp(&images.rectDepth[i], &images.scanDepth[i], 4) != 0 ? 1u : 0u;
					}
					std::printf("[sw-scanline] %s 矩形版 被覆 %u 穴 %u 余分 %u 別の三角形 %u / スキャンライン版 被覆 %u 穴 %u 余分 %u 別の三角形 %u / "
						"HW 被覆 %u 穴 %u 余分 %u 別の三角形 %u / 矩形版との差 payload %u 深度 %u\n",
						reversed ? "逆順" : "正順", rect.covered, rect.holes, rect.extra, rect.wrongOwner, scan.covered, scan.holes, scan.extra,
						scan.wrongOwner, hw.covered, hw.holes, hw.extra, hw.wrongOwner, payloadDiff, depthDiff);
					ASSERT_GT(scan.covered, oracle.covered / 2) << "前提: SW が描いている";
					// スキャンライン版が実際に選ばれた(画はどちらの版でも同じなので、検証用カウンタで描いたループを見る)。
					// x 幅 5 画素以上の三角形はその wave ごとスキャンライン版になる = 少なくともその数。辺 64 画素以上と、幅のある三角形の無い wave は矩形版。
					std::printf("[sw-scanline] 描いたループ: 矩形版のエントリ {スキャンライン %u, 矩形 %u} / スキャンライン版のエントリ {スキャンライン %u, 矩形 %u}\n",
						images.rectLoops[0], images.rectLoops[1], images.scanLoops[0], images.scanLoops[1]);
					EXPECT_EQ(images.rectLoops[0], 0u) << "矩形版のエントリがスキャンラインのループを通った";
					EXPECT_GE(images.scanLoops[0], oracle.wideTriangles) << "x 幅のある三角形がスキャンライン版で描かれていない(wave の選択)";
					EXPECT_GE(images.scanLoops[1], oracle.bigTriangles) << "辺 64 画素以上の三角形が矩形版へ戻っていない";
					EXPECT_EQ(images.scanLoops[0] + images.scanLoops[1], images.rectLoops[1]) << "描いた三角形の数が版で違う";
					EXPECT_EQ(scan.holes, 0u) << "スキャンライン版に穴(神託は塗る画素)";
					EXPECT_EQ(scan.extra, 0u) << "スキャンライン版が神託の塗らない画素を塗った";
					EXPECT_EQ(scan.wrongOwner, 0u) << "スキャンライン版で別の三角形が勝った(二重塗り)";
					EXPECT_EQ(payloadDiff, 0u) << "スキャンライン版と矩形版の payload が違う";
					EXPECT_EQ(depthDiff, 0u) << "スキャンライン版と矩形版の深度がビット一致しない";
					EXPECT_EQ(rect.holes + rect.extra + rect.wrongOwner, 0u) << "矩形版が神託と違う";
					EXPECT_EQ(hw.holes + hw.extra + hw.wrongOwner, 0u) << "HW が神託と違う(継ぎ目・塗り規則)";
				}
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
		};

		class SwRasterScanlineGbvTest : public SwRasterScanlineTest
		{
		protected:
			[[nodiscard]] rhi::ValidationLevel GetValidationLevel() const override { return rhi::ValidationLevel::Full; }
		};
	}

	/**
	* スキャンライン版は閉じたメッシュの各画素をちょうど 1 枚の三角形で塗り(隙間・二重塗りなし)、矩形版と payload・深度がバイト一致し、
	* HW と同じ三角形が塗る(継ぎ目に穴が無い)。場面 = 揺らした格子・扇・画素中心を通る辺の格子・細長い三角形の帯・正射影の半球・
	* 画素より小さい三角形の格子・画素中心の扇・辺 64 画素超の三角形(矩形版へ戻る)。z の順を逆にして 2 回。
	*/
	TEST_F(SwRasterScanlineTest, ClosedMeshesCoverEachPixelOnceAndMatchRectAndHw)
	{
		RunScene(true);
	}

	/** 同じ比較を GPU-based validation 付きで(小さい場面。GBV のエラーが出ないこと)。 */
	TEST_F(SwRasterScanlineGbvTest, ScanlineKernelUnderGpuValidation)
	{
		RunScene(false);
	}
}
