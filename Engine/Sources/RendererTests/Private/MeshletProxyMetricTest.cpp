#include "TestPaths.h"           // FindSandboxCookedDir(exe 相対)
#include "MeshletAuditSources.h" // SourceAssets / LoadCookInput
#include "MeshletProxyAlphaMask.h" // Masked の抜き(§59)
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/HoppeSimplify.h>
#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/AssetTypeNames.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Math/MathUtility.h>
#include <gtest/gtest.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
#include <stb_image_write.h> // 実装は CloudImageAbTest.cpp(STBI_WRITE_NO_STDIO = stbi_write_png_to_func だけ)
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

// メッシュレットの cook の変更を c01 を回さずに評価する「代理の物差し」(Docs/Design/MeshletCookQuality.md §54。合否なし・opt-in)。
// 代表資産ごとに、元の資産から変種で cook し(2 回 cook してバイト一致 = 決定性を確かめる)、資産の周りの数視点から、実行時と同じ式
// (MeshletCullMath.slang の ProjectClusterErrorPx)で T ごとの切り口を選び、CPU で法線バッファを描いて LOD0 との差を数える。
// T を掃引した曲線から「基準の変種の T = 0.8 と同じ画質に要る三角形」を対数線形で補間し、資産ごとと全資産の合計(c01 と同じく T は共通)で出す。
//
// 依頼: Samples/Sandbox/Saved/MeshletProxyRequest.txt(# から行末は注釈)
//   asset <guid 16 進 32 文字> <距離 m | auto> <名前> … 資産(距離 = c01 で見る典型の距離。auto = 境界球の半径の 6 倍)
//   variant <ラベル> <変種の印 | ->                  … 先頭の変種が基準。印は ApplyMeshletBuildVariant と同じ('+' 区切り。- = 印なし = 既定)
//   views <数>                                      … 資産の周りの視点の数(既定 6。方位を等分・仰角 10° で見下ろす)
// 出力: 標準出力の表と Samples/Sandbox/Saved/MeshletProxyResult.json(資産 × 変種 × T の三角形数・diff8・diff32・平均誤差)。
// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.*(Profile の exe が速い)
//
// 描き方の約束(c01 の法線ビュー = viewmode 3 に寄せる): 1920 × 1080・縦の視野 58.7155°(c01 のカメラ)・ワールド法線 × 127.5 + 127.5 の 8 bit・
// 頂点法線の補間(法線マップ・マテリアルの抜きは無い)・両面(法線はカメラ側へ向ける)・背景 = (0, 0, 0)。差 = 画素の 3 成分の差の最大。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kScreenWidth{ 1920 };
		constexpr uint32_t kScreenHeight{ 1080 };
		constexpr double kFovYDegrees{ 58.7155 };
		constexpr double kBaseThreshold{ 0.8 };   // 比較の基準の T(§27 以降の監査の値 = 2026-11-04 までの主ビューの既定。今の既定は 1.0)
		constexpr double kViewElevationDegrees{ 10.0 };
		constexpr double kNearPlane{ 0.01 };
		constexpr double kAutoDistanceRadii{ 6.0 }; // 距離 auto = 境界球の半径 × これ(縦 1080 px の約 1/3 に映る)
		// T の掃引(0.8 を中心に √2 刻み。0.8 を必ず含む)。下は 0.05 まで(法線の重み 0 のように誤差が小さく出る変種が同じ画質に届くよう)。
		constexpr std::array<double, 15> kThresholds{ 0.05, 0.0707, 0.1, 0.141, 0.2, 0.283, 0.4, 0.566, 0.8, 1.131, 1.6, 2.263, 3.2, 4.525, 6.4 };
		constexpr size_t kBaseThresholdIndex{ 8 };

		struct ProxyCamera final
		{
			std::array<double, 3> position{};
			std::array<double, 3> forward{};
			std::array<double, 3> right{};
			std::array<double, 3> up{};
			double focal{ 0.0 }; // 画素の焦点距離 = lodScale
			double supersample{ 1.0 }; // 描画の解像度の倍率(§62 の超標本。focal も同じ倍率を掛けておく。LOD の選択は倍率 1 のカメラで行う)
		};

		[[nodiscard]] double ScreenWidthOf(const ProxyCamera& camera) { return kScreenWidth * camera.supersample; }
		[[nodiscard]] double ScreenHeightOf(const ProxyCamera& camera) { return kScreenHeight * camera.supersample; }

		[[nodiscard]] double Dot(const std::array<double, 3>& a, const std::array<double, 3>& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

		// 実行時の ProjectClusterErrorPx(ZnShaders/Cull/MeshletCullMath.slang)と同じ式(倍精度。丸めの余裕も同じ)。
		[[nodiscard]] double ProjectClusterErrorPx(const ProxyCamera& camera, const float* centerWorld, const double radiusWorld, const double errorWorld)
		{
			if (errorWorld <= 0.0)
			{
				return 0.0;
			}
			const std::array<double, 3> offset{ centerWorld[0] - camera.position[0], centerWorld[1] - camera.position[1], centerWorld[2] - camera.position[2] };
			constexpr double roundingMargin{ 1.0 / 262144.0 };
			const double distanceScale{ std::max({ std::abs(offset[0]), std::abs(offset[1]), std::abs(offset[2]) }) + radiusWorld };
			if (!(distanceScale > 0.0))
			{
				return std::numeric_limits<double>::infinity();
			}
			const double paddedRadius{ radiusWorld + distanceScale * roundingMargin };
			const double worldDepth{ Dot(offset, camera.forward) };
			const double worldMinDepth{ worldDepth - paddedRadius };
			if (worldMinDepth <= 0.0)
			{
				return std::numeric_limits<double>::infinity();
			}
			const std::array<double, 3> center{ offset[0] / distanceScale, offset[1] / distanceScale, offset[2] / distanceScale };
			const double radius{ paddedRadius / distanceScale };
			const double depth{ worldDepth / distanceScale };
			const double minDepth{ worldMinDepth / distanceScale };
			const std::array<double, 3> lateralVector{ center[0] - depth * camera.forward[0], center[1] - depth * camera.forward[1], center[2] - depth * camera.forward[2] };
			const double lateral{ std::sqrt(Dot(lateralVector, lateralVector)) };
			const double depthProduct{ minDepth * (depth + radius) };
			const double tangentLength{ std::sqrt(depthProduct + lateral * lateral) };
			const double secMax{ (depth * tangentLength + lateral * radius) / depthProduct };
			return ((errorWorld / distanceScale) * camera.focal) * (secMax / minDepth) * (1.0 + roundingMargin);
		}

		/** 法線のコーン(軸と半角の cos / sin)。halfAngle ≥ 90° = 全方向(必ず輪郭にかかる)。 */
		struct NormalCone final
		{
			std::array<double, 3> axis{ 0.0, 0.0, 1.0 };
			double halfAngle{ 3.15 };
		};

		/**
		* 輪郭にかからないクラスタの誤差の割り引き(MeshletCookQuality.md §63 の提案 3。代理の中だけの試作。実行時には無い)。
		* selfCone[m] = m を発行したグループのコーン(LOD0 は自分の三角形)、parentCone[m] = m がメンバーのグループのコーン。グループのコーンはメンバーの
		* コーンと発行したクラスタの三角形を包む = 親のコーン ⊇ 子のコーン。視線 v(カメラ → 球の中心)とコーンについて |軸・v| > sin(半角)
		* (= コーンが視線と直交する向きを含まない = 輪郭にかからない)なら、その誤差に factor を掛ける。親のコーンは子を包むので、子が輪郭なら親も輪郭 =
		* 割り引いた後も 親の誤差 ≥ 子の誤差 が保たれる(切り口が穴・重なりにならない)。
		*/
		struct SilhouetteDiscount final
		{
			double factor{ 1.0 };
			std::vector<NormalCone> selfCone{};
			std::vector<NormalCone> parentCone{};
		};

		[[nodiscard]] double SilhouetteFactor(const SilhouetteDiscount* discount, const NormalCone& cone, const ProxyCamera& camera, const float* center)
		{
			if (discount == nullptr || discount->factor >= 1.0 || cone.halfAngle >= 1.5707963)
			{
				return 1.0;
			}
			std::array<double, 3> v{ center[0] - camera.position[0], center[1] - camera.position[1], center[2] - camera.position[2] };
			const double length{ std::sqrt(Dot(v, v)) };
			if (!(length > 0.0))
			{
				return 1.0;
			}
			const double alignment{ std::abs(Dot(cone.axis, v)) / length };
			return alignment > std::sin(cone.halfAngle) ? discount->factor : 1.0;
		}

		// 実行時の DAG の切り口(自分は十分細かい && 親は粗すぎる)。返り値 = 切り口の三角形(グローバル頂点 index × 3)。
		// slots(非 null)= 三角形ごとの材質の枠(多材質クラスタは範囲表から)。discount(非 null)= §63 の輪郭の割り引き。
		[[nodiscard]] std::vector<uint32_t> CutTriangles(const RenderMeshData& mesh, const ProxyCamera& camera, const double threshold,
			std::vector<uint32_t>* const slots = nullptr, const SilhouetteDiscount* discount = nullptr)
		{
			std::vector<uint32_t> out{};
			if (slots != nullptr)
			{
				slots->clear();
			}
			for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
				const double selfFactor{ discount != nullptr ? SilhouetteFactor(discount, discount->selfCone[m], camera, cull.lodCenter) : 1.0 };
				const bool selfOk{ selfFactor * ProjectClusterErrorPx(camera, cull.lodCenter, cull.lodRadius, cull.lodError) <= threshold };
				const bool root{ cull.parentError > 1.0e30f };
				const double parentFactor{ discount != nullptr && !root ? SilhouetteFactor(discount, discount->parentCone[m], camera, cull.parentCenter) : 1.0 };
				const bool parentTooCoarse{ root
					|| parentFactor * ProjectClusterErrorPx(camera, cull.parentCenter, cull.parentRadius, cull.parentError) > threshold };
				if (!selfOk || !parentTooCoarse)
				{
					continue;
				}
				const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
				const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
				std::vector<uint32_t> triangleSlots(triangleCount, MeshletIsMultiMaterial(meshlet) ? 0u : MeshletSingleMaterialSlot(meshlet));
				if (MeshletIsMultiMaterial(meshlet))
				{
					for (uint32_t r = 0; r < MeshletMaterialTableWords(meshlet); ++r)
					{
						const MeshletMaterialRange range{ UnpackMeshletMaterialRange(mesh.meshletTriangles[meshlet.triangleOffset + triangleCount + r]) };
						for (uint32_t t = range.firstTriangle; t < range.firstTriangle + range.triangleCount && t < triangleCount; ++t)
						{
							triangleSlots[t] = range.slot;
						}
					}
				}
				for (uint32_t t = 0; t < triangleCount; ++t)
				{
					const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
					for (uint32_t k = 0; k < 3; ++k)
					{
						out.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
					}
					if (slots != nullptr)
					{
						slots->push_back(triangleSlots[t]);
					}
				}
			}
			return out;
		}

		// LOD0 の三角形ごとの材質の枠(サブメッシュから)。
		[[nodiscard]] std::vector<uint32_t> SourceTriangleSlots(const RenderMeshData& mesh)
		{
			std::vector<uint32_t> slots(mesh.indices.size() / 3, 0);
			for (const StaticMeshSubMesh& subMesh : mesh.subMeshes)
			{
				for (uint32_t i = subMesh.firstIndex / 3; i < (subMesh.firstIndex + subMesh.indexCount) / 3 && i < slots.size(); ++i)
				{
					slots[i] = subMesh.materialSlot;
				}
			}
			return slots;
		}

		// 画面の矩形(資産の境界球が映る範囲)だけを持つ法線バッファ。
		struct NormalImage final
		{
			uint32_t x0{ 0 };
			uint32_t y0{ 0 };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			std::vector<std::array<uint8_t, 3>> normal{};
			std::vector<float> depth{};
			std::vector<uint32_t> tag{}; // 画素を描いた三角形の札(Rasterize の triangleTags。空 = 書かない)
		};

		[[nodiscard]] NormalImage MakeImage(const RenderMeshData& mesh, const ProxyCamera& camera)
		{
			const std::array<double, 3> center{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()), 0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()),
				0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
			const std::array<double, 3> extent{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX(), mesh.boundsMax.GetY() - mesh.boundsMin.GetY(),
				mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
			const double radius{ 0.5 * std::sqrt(Dot(extent, extent)) };
			const std::array<double, 3> offset{ center[0] - camera.position[0], center[1] - camera.position[1], center[2] - camera.position[2] };
			const double z{ Dot(offset, camera.forward) };
			NormalImage image{};
			double minX{ 0.0 }, maxX{ ScreenWidthOf(camera) }, minY{ 0.0 }, maxY{ ScreenHeightOf(camera) };
			if (z - radius > kNearPlane)
			{
				const double sx{ 0.5 * ScreenWidthOf(camera) + camera.focal * Dot(offset, camera.right) / z };
				const double sy{ 0.5 * ScreenHeightOf(camera) - camera.focal * Dot(offset, camera.up) / z };
				const double pixelRadius{ camera.focal * radius / (z - radius) };
				minX = std::max(0.0, sx - pixelRadius);
				maxX = std::min<double>(ScreenWidthOf(camera), sx + pixelRadius);
				minY = std::max(0.0, sy - pixelRadius);
				maxY = std::min<double>(ScreenHeightOf(camera), sy + pixelRadius);
			}
			image.x0 = static_cast<uint32_t>(std::floor(minX));
			image.y0 = static_cast<uint32_t>(std::floor(minY));
			image.width = static_cast<uint32_t>(std::ceil(maxX)) - image.x0;
			image.height = static_cast<uint32_t>(std::ceil(maxY)) - image.y0;
			image.normal.assign(size_t{ image.width } * image.height, std::array<uint8_t, 3>{ 0, 0, 0 });
			image.depth.assign(size_t{ image.width } * image.height, std::numeric_limits<float>::infinity());
			return image;
		}

		// 三角形を深度つきで描く(頂点法線を透視補正で補間して正規化し、カメラ側へ向けて 8 bit に)。
		// slots / slotMasks(どちらも非空のとき)= 三角形の材質の枠と、枠ごとの抜き(null = 不透明)。Masked は UV を透視補正で補間して抜きを引く。
		void Rasterize(const RenderMeshData& mesh, const std::vector<uint32_t>& triangles, const ProxyCamera& camera, NormalImage& image,
			const std::vector<uint32_t>& slots = {}, const std::vector<const ProxyAlphaMask*>& slotMasks = {},
			const std::vector<uint32_t>* triangleTags = nullptr)
		{
			for (size_t t = 0; t + 2 < triangles.size(); t += 3)
			{
				const uint32_t slot{ slots.empty() ? 0u : slots[t / 3] };
				const ProxyAlphaMask* const mask{ slot < slotMasks.size() ? slotMasks[slot] : nullptr };
				std::array<std::array<float, 2>, 3> uv{};
				std::array<float, 3> vertexAlpha{ 1.0f, 1.0f, 1.0f };
				if (mask != nullptr)
				{
					for (uint32_t k = 0; k < 3; ++k)
					{
						const uint32_t v{ triangles[t + k] };
						const float* source{ (mask->uvSet == 1 && v < mesh.vertexAttributes.size()) ? mesh.vertexAttributes[v].uv1 : mesh.vertices[v].uv };
						uv[k] = { source[0], source[1] };
						if (v < mesh.vertexAttributes.size())
						{
							vertexAlpha[k] = static_cast<float>(mesh.vertexAttributes[v].color0[3]) / 255.0f;
						}
					}
				}
				std::array<std::array<double, 3>, 3> view{};
				std::array<std::array<double, 2>, 3> screen{};
				bool behind{ false };
				for (uint32_t k = 0; k < 3; ++k)
				{
					const float* p{ mesh.vertices[triangles[t + k]].position };
					const std::array<double, 3> offset{ p[0] - camera.position[0], p[1] - camera.position[1], p[2] - camera.position[2] };
					view[k] = { Dot(offset, camera.right), Dot(offset, camera.up), Dot(offset, camera.forward) };
					behind = behind || view[k][2] <= kNearPlane;
					screen[k] = { 0.5 * ScreenWidthOf(camera) + camera.focal * view[k][0] / view[k][2], 0.5 * ScreenHeightOf(camera) - camera.focal * view[k][1] / view[k][2] };
				}
				if (behind)
				{
					continue;
				}
				const double area{ (screen[1][0] - screen[0][0]) * (screen[2][1] - screen[0][1]) - (screen[2][0] - screen[0][0]) * (screen[1][1] - screen[0][1]) };
				if (std::abs(area) < 1.0e-12)
				{
					continue;
				}
				const double minX{ std::max<double>(image.x0, std::floor(std::min({ screen[0][0], screen[1][0], screen[2][0] }))) };
				const double maxX{ std::min<double>(image.x0 + image.width - 1, std::ceil(std::max({ screen[0][0], screen[1][0], screen[2][0] }))) };
				const double minY{ std::max<double>(image.y0, std::floor(std::min({ screen[0][1], screen[1][1], screen[2][1] }))) };
				const double maxY{ std::min<double>(image.y0 + image.height - 1, std::ceil(std::max({ screen[0][1], screen[1][1], screen[2][1] }))) };
				if (minX > maxX || minY > maxY)
				{
					continue;
				}
				for (uint32_t y = static_cast<uint32_t>(minY); y <= static_cast<uint32_t>(maxY); ++y)
				{
					for (uint32_t x = static_cast<uint32_t>(minX); x <= static_cast<uint32_t>(maxX); ++x)
					{
						const double px{ x + 0.5 };
						const double py{ y + 0.5 };
						std::array<double, 3> b{};
						for (uint32_t k = 0; k < 3; ++k)
						{
							const std::array<double, 2>& a0{ screen[(k + 1) % 3] };
							const std::array<double, 2>& a1{ screen[(k + 2) % 3] };
							b[k] = ((a1[0] - a0[0]) * (py - a0[1]) - (px - a0[0]) * (a1[1] - a0[1])) / area;
						}
						if (b[0] < 0.0 || b[1] < 0.0 || b[2] < 0.0)
						{
							continue;
						}
						const double inverseDepth{ b[0] / view[0][2] + b[1] / view[1][2] + b[2] / view[2][2] };
						const float depth{ static_cast<float>(1.0 / inverseDepth) };
						const size_t pixel{ size_t{ y - image.y0 } * image.width + (x - image.x0) };
						if (depth >= image.depth[pixel])
						{
							continue;
						}
						if (mask != nullptr)
						{
							double u{ 0.0 }, v{ 0.0 }, alpha{ 0.0 };
							for (uint32_t k = 0; k < 3; ++k)
							{
								const double w{ b[k] / view[k][2] / inverseDepth };
								u += w * uv[k][0];
								v += w * uv[k][1];
								alpha += w * vertexAlpha[k];
							}
							if (!mask->Passes(static_cast<float>(u), static_cast<float>(v), static_cast<float>(alpha)))
							{
								continue;
							}
						}
						std::array<double, 3> normal{ 0.0, 0.0, 0.0 };
						for (uint32_t k = 0; k < 3; ++k)
						{
							const double w{ b[k] / view[k][2] / inverseDepth };
							const float* n{ mesh.vertices[triangles[t + k]].normal };
							normal[0] += w * n[0];
							normal[1] += w * n[1];
							normal[2] += w * n[2];
						}
						const double length{ std::sqrt(Dot(normal, normal)) };
						if (!(length > 0.0))
						{
							continue;
						}
						// 点からカメラへの向き = −(視線の点の方向)。ワールドで -(right·x + up·y + forward·z)。
						std::array<double, 3> toCamera{};
						for (uint32_t a = 0; a < 3; ++a)
						{
							const double vx{ (px - 0.5 * ScreenWidthOf(camera)) / camera.focal };
							const double vy{ (0.5 * ScreenHeightOf(camera) - py) / camera.focal };
							toCamera[a] = -(camera.right[a] * vx + camera.up[a] * vy + camera.forward[a]);
						}
						const double sign{ Dot(normal, toCamera) < 0.0 ? -1.0 : 1.0 };
						image.depth[pixel] = depth;
						if (triangleTags != nullptr && !image.tag.empty())
						{
							image.tag[pixel] = (*triangleTags)[t / 3];
						}
						for (uint32_t a = 0; a < 3; ++a)
						{
							const double encoded{ std::round((sign * normal[a] / length) * 127.5 + 127.5) };
							image.normal[pixel][a] = static_cast<uint8_t>(std::clamp(encoded, 0.0, 255.0));
						}
					}
				}
			}
		}

		struct ImageDiff final
		{
			uint64_t diff8{ 0 };
			uint64_t diff32{ 0 };
			uint64_t sumAbs{ 0 }; // 画素ごとの 3 成分の差の最大の和
		};

		[[nodiscard]] ImageDiff Compare(const NormalImage& a, const NormalImage& b)
		{
			ImageDiff out{};
			for (size_t i = 0; i < a.normal.size(); ++i)
			{
				uint32_t d{ 0 };
				for (uint32_t c = 0; c < 3; ++c)
				{
					d = std::max<uint32_t>(d, static_cast<uint32_t>(std::abs(int32_t{ a.normal[i][c] } - int32_t{ b.normal[i][c] })));
				}
				out.diff8 += d > 8 ? 1u : 0u;
				out.diff32 += d > 32 ? 1u : 0u;
				out.sumAbs += d;
			}
			return out;
		}

		[[nodiscard]] std::vector<ProxyCamera> CamerasAround(const RenderMeshData& mesh, const double distance, const uint32_t viewCount)
		{
			const double lodScale{ 0.5 * kScreenHeight / std::tan(static_cast<double>(Math::DegreesToRadians(static_cast<float>(0.5 * kFovYDegrees)))) };
			const std::array<double, 3> center{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()), 0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()),
				0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
			const double elevation{ static_cast<double>(Math::DegreesToRadians(static_cast<float>(kViewElevationDegrees))) };
			std::vector<ProxyCamera> cameras{};
			for (uint32_t i = 0; i < viewCount; ++i)
			{
				// 方位は 15° ずらして等分(軸に平行な面を真横から見るだけにならないよう)。
				const double azimuth{ static_cast<double>(Math::DegreesToRadians(static_cast<float>(15.0 + 360.0 * i / viewCount))) };
				ProxyCamera camera{};
				camera.forward = { std::cos(elevation) * std::cos(azimuth), -std::sin(elevation), std::cos(elevation) * std::sin(azimuth) };
				for (uint32_t a = 0; a < 3; ++a)
				{
					camera.position[a] = center[a] - distance * camera.forward[a];
				}
				// right = forward × (0, 1, 0)、up = right × forward(右手系。向きの取り方は差の数に効かない)。
				camera.right = { -camera.forward[2], 0.0, camera.forward[0] };
				const double rightLength{ std::sqrt(Dot(camera.right, camera.right)) };
				for (double& c : camera.right)
				{
					c /= rightLength;
				}
				camera.up = { camera.right[1] * camera.forward[2] - camera.right[2] * camera.forward[1],
					camera.right[2] * camera.forward[0] - camera.right[0] * camera.forward[2],
					camera.right[0] * camera.forward[1] - camera.right[1] * camera.forward[0] };
				camera.focal = lodScale;
				cameras.push_back(camera);
			}
			return cameras;
		}

		/** c01 のインスタンス 1 つの視点(資産の空間のカメラ位置。MeshletCookQuality.md §60)。weight = c01 でそのインスタンスが描いた三角形。 */
		struct ProxyPlacement final
		{
			double weight{ 0.0 };
			std::array<double, 3> position{};
		};

		/** position から center を向くカメラ(上 = 資産の +Y)。 */
		[[nodiscard]] ProxyCamera CameraLookingAt(const std::array<double, 3>& center, const std::array<double, 3>& position, const double focal)
		{
			ProxyCamera camera{};
			camera.position = position;
			std::array<double, 3> forward{ center[0] - position[0], center[1] - position[1], center[2] - position[2] };
			const double length{ std::sqrt(Dot(forward, forward)) };
			forward = length > 0.0 ? std::array<double, 3>{ forward[0] / length, forward[1] / length, forward[2] / length } : std::array<double, 3>{ 0.0, 0.0, 1.0 };
			camera.forward = forward;
			camera.right = { -forward[2], 0.0, forward[0] };
			double rightLength{ std::sqrt(Dot(camera.right, camera.right)) };
			if (rightLength < 1.0e-6)
			{
				camera.right = { 1.0, 0.0, 0.0 }; // 真上 / 真下から見る
				rightLength = 1.0;
			}
			for (double& c : camera.right)
			{
				c /= rightLength;
			}
			camera.up = { camera.right[1] * forward[2] - camera.right[2] * forward[1], camera.right[2] * forward[0] - camera.right[0] * forward[2],
				camera.right[0] * forward[1] - camera.right[1] * forward[0] };
			camera.focal = focal;
			return camera;
		}

		/**
		* 配置の分布から viewCount 個の視点を取る: 重みの累積の (i + 0.5) / viewCount の位置にあるインスタンスを選ぶ(重みの大きい順に並べた
		* 決定的な層別抽出。インスタンスが少なければ同じものを何度も選ぶ = 重みに比例)。カメラはその位置から境界の中心を向く(上 = 資産の +Y)。
		*/
		[[nodiscard]] std::vector<ProxyCamera> CamerasFromPlacements(const RenderMeshData& mesh, std::vector<ProxyPlacement> placements, const uint32_t viewCount)
		{
			const double lodScale{ 0.5 * kScreenHeight / std::tan(static_cast<double>(Math::DegreesToRadians(static_cast<float>(0.5 * kFovYDegrees)))) };
			const std::array<double, 3> center{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()), 0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()),
				0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
			std::stable_sort(placements.begin(), placements.end(), [](const ProxyPlacement& a, const ProxyPlacement& b) { return a.weight > b.weight; });
			double total{ 0.0 };
			for (const ProxyPlacement& placement : placements)
			{
				total += std::max(placement.weight, 0.0);
			}
			std::vector<ProxyCamera> cameras{};
			for (uint32_t i = 0; i < viewCount; ++i)
			{
				const double target{ total * (i + 0.5) / viewCount };
				double cumulative{ 0.0 };
				size_t chosen{ placements.size() - 1 };
				for (size_t k = 0; k < placements.size(); ++k)
				{
					cumulative += std::max(placements[k].weight, 0.0);
					if (cumulative >= target)
					{
						chosen = k;
						break;
					}
				}
				cameras.push_back(CameraLookingAt(center, placements[chosen].position, lodScale));
			}
			return cameras;
		}

		[[nodiscard]] double AngleBetween(const std::array<double, 3>& a, const std::array<double, 3>& b)
		{
			return std::acos(std::clamp(Dot(a, b), -1.0, 1.0));
		}

		// 2 つのコーンを包むコーン(近似: 軸 = 単位軸の和、半角 = 各コーンの 軸までの角 + 半角 の最大)。
		[[nodiscard]] NormalCone UnionCone(const NormalCone& a, const NormalCone& b)
		{
			if (a.halfAngle >= 3.14 || b.halfAngle >= 3.14)
			{
				return NormalCone{};
			}
			std::array<double, 3> axis{ a.axis[0] + b.axis[0], a.axis[1] + b.axis[1], a.axis[2] + b.axis[2] };
			const double length{ std::sqrt(Dot(axis, axis)) };
			if (length < 1.0e-6)
			{
				return NormalCone{};
			}
			for (double& c : axis)
			{
				c /= length;
			}
			NormalCone out{};
			out.axis = axis;
			out.halfAngle = std::min(3.15, std::max(AngleBetween(axis, a.axis) + a.halfAngle, AngleBetween(axis, b.axis) + b.halfAngle));
			return out;
		}

		// クラスタ m の三角形の法線のコーン(面積で重みを付けた軸・最大の角)。
		[[nodiscard]] NormalCone ClusterCone(const RenderMeshData& mesh, const uint32_t m)
		{
			const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
			const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
			std::vector<std::array<double, 3>> normals{};
			std::array<double, 3> sum{ 0.0, 0.0, 0.0 };
			for (uint32_t t = 0; t < triangleCount; ++t)
			{
				const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
				std::array<double, 3> p[3]{};
				for (uint32_t k = 0; k < 3; ++k)
				{
					const float* const v{ mesh.vertices[mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]].position };
					p[k] = { v[0], v[1], v[2] };
				}
				const std::array<double, 3> e1{ p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] };
				const std::array<double, 3> e2{ p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
				const std::array<double, 3> c{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
				const double length{ std::sqrt(Dot(c, c)) };
				if (length <= 0.0)
				{
					continue;
				}
				for (uint32_t a = 0; a < 3; ++a)
				{
					sum[a] += c[a];
				}
				normals.push_back({ c[0] / length, c[1] / length, c[2] / length });
			}
			const double length{ std::sqrt(Dot(sum, sum)) };
			if (normals.empty() || length < 1.0e-12)
			{
				return NormalCone{};
			}
			NormalCone cone{};
			cone.axis = { sum[0] / length, sum[1] / length, sum[2] / length };
			cone.halfAngle = 0.0;
			for (const auto& n : normals)
			{
				cone.halfAngle = std::max(cone.halfAngle, AngleBetween(cone.axis, n));
			}
			return cone;
		}

		// 輪郭の割り引きの資料(selfCone / parentCone)。グループは段の低い順に処理する(メンバーの selfCone が先に決まる)。
		[[nodiscard]] SilhouetteDiscount BuildSilhouetteDiscount(const RenderMeshData& mesh, const double factor)
		{
			SilhouetteDiscount out{};
			out.factor = factor;
			const size_t count{ mesh.meshlets.size() };
			out.selfCone.resize(count);
			out.parentCone.resize(count);
			std::vector<uint8_t> generated(count, 0);
			for (const MeshletDagGroup& g : mesh.dagGroups)
			{
				for (const uint32_t m : g.generated)
				{
					generated[m] = 1;
				}
			}
			for (uint32_t m = 0; m < count; ++m)
			{
				if (generated[m] == 0)
				{
					out.selfCone[m] = ClusterCone(mesh, m);
				}
			}
			std::vector<uint32_t> order(mesh.dagGroups.size());
			for (uint32_t g = 0; g < order.size(); ++g)
			{
				order[g] = g;
			}
			std::stable_sort(order.begin(), order.end(), [&](const uint32_t a, const uint32_t b) { return mesh.dagGroups[a].level < mesh.dagGroups[b].level; });
			for (const uint32_t g : order)
			{
				const MeshletDagGroup& group{ mesh.dagGroups[g] };
				bool first{ true };
				NormalCone cone{};
				const auto add = [&](const NormalCone& c)
				{
					cone = first ? c : UnionCone(cone, c);
					first = false;
				};
				for (const uint32_t m : group.members)
				{
					add(out.selfCone[m]);
				}
				for (const uint32_t m : group.generated)
				{
					add(ClusterCone(mesh, m));
				}
				for (const uint32_t m : group.members)
				{
					out.parentCone[m] = cone;
				}
				for (const uint32_t m : group.generated)
				{
					out.selfCone[m] = cone;
				}
			}
			return out;
		}

		template <typename T>
		[[nodiscard]] bool SameBytes(const std::vector<T>& a, const std::vector<T>& b)
		{
			return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
		}

		// cook の出力が同じバイトか(描画と LOD の選択に使う配列 + 頂点)。返り値 = 違った配列の名前(空 = 全部同じ)。
		[[nodiscard]] std::string DifferentCookOutputs(const RenderMeshData& a, const RenderMeshData& b)
		{
			std::string out{};
			const auto check = [&](const bool same, const char* name)
			{
				if (!same)
				{
					out += out.empty() ? name : std::string{ " " } + name;
				}
			};
			check(SameBytes(a.vertices, b.vertices), "vertices");
			check(SameBytes(a.vertexAttributes, b.vertexAttributes), "vertexAttributes");
			check(SameBytes(a.meshlets, b.meshlets), "meshlets");
			check(SameBytes(a.meshletVertices, b.meshletVertices), "meshletVertices");
			check(SameBytes(a.meshletTriangles, b.meshletTriangles), "meshletTriangles");
			check(SameBytes(a.meshletCullInfo, b.meshletCullInfo), "meshletCullInfo");
			// MeshletDagGroup は std::vector を持つ(バイトで比べるとポインタを比べてしまう)ので欄ごとに比べる。
			bool sameGroups{ a.dagGroups.size() == b.dagGroups.size() };
			for (size_t g = 0; sameGroups && g < a.dagGroups.size(); ++g)
			{
				const MeshletDagGroup& ga{ a.dagGroups[g] };
				const MeshletDagGroup& gb{ b.dagGroups[g] };
				sameGroups = ga.level == gb.level && ga.members == gb.members && ga.generated == gb.generated
					&& std::memcmp(&ga.error, &gb.error, sizeof(float)) == 0 && std::memcmp(ga.center, gb.center, sizeof(ga.center)) == 0
					&& std::memcmp(&ga.radius, &gb.radius, sizeof(float)) == 0;
			}
			check(sameGroups, "dagGroups");
			check(SameBytes(a.meshletLods, b.meshletLods), "meshletLods");
			return out;
		}

		// 段ごとの形の集計(MeshletCookQuality.md §58 の頂点の内訳)。
		struct LevelShape final
		{
			uint64_t clusters{ 0 };
			uint64_t triangles{ 0 };
			uint64_t vertexRefs{ 0 };      // Σ クラスタの頂点数(クラスタごとに数える = 描画の頂点の処理量)
			uint64_t uniqueVertices{ 0 };  // その段のクラスタが参照する一意の頂点
			uint64_t uniquePositions{ 0 }; // その段のクラスタが参照する一意の位置(一意の頂点 − これ = 属性の切れ目による割れ)
			uint64_t appendedVertices{ 0 }; // そのうち cook が足した頂点(元の頂点数以上の index)
		};

		// 段 = LOD0(meshletLods[0])が 0、段 L のグループが生んだクラスタが L + 1。
		[[nodiscard]] std::vector<LevelShape> LevelShapesOf(const RenderMeshData& mesh, const size_t sourceVertexCount)
		{
			std::vector<uint32_t> levelOf(mesh.meshlets.size(), 0);
			for (const MeshletDagGroup& group : mesh.dagGroups)
			{
				for (const uint32_t m : group.generated)
				{
					levelOf[m] = group.level + 1;
				}
			}
			const uint32_t levelCount{ mesh.meshlets.empty() ? 0u : *std::max_element(levelOf.begin(), levelOf.end()) + 1 };
			std::vector<LevelShape> out(levelCount);
			for (uint32_t level = 0; level < levelCount; ++level)
			{
				std::vector<uint32_t> vertices{};
				std::vector<std::array<uint32_t, 3>> positions{};
				LevelShape& shape{ out[level] };
				for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
				{
					if (levelOf[m] != level)
					{
						continue;
					}
					const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
					++shape.clusters;
					shape.triangles += (meshlet.counts >> 8) & 0xFFu;
					const uint32_t vertexCount{ meshlet.counts & 0xFFu };
					shape.vertexRefs += vertexCount;
					for (uint32_t v = 0; v < vertexCount; ++v)
					{
						const uint32_t vertex{ mesh.meshletVertices[meshlet.vertexOffset + v] };
						vertices.push_back(vertex);
						std::array<uint32_t, 3> key{};
						std::memcpy(key.data(), mesh.vertices[vertex].position, sizeof(key));
						positions.push_back(key);
					}
				}
				std::sort(vertices.begin(), vertices.end());
				vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());
				std::sort(positions.begin(), positions.end());
				positions.erase(std::unique(positions.begin(), positions.end()), positions.end());
				shape.uniqueVertices = vertices.size();
				shape.uniquePositions = positions.size();
				shape.appendedVertices = static_cast<uint64_t>(std::count_if(vertices.begin(), vertices.end(), [&](const uint32_t v) { return v >= sourceVertexCount; }));
			}
			return out;
		}

		// 1 資産 × 1 変種の測定(T ごと。視点の和と視点ごと)。
		struct Measurement final
		{
			std::vector<std::vector<double>> triangles{}; // [T][視点]
			std::vector<std::vector<double>> diff8{};
			std::vector<std::vector<double>> diff32{};
			std::vector<std::vector<double>> sumAbs{};
			double cookSeconds{ 0.0 };
			double measureSeconds{ 0.0 };
			bool deterministic{ true };
			uint64_t vertexCount{ 0 };
			uint64_t clusterCount{ 0 };
			uint64_t sourceVertexCount{ 0 };
			std::vector<LevelShape> levels{};
		};

		[[nodiscard]] double SumOf(const std::vector<double>& values, const std::vector<uint8_t>& keep)
		{
			double sum{ 0.0 };
			for (size_t i = 0; i < values.size(); ++i)
			{
				sum += keep.empty() || keep[i] != 0 ? values[i] : 0.0;
			}
			return sum;
		}

		// T 昇順の (画質 q, 三角形 n) の列から、画質 target に達する三角形を対数線形で補間する(q は T に対しておおむね増える)。届かなければ NaN。
		[[nodiscard]] double TrianglesAtQuality(const std::vector<double>& q, const std::vector<double>& n, const double target)
		{
			for (size_t i = 0; i + 1 < q.size(); ++i)
			{
				const double a{ q[i] };
				const double b{ q[i + 1] };
				if ((a <= target && target <= b) || (b <= target && target <= a))
				{
					if (a == b || n[i] <= 0.0 || n[i + 1] <= 0.0)
					{
						return n[i];
					}
					const double s{ (target - a) / (b - a) };
					return std::exp(std::log(n[i]) + s * (std::log(n[i + 1]) - std::log(n[i])));
				}
			}
			return std::numeric_limits<double>::quiet_NaN();
		}

		struct ProxyAsset final
		{
			std::string guid{};
			double distance{ 0.0 };
			std::string name{};
			double maskedShare{ 0.0 };   // LOD0 の三角形のうち Masked のマテリアルの割合(式が解析できないものを含む)
			double maskDrawnShare{ 0.0 }; // そのうち抜きを描けた(解析できた)割合
			std::string maskNotes{};
			std::vector<ProxyPlacement> placements{}; // c01 のインスタンス(空 = 周りの viewCount 方向・1 距離)
			std::vector<double> viewDistances{};      // 選んだ視点の境界の中心までの距離(資産の空間)
			std::vector<double> viewScreenRadiusPx{}; // 選んだ視点での境界球の画面上の半径(px)
		};

		// 資産のファイルの GUID(byte 16..32 の 16 進 32 文字)→ Guid。
		[[nodiscard]] std::optional<Guid> GuidFromFileHex(const std::string& hex)
		{
			if (hex.size() != 32)
			{
				return std::nullopt;
			}
			uint8_t bytes[16]{};
			for (uint32_t i = 0; i < 16; ++i)
			{
				const std::string pair{ hex.substr(size_t{ i } * 2, 2) };
				char* end{ nullptr };
				bytes[i] = static_cast<uint8_t>(std::strtoul(pair.c_str(), &end, 16));
				if (end == nullptr || *end != '\0')
				{
					return std::nullopt;
				}
			}
			Guid guid{};
			std::memcpy(&guid, bytes, sizeof(guid));
			return guid;
		}

		// 抜きの素材のテクスチャの長辺の上限(代理の 1 画素あたりの解像度で十分)。
		constexpr uint32_t kMaskMaxSize{ 512 };

		struct ProxyVariant final
		{
			std::string label{};
			std::string tokens{};
		};
	}

	TEST(MeshletProxyMetric, DISABLED_Evaluate)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty()) << "Samples/Sandbox の Cooked が見つからない";
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletProxyRequest.txt" };
		ASSERT_TRUE(request) << "依頼が無い: " << (savedDir / "MeshletProxyRequest.txt").string();
		std::vector<ProxyAsset> assets{};
		std::vector<ProxyVariant> variants{};
		uint32_t viewCount{ 6 };
		std::filesystem::path materialsDir{ cookedDir };
		bool drawMasks{ true };
		std::map<std::string, std::vector<ProxyPlacement>> placementsOf{};
		std::map<std::string, double> silhouetteOf{}; // 変種のラベル → 輪郭の割り引きの係数(§63。1 = 無し)
		std::string line{};
		while (std::getline(request, line))
		{
			line = line.substr(0, line.find('#'));
			std::istringstream fields{ line };
			std::string kind{};
			if (!(fields >> kind))
			{
				continue;
			}
			if (kind == "asset")
			{
				ProxyAsset asset{};
				std::string distance{};
				ASSERT_TRUE(fields >> asset.guid >> distance >> asset.name) << line;
				asset.distance = distance == "auto" ? 0.0 : std::stod(distance);
				assets.push_back(asset);
			}
			else if (kind == "silhouette")
			{
				// silhouette <変種のラベル> <係数> = その変種の切り口で、輪郭にかからないクラスタの誤差に係数を掛ける(代理の中だけの試作)。
				std::string label{};
				double factor{ 1.0 };
				ASSERT_TRUE(fields >> label >> factor) << line;
				ASSERT_GT(factor, 0.0);
				silhouetteOf[label] = factor;
			}
			else if (kind == "variant")
			{
				ProxyVariant variant{};
				ASSERT_TRUE(fields >> variant.label >> variant.tokens) << line;
				variants.push_back(variant);
			}
			else if (kind == "views")
			{
				ASSERT_TRUE(fields >> viewCount) << line;
			}
			else if (kind == "cooked")
			{
				// マテリアル・テクスチャ・メッシュの既定マテリアルを読む cooked(既定 = Samples/Sandbox の Cooked)。行の残り全体をパスとして読む。
				std::string rest{};
				std::getline(fields >> std::ws, rest);
				materialsDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } };
			}
			else if (kind == "masks")
			{
				std::string onOff{};
				ASSERT_TRUE(fields >> onOff) << line;
				drawMasks = onOff != "off";
			}
			else if (kind == "place")
			{
				// place <GUID の 16 進> <重み> <x> <y> <z> = c01 のインスタンス 1 つ(カメラ位置を資産の空間へ戻したもの。§60)。
				std::string hex{};
				ProxyPlacement placement{};
				ASSERT_TRUE(fields >> hex >> placement.weight >> placement.position[0] >> placement.position[1] >> placement.position[2]) << line;
				placementsOf[hex].push_back(placement);
			}
			else
			{
				FAIL() << "知らない行: " << line;
			}
		}
		ASSERT_FALSE(assets.empty());
		ASSERT_FALSE(variants.empty());
		ASSERT_GE(viewCount, 1u);
		for (ProxyAsset& asset : assets)
		{
			if (const auto it{ placementsOf.find(asset.guid) }; it != placementsOf.end())
			{
				asset.placements = it->second;
			}
		}
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::map<std::string, ProxyMaterial> materialCache{};

		// results[資産][変種]
		std::vector<std::vector<Measurement>> results(assets.size(), std::vector<Measurement>(variants.size()));
		const PlatformInstant start{ PlatformInstant::Now() };
		for (size_t a = 0; a < assets.size(); ++a)
		{
			const auto source{ sources.find(assets[a].guid) };
			ASSERT_NE(source, sources.end()) << assets[a].guid;
			RenderMeshData input{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, input)) << assets[a].name;
			// 材質の枠ごとの抜き(§59)。既定マテリアルは cooked のメッシュ product から読む(配置ごとの上書きは見ない)。
			std::vector<const ProxyAlphaMask*> slotMasks{};
			std::vector<uint8_t> slotMasked{};
			{
				const std::optional<Guid> meshGuid{ GuidFromFileHex(assets[a].guid) };
				const std::vector<Guid> materials{ meshGuid ? LoadMeshDefaultMaterials(materialsDir, *meshGuid) : std::vector<Guid>{} };
				if (materials.empty())
				{
					assets[a].maskNotes = "既定マテリアルを読めない(全部不透明として描く)";
				}
				for (const Guid& material : materials)
				{
					const std::string key{ CookedFileStem(material) };
					auto it{ materialCache.find(key) };
					if (it == materialCache.end())
					{
						it = materialCache.emplace(key, LoadProxyMaterial(materialsDir, material, kMaskMaxSize)).first;
					}
					const ProxyMaterial& info{ it->second };
					const bool masked{ info.kind == ProxyMaterialKind::Masked || info.kind == ProxyMaterialKind::MaskedUnanalyzed };
					slotMasked.push_back(masked ? 1 : 0);
					slotMasks.push_back(drawMasks && info.kind == ProxyMaterialKind::Masked && info.mask ? &*info.mask : nullptr);
					if (masked)
					{
						assets[a].maskNotes += (assets[a].maskNotes.empty() ? "" : " / ") + info.note;
					}
				}
			}
			const std::vector<uint32_t> sourceSlots{ SourceTriangleSlots(input) };
			{
				uint64_t masked{ 0 }, drawn{ 0 };
				for (const uint32_t slot : sourceSlots)
				{
					masked += (slot < slotMasked.size() && slotMasked[slot] != 0) ? 1u : 0u;
					drawn += (slot < slotMasks.size() && slotMasks[slot] != nullptr) ? 1u : 0u;
				}
				assets[a].maskedShare = sourceSlots.empty() ? 0.0 : static_cast<double>(masked) / static_cast<double>(sourceSlots.size());
				assets[a].maskDrawnShare = sourceSlots.empty() ? 0.0 : static_cast<double>(drawn) / static_cast<double>(sourceSlots.size());
				if (masked != 0 || !assets[a].maskNotes.empty())
				{
					std::printf("[proxymask] %-24s Masked %.0f%%(抜きを描く %.0f%%)%s\n", assets[a].name.c_str(), assets[a].maskedShare * 100.0,
						assets[a].maskDrawnShare * 100.0, assets[a].maskNotes.c_str());
				}
			}
			std::vector<ProxyCamera> cameras{};
			std::vector<NormalImage> references{};
			for (size_t v = 0; v < variants.size(); ++v)
			{
				MeshletBuildOptions options{};
				ASSERT_TRUE(ApplyMeshletBuildVariant(options, variants[v].tokens == "-" ? std::string_view{} : std::string_view{ variants[v].tokens }))
					<< "変種の印を読めない: " << variants[v].tokens;
				Measurement& m{ results[a][v] };
				const PlatformInstant cookStart{ PlatformInstant::Now() };
				RenderMeshData mesh{ input };
				BuildMeshlets(mesh, options);
				m.cookSeconds = static_cast<double>(PlatformInstant::Now().DurationSince(cookStart).AsNanoSeconds()) * 1.0e-9;
				RenderMeshData again{ input };
				BuildMeshlets(again, options);
				const std::string different{ DifferentCookOutputs(mesh, again) };
				m.deterministic = different.empty();
				EXPECT_TRUE(m.deterministic) << assets[a].name << " / " << variants[v].label << ": 同じ入力の 2 回の cook が同じバイトにならない(" << different << ")";
				ASSERT_FALSE(mesh.meshlets.empty()) << assets[a].name;
				m.vertexCount = mesh.vertices.size();
				m.clusterCount = mesh.meshlets.size();
				m.sourceVertexCount = input.vertices.size();
				m.levels = LevelShapesOf(mesh, input.vertices.size());
				const auto silhouette{ silhouetteOf.find(variants[v].label) };
				const SilhouetteDiscount discount{ silhouette != silhouetteOf.end() ? BuildSilhouetteDiscount(mesh, silhouette->second) : SilhouetteDiscount{} };
				const SilhouetteDiscount* const discountPtr{ silhouette != silhouetteOf.end() ? &discount : nullptr };
				if (discountPtr != nullptr)
				{
					// 診断: 半角 < 90°(輪郭にかからないことがありうる)の selfCone を持つクラスタの三角形の割合を段ごとに。
					std::map<uint32_t, std::array<double, 2>> narrow{};
					std::vector<uint32_t> levelOfCluster(mesh.meshlets.size(), 0);
					for (const MeshletDagGroup& g : mesh.dagGroups)
					{
						for (const uint32_t c : g.generated)
						{
							levelOfCluster[c] = g.level + 1;
						}
					}
					for (uint32_t c = 0; c < mesh.meshlets.size(); ++c)
					{
						const double tris{ static_cast<double>((mesh.meshlets[c].counts >> 8) & 0xFFu) };
						narrow[levelOfCluster[c]][0] += tris;
						narrow[levelOfCluster[c]][1] += discount.selfCone[c].halfAngle < 1.5707963 ? tris : 0.0;
					}
					std::string cells{};
					for (const auto& [level, value] : narrow)
					{
						cells += "L" + std::to_string(level) + ":" + std::to_string(static_cast<int32_t>(100.0 * value[1] / std::max(value[0], 1.0))) + "% ";
					}
					std::printf("[proxysil] %-24s 半角 < 90° のクラスタの三角形の割合: %s\n", assets[a].name.c_str(), cells.c_str());
				}
				const PlatformInstant measureStart{ PlatformInstant::Now() };
				if (cameras.empty())
				{
					// 視点と参照(LOD0 = 元の三角形。どの変種でも同じ)は基準の変種の境界から 1 回だけ作る。
					// 距離 ≤ 0(依頼の auto)= 境界球の半径の kAutoDistanceRadii 倍(c01 の距離が分からない資産を広く見るとき)。
					if (assets[a].distance <= 0.0)
					{
						const double ex{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX() };
						const double ey{ mesh.boundsMax.GetY() - mesh.boundsMin.GetY() };
						const double ez{ mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
						assets[a].distance = kAutoDistanceRadii * 0.5 * std::sqrt(ex * ex + ey * ey + ez * ez);
					}
					cameras = assets[a].placements.empty() ? CamerasAround(mesh, assets[a].distance, viewCount)
						: CamerasFromPlacements(mesh, assets[a].placements, viewCount);
					{
						const double ex{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX() };
						const double ey{ mesh.boundsMax.GetY() - mesh.boundsMin.GetY() };
						const double ez{ mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
						const double radius{ 0.5 * std::sqrt(ex * ex + ey * ey + ez * ez) };
						const std::array<double, 3> center{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()),
							0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()), 0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
						for (const ProxyCamera& camera : cameras)
						{
							const std::array<double, 3> d{ center[0] - camera.position[0], center[1] - camera.position[1], center[2] - camera.position[2] };
							const double distance{ std::sqrt(Dot(d, d)) };
							assets[a].viewDistances.push_back(distance);
							assets[a].viewScreenRadiusPx.push_back(distance > 0.0 ? camera.focal * radius / distance : 0.0);
						}
						if (!assets[a].placements.empty())
						{
							std::vector<double> px{ assets[a].viewScreenRadiusPx };
							std::sort(px.begin(), px.end());
							std::printf("[proxyplace] %-24s c01 のインスタンス %zu・視点 %u・画面の半径 %.0f..%.0f px(中央値 %.0f)\n", assets[a].name.c_str(),
								assets[a].placements.size(), viewCount, px.front(), px.back(), px[px.size() / 2]);
						}
					}
					for (const ProxyCamera& camera : cameras)
					{
						NormalImage reference{ MakeImage(mesh, camera) };
						Rasterize(mesh, input.indices, camera, reference, sourceSlots, slotMasks);
						references.push_back(std::move(reference));
					}
				}
				for (const double threshold : kThresholds)
				{
					std::vector<double> triangles{}, diff8{}, diff32{}, sumAbs{};
					for (size_t c = 0; c < cameras.size(); ++c)
					{
						std::vector<uint32_t> cutSlots{};
						const std::vector<uint32_t> cut{ CutTriangles(mesh, cameras[c], threshold, &cutSlots, discountPtr) };
						NormalImage image{ references[c] };
						std::fill(image.depth.begin(), image.depth.end(), std::numeric_limits<float>::infinity());
						std::fill(image.normal.begin(), image.normal.end(), std::array<uint8_t, 3>{ 0, 0, 0 });
						Rasterize(mesh, cut, cameras[c], image, cutSlots, slotMasks);
						const ImageDiff diff{ Compare(image, references[c]) };
						triangles.push_back(static_cast<double>(cut.size() / 3));
						diff8.push_back(static_cast<double>(diff.diff8));
						diff32.push_back(static_cast<double>(diff.diff32));
						sumAbs.push_back(static_cast<double>(diff.sumAbs));
					}
					m.triangles.push_back(triangles);
					m.diff8.push_back(diff8);
					m.diff32.push_back(diff32);
					m.sumAbs.push_back(sumAbs);
				}
				m.measureSeconds = static_cast<double>(PlatformInstant::Now().DurationSince(measureStart).AsNanoSeconds()) * 1.0e-9;
				std::printf("[proxy] %-14s %-10s cook %.2f s・測定 %.2f s・クラスタ %" PRIu64 "・頂点 %" PRIu64 "・T 0.8 の三角形 %.0f diff8 %.0f diff32 %.0f%s\n",
					assets[a].name.c_str(), variants[v].label.c_str(), m.cookSeconds, m.measureSeconds, m.clusterCount,
					m.vertexCount, SumOf(m.triangles[kBaseThresholdIndex], {}), SumOf(m.diff8[kBaseThresholdIndex], {}),
					SumOf(m.diff32[kBaseThresholdIndex], {}), m.deterministic ? "" : "・決定的でない");
				std::fflush(stdout);
			}
		}

		// 同じ画質(基準の変種の T = 0.8)に要る三角形。keepAsset / keepView = 合計に入れる資産・視点(空 = 全部。揺れの見積もりで 1 つずつ外す)。
		const auto ratioAtEqualQuality = [&](const size_t variant, const uint32_t metric, const std::vector<uint8_t>& keepAsset, const std::vector<uint8_t>& keepView)
		{
			const auto metricOf = [&](const Measurement& m, const size_t t) -> const std::vector<double>&
			{
				return metric == 0 ? m.diff8[t] : (metric == 1 ? m.diff32[t] : m.sumAbs[t]);
			};
			std::vector<double> baseQ(kThresholds.size(), 0.0), baseN(kThresholds.size(), 0.0), q(kThresholds.size(), 0.0), n(kThresholds.size(), 0.0);
			for (size_t a = 0; a < assets.size(); ++a)
			{
				if (!keepAsset.empty() && keepAsset[a] == 0)
				{
					continue;
				}
				for (size_t t = 0; t < kThresholds.size(); ++t)
				{
					baseQ[t] += SumOf(metricOf(results[a][0], t), keepView);
					baseN[t] += SumOf(results[a][0].triangles[t], keepView);
					q[t] += SumOf(metricOf(results[a][variant], t), keepView);
					n[t] += SumOf(results[a][variant].triangles[t], keepView);
				}
			}
			const double target{ baseQ[kBaseThresholdIndex] };
			return TrianglesAtQuality(q, n, target) / baseN[kBaseThresholdIndex];
		};

		const char* const metricNames[]{ "diff8", "diff32", "平均誤差" };
		std::printf("\n[proxy] 同じ画質(基準 %s の T 0.8)に要る三角形 ÷ 基準(全資産の合計・T 共通。括弧 = 資産を 1 つ / 視点を 1 つ外したときの最小..最大)\n",
			variants[0].label.c_str());
		std::printf("%-12s", "変種");
		for (const char* name : metricNames)
		{
			std::printf(" | %-36s", name);
		}
		std::printf("\n");
		for (size_t v = 1; v < variants.size(); ++v)
		{
			std::printf("%-12s", variants[v].label.c_str());
			for (uint32_t metric = 0; metric < 3; ++metric)
			{
				const double all{ ratioAtEqualQuality(v, metric, {}, {}) };
				double lo{ all }, hi{ all };
				for (size_t drop = 0; drop < assets.size() && assets.size() > 1; ++drop)
				{
					std::vector<uint8_t> keep(assets.size(), 1);
					keep[drop] = 0;
					const double r{ ratioAtEqualQuality(v, metric, keep, {}) };
					lo = std::min(lo, r);
					hi = std::max(hi, r);
				}
				double viewLo{ all }, viewHi{ all };
				for (uint32_t drop = 0; drop < viewCount && viewCount > 1; ++drop)
				{
					std::vector<uint8_t> keep(viewCount, 1);
					keep[drop] = 0;
					const double r{ ratioAtEqualQuality(v, metric, {}, keep) };
					viewLo = std::min(viewLo, r);
					viewHi = std::max(viewHi, r);
				}
				std::printf(" | %+6.1f%%(資産 %+.1f..%+.1f / 視点 %+.1f..%+.1f)", (all - 1.0) * 100.0, (lo - 1.0) * 100.0, (hi - 1.0) * 100.0,
					(viewLo - 1.0) * 100.0, (viewHi - 1.0) * 100.0);
			}
			std::printf("\n");
		}
		std::printf("\n[proxy] 同じ T(0.8)での比 ÷ 基準(全資産の合計): 三角形 / diff8 / diff32 / 平均誤差\n");
		for (size_t v = 1; v < variants.size(); ++v)
		{
			double sums[2][4]{};
			for (size_t a = 0; a < assets.size(); ++a)
			{
				for (uint32_t which = 0; which < 2; ++which)
				{
					const Measurement& m{ results[a][which == 0 ? 0 : v] };
					sums[which][0] += SumOf(m.triangles[kBaseThresholdIndex], {});
					sums[which][1] += SumOf(m.diff8[kBaseThresholdIndex], {});
					sums[which][2] += SumOf(m.diff32[kBaseThresholdIndex], {});
					sums[which][3] += SumOf(m.sumAbs[kBaseThresholdIndex], {});
				}
			}
			std::printf("%-12s %+6.1f%% / %+6.1f%% / %+6.1f%% / %+6.1f%%\n", variants[v].label.c_str(), (sums[1][0] / sums[0][0] - 1.0) * 100.0,
				(sums[1][1] / sums[0][1] - 1.0) * 100.0, (sums[1][2] / sums[0][2] - 1.0) * 100.0, (sums[1][3] / sums[0][3] - 1.0) * 100.0);
		}
		std::printf("\n[proxy] 資産ごと(diff8 基準。同じ画質の三角形 ÷ 基準)\n");
		for (size_t a = 0; a < assets.size(); ++a)
		{
			std::printf("%-14s", assets[a].name.c_str());
			for (size_t v = 1; v < variants.size(); ++v)
			{
				std::vector<uint8_t> keep(assets.size(), 0);
				keep[a] = 1;
				std::printf(" %s %+6.1f%%", variants[v].label.c_str(), (ratioAtEqualQuality(v, 0, keep, {}) - 1.0) * 100.0);
			}
			std::printf("\n");
		}
		std::printf("[proxy] 合計 %.1f s\n", static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-9);

		// 生データ(資産 × 変種 × T × 視点)。
		std::ofstream json{ savedDir / "MeshletProxyResult.json" };
		ASSERT_TRUE(json);
		json << "{\"thresholds\":[";
		for (size_t t = 0; t < kThresholds.size(); ++t)
		{
			json << (t ? "," : "") << kThresholds[t];
		}
		json << "],\"views\":" << viewCount << ",\"assets\":[";
		for (size_t a = 0; a < assets.size(); ++a)
		{
			std::string notes{ assets[a].maskNotes };
			std::replace(notes.begin(), notes.end(), '"', '\'');
			json << (a ? "," : "") << "{\"name\":\"" << assets[a].name << "\",\"guid\":\"" << assets[a].guid << "\",\"distance\":" << assets[a].distance
				<< ",\"maskedShare\":" << assets[a].maskedShare << ",\"maskDrawnShare\":" << assets[a].maskDrawnShare << ",\"maskNotes\":\"" << notes << "\"";
			double c01Weight{ 0.0 };
			for (const ProxyPlacement& placement : assets[a].placements)
			{
				c01Weight += placement.weight;
			}
			json << ",\"placements\":" << assets[a].placements.size() << ",\"c01Weight\":" << c01Weight << ",\"viewDistances\":[";
			for (size_t i = 0; i < assets[a].viewDistances.size(); ++i)
			{
				json << (i ? "," : "") << assets[a].viewDistances[i];
			}
			json << "],\"viewScreenRadiusPx\":[";
			for (size_t i = 0; i < assets[a].viewScreenRadiusPx.size(); ++i)
			{
				json << (i ? "," : "") << assets[a].viewScreenRadiusPx[i];
			}
			json << "],\"variants\":[";
			for (size_t v = 0; v < variants.size(); ++v)
			{
				const Measurement& m{ results[a][v] };
				json << (v ? "," : "") << "{\"label\":\"" << variants[v].label << "\",\"tokens\":\"" << variants[v].tokens << "\",\"cookSeconds\":" << m.cookSeconds
					<< ",\"deterministic\":" << (m.deterministic ? "true" : "false") << ",\"clusters\":" << m.clusterCount << ",\"vertices\":" << m.vertexCount;
				const auto writeTable = [&](const char* key, const std::vector<std::vector<double>>& table)
				{
					json << ",\"" << key << "\":[";
					for (size_t t = 0; t < table.size(); ++t)
					{
						json << (t ? "," : "") << "[";
						for (size_t c = 0; c < table[t].size(); ++c)
						{
							json << (c ? "," : "") << table[t][c];
						}
						json << "]";
					}
					json << "]";
				};
				json << ",\"sourceVertices\":" << m.sourceVertexCount << ",\"levels\":[";
				for (size_t l = 0; l < m.levels.size(); ++l)
				{
					const LevelShape& s{ m.levels[l] };
					json << (l ? "," : "") << "{\"clusters\":" << s.clusters << ",\"triangles\":" << s.triangles << ",\"vertexRefs\":" << s.vertexRefs
						<< ",\"uniqueVertices\":" << s.uniqueVertices << ",\"uniquePositions\":" << s.uniquePositions << ",\"appendedVertices\":"
						<< s.appendedVertices << "}";
				}
				json << "]";
				writeTable("triangles", m.triangles);
				writeTable("diff8", m.diff8);
				writeTable("diff32", m.diff32);
				writeTable("sumAbs", m.sumAbs);
				json << "}";
			}
			json << "]}";
		}
		json << "]}\n";
	}

	// Masked のメッシュの一覧(MeshletCookQuality.md §59 の手順 2: Masked の資産だけ既定の cook に戻した c01 の置き場を作る)。
	// 依頼 = Samples/Sandbox/Saved/MeshletMaskedListRequest.txt の `cooked <フォルダ>`。そのフォルダの StaticMesh の product の既定マテリアルに
	// Masked(式が解析できないものを含む)が 1 つでもあるメッシュの GUID(ファイル名)を Samples/Sandbox/Saved/MeshletMaskedMeshes.txt へ書く。
	TEST(MeshletProxyMetric, DISABLED_ListMaskedMeshes)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletMaskedListRequest.txt" };
		ASSERT_TRUE(request) << "依頼が無い";
		std::filesystem::path target{};
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string kind{};
			if (fields >> kind && kind == "cooked")
			{
				std::string rest{};
				std::getline(fields >> std::ws, rest);
				target = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } };
			}
		}
		ASSERT_FALSE(target.empty()) << "cooked <フォルダ> の行が無い";
		std::map<std::string, ProxyMaterial> cache{};
		std::ofstream out{ savedDir / "MeshletMaskedMeshes.txt" };
		ASSERT_TRUE(out);
		uint32_t meshes{ 0 }, masked{ 0 }, unanalyzed{ 0 };
		for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ target })
		{
			if (!entry.is_regular_file() || entry.path().extension() != L".znasset")
			{
				continue;
			}
			const std::u8string path{ entry.path().u8string() };
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			if (!header || header->assetTypeId != AssetTypeIds::kStaticMesh)
			{
				continue;
			}
			++meshes;
			bool anyMasked{ false }, anyUnanalyzed{ false };
			for (const Guid& material : LoadMeshDefaultMaterialsFromFile(entry.path()))
			{
				const std::string key{ CookedFileStem(material) };
				auto it{ cache.find(key) };
				if (it == cache.end())
				{
					it = cache.emplace(key, LoadProxyMaterial(target, material, 16)).first;
				}
				anyMasked = anyMasked || it->second.kind == ProxyMaterialKind::Masked || it->second.kind == ProxyMaterialKind::MaskedUnanalyzed;
				anyUnanalyzed = anyUnanalyzed || it->second.kind == ProxyMaterialKind::MaskedUnanalyzed;
			}
			if (anyMasked)
			{
				++masked;
				unanalyzed += anyUnanalyzed ? 1u : 0u;
				out << std::string{ reinterpret_cast<const char*>(entry.path().stem().u8string().c_str()) } << "\n";
			}
		}
		std::printf("[maskedlist] メッシュ %u・Masked を持つ %u(うち式が解析できない Masked を含む %u)\n", meshes, masked, unanalyzed);
		// 診断: マテリアルの判定の内訳と、読めなかった理由。
		std::map<std::string, uint32_t> kinds{};
		for (const auto& [key, material] : cache)
		{
			const char* const kindName{ material.kind == ProxyMaterialKind::Opaque ? "不透明" : material.kind == ProxyMaterialKind::Masked ? "Masked"
				: material.kind == ProxyMaterialKind::MaskedUnanalyzed ? "Masked(式が解析できない)" : "読めない" };
			++kinds[std::string{ kindName } + (material.note.empty() || material.kind == ProxyMaterialKind::Masked ? "" : ":" + material.note)];
			if (material.kind == ProxyMaterialKind::Masked || material.kind == ProxyMaterialKind::MaskedUnanalyzed)
			{
				std::printf("[maskedlist]   %s %s %s\n", key.c_str(), kindName, material.note.c_str());
			}
		}
		for (const auto& [kind, count] : kinds)
		{
			std::printf("[maskedlist]   マテリアル %s = %u\n", kind.c_str(), count);
		}
	}

	// 葉の解剖(MeshletCookQuality.md §61)。依頼 = Samples/Sandbox/Saved/MeshletLeafRequest.txt:
	//   `cooked <フォルダ>`(マテリアル)/ `asset <GUID の 16 進> auto <名前>` / `place <GUID> <重み> <x> <y> <z>`(c01_placement.py の行。重み = c01 で
	//   そのインスタンスが描いた三角形)/ `variant <印>`(任意。既定 = 既定の cook)/ `threshold <T>`(既定 0.8 = c01 の主ビュー)。
	// 資産ごとに cook(診断つき)し、c01 のインスタンス全部について、切り口(実行時と同じ式)と画面の画素数(LOD0・抜きあり)を出す。
	// 出力 = 標準出力の表と Samples/Sandbox/Saved/MeshletLeafAnatomy.json。
	TEST(MeshletProxyMetric, DISABLED_LeafAnatomy)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletLeafRequest.txt" };
		ASSERT_TRUE(request) << "依頼が無い";
		std::vector<ProxyAsset> assets{};
		std::map<std::string, std::vector<ProxyPlacement>> placementsOf{};
		std::filesystem::path materialsDir{ cookedDir };
		std::string tokens{};
		double threshold{ kBaseThreshold };
		std::string line{};
		while (std::getline(request, line))
		{
			line = line.substr(0, line.find('#'));
			std::istringstream fields{ line };
			std::string kind{};
			if (!(fields >> kind))
			{
				continue;
			}
			if (kind == "asset")
			{
				ProxyAsset asset{};
				std::string distance{};
				ASSERT_TRUE(fields >> asset.guid >> distance >> asset.name) << line;
				assets.push_back(asset);
			}
			else if (kind == "place")
			{
				std::string hex{};
				ProxyPlacement placement{};
				ASSERT_TRUE(fields >> hex >> placement.weight >> placement.position[0] >> placement.position[1] >> placement.position[2]) << line;
				placementsOf[hex].push_back(placement);
			}
			else if (kind == "cooked")
			{
				std::string rest{};
				std::getline(fields >> std::ws, rest);
				materialsDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } };
			}
			else if (kind == "variant")
			{
				ASSERT_TRUE(fields >> tokens) << line;
			}
			else if (kind == "threshold")
			{
				ASSERT_TRUE(fields >> threshold) << line;
			}
			else if (kind != "views" && kind != "masks")
			{
				FAIL() << "知らない行: " << line;
			}
		}
		ASSERT_FALSE(assets.empty());
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::map<std::string, ProxyMaterial> materialCache{};
		const double lodScale{ 0.5 * kScreenHeight / std::tan(static_cast<double>(Math::DegreesToRadians(static_cast<float>(0.5 * kFovYDegrees)))) };
		std::ofstream json{ savedDir / "MeshletLeafAnatomy.json" };
		ASSERT_TRUE(json);
		json << "{\"threshold\":" << threshold << ",\"variant\":\"" << tokens << "\",\"assets\":[";
		std::printf("[leaf] 資産 | c01 三角形 | 代理の切り口の三角形 | 画素 | 三角形/画素 | 根だけのインスタンス(重み付き / 数)| 切り口の根の三角形の割合 | "
			"LOD0 → 根の三角形(段数)| 部品(≤ 12 枚の部品の三角形の割合)\n");
		for (size_t a = 0; a < assets.size(); ++a)
		{
			const auto source{ sources.find(assets[a].guid) };
			ASSERT_NE(source, sources.end()) << assets[a].guid;
			RenderMeshData input{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, input)) << assets[a].name;
			// 抜き(Evaluate と同じ)。
			std::vector<const ProxyAlphaMask*> slotMasks{};
			if (const std::optional<Guid> meshGuid{ GuidFromFileHex(assets[a].guid) })
			{
				for (const Guid& material : LoadMeshDefaultMaterials(materialsDir, *meshGuid))
				{
					const std::string key{ CookedFileStem(material) };
					auto it{ materialCache.find(key) };
					if (it == materialCache.end())
					{
						it = materialCache.emplace(key, LoadProxyMaterial(materialsDir, material, kMaskMaxSize)).first;
					}
					slotMasks.push_back(it->second.kind == ProxyMaterialKind::Masked && it->second.mask ? &*it->second.mask : nullptr);
				}
			}
			const std::vector<uint32_t> sourceSlots{ SourceTriangleSlots(input) };
			MeshletBuildOptions options{};
			ASSERT_TRUE(ApplyMeshletBuildVariant(options, tokens)) << tokens;
			MeshletBuildDiagnostics diagnostics{};
			options.diagnostics = &diagnostics;
			RenderMeshData mesh{ input };
			BuildMeshlets(mesh, options);
			ASSERT_FALSE(mesh.meshlets.empty());

			// クラスタの段(LOD0 = 0、グループ g の発行 = g.level + 1)と根。
			std::vector<uint32_t> levelOf(mesh.meshlets.size(), 0);
			for (const MeshletDagGroup& g : mesh.dagGroups)
			{
				for (const uint32_t m : g.generated)
				{
					levelOf[m] = g.level + 1;
				}
			}
			const auto trianglesOf = [&](const uint32_t m) { return static_cast<uint64_t>((mesh.meshlets[m].counts >> 8) & 0xFFu); };
			uint64_t rootClusters{ 0 }, rootTriangles{ 0 };
			std::map<uint32_t, uint64_t> rootTrianglesByLevel{};
			uint32_t deepestLevel{ 0 };
			for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
			{
				deepestLevel = std::max(deepestLevel, levelOf[m]);
				if (mesh.meshletCullInfo[m].parentError > 1.0e30f)
				{
					++rootClusters;
					rootTriangles += trianglesOf(m);
					rootTrianglesByLevel[levelOf[m]] += trianglesOf(m);
				}
			}
			const uint64_t lod0Triangles{ input.indices.size() / 3 };

			// つながっていない部品(位置で溶接した三角形の連結成分)。
			std::vector<uint32_t> parent(input.indices.size() / 3);
			for (uint32_t t = 0; t < parent.size(); ++t)
			{
				parent[t] = t;
			}
			const auto find = [&](uint32_t x)
			{
				while (parent[x] != x)
				{
					parent[x] = parent[parent[x]];
					x = parent[x];
				}
				return x;
			};
			{
				std::map<std::array<float, 3>, uint32_t> firstTriangleOfPosition{};
				for (uint32_t t = 0; t < parent.size(); ++t)
				{
					for (uint32_t k = 0; k < 3; ++k)
					{
						const float* const p{ input.vertices[input.indices[size_t{ t } * 3 + k]].position };
						const auto [it, inserted]{ firstTriangleOfPosition.emplace(std::array<float, 3>{ p[0], p[1], p[2] }, t) };
						if (!inserted)
						{
							const uint32_t ra{ find(t) }, rb{ find(it->second) };
							if (ra != rb)
							{
								parent[ra] = rb;
							}
						}
					}
				}
			}
			std::map<uint32_t, uint64_t> componentTriangles{};
			for (uint32_t t = 0; t < parent.size(); ++t)
			{
				++componentTriangles[find(t)];
			}
			uint64_t smallComponentTriangles{ 0 };
			std::vector<uint64_t> componentSizes{};
			for (const auto& [root, count] : componentTriangles)
			{
				componentSizes.push_back(count);
				smallComponentTriangles += count <= 12 ? count : 0u;
			}
			std::sort(componentSizes.begin(), componentSizes.end());

			// c01 のインスタンスごとの切り口と画素。
			const std::array<double, 3> center{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()), 0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()),
				0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
			const std::vector<ProxyPlacement>& placements{ placementsOf[assets[a].guid] };
			double c01Triangles{ 0.0 }, cutTriangles{ 0.0 }, pixels{ 0.0 }, rootOnlyWeight{ 0.0 }, rootCutTriangles{ 0.0 };
			uint32_t rootOnlyInstances{ 0 };
			std::map<uint32_t, double> cutTrianglesByLevel{};
			for (const ProxyPlacement& placement : placements)
			{
				const ProxyCamera camera{ CameraLookingAt(center, placement.position, lodScale) };
				uint64_t triangles{ 0 }, rootTris{ 0 };
				bool onlyRoots{ true };
				for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
				{
					const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
					const bool selfOk{ ProjectClusterErrorPx(camera, cull.lodCenter, cull.lodRadius, cull.lodError) <= threshold };
					const bool root{ cull.parentError > 1.0e30f };
					const bool parentTooCoarse{ root || ProjectClusterErrorPx(camera, cull.parentCenter, cull.parentRadius, cull.parentError) > threshold };
					if (!selfOk || !parentTooCoarse)
					{
						continue;
					}
					triangles += trianglesOf(m);
					rootTris += root ? trianglesOf(m) : 0u;
					onlyRoots = onlyRoots && root;
					cutTrianglesByLevel[levelOf[m]] += static_cast<double>(trianglesOf(m));
				}
				NormalImage image{ MakeImage(mesh, camera) };
				Rasterize(mesh, input.indices, camera, image, sourceSlots, slotMasks);
				uint64_t covered{ 0 };
				for (const float depth : image.depth)
				{
					covered += std::isfinite(depth) ? 1u : 0u;
				}
				c01Triangles += placement.weight;
				cutTriangles += static_cast<double>(triangles);
				pixels += static_cast<double>(covered);
				rootCutTriangles += static_cast<double>(rootTris);
				if (onlyRoots && triangles > 0)
				{
					rootOnlyWeight += placement.weight;
					++rootOnlyInstances;
				}
			}
			std::string rootLevels{};
			for (const auto& [level, count] : rootTrianglesByLevel)
			{
				rootLevels += "L" + std::to_string(level) + ":" + std::to_string(count) + " ";
			}
			std::string cutLevels{};
			for (const auto& [level, count] : cutTrianglesByLevel)
			{
				char cell[64]{};
				std::snprintf(cell, sizeof(cell), "L%u:%.0f%% ", level, cutTriangles > 0.0 ? 100.0 * count / cutTriangles : 0.0);
				cutLevels += cell;
			}
			std::printf("[leaf] %-26s | %8.0f | %8.0f | %8.0f | %6.2f | %5.1f%% / %u/%zu | %5.1f%% | %" PRIu64 " → %" PRIu64 "(%u 段・根 %" PRIu64 " クラスタ)"
				" | %zu 部品(中央値 %" PRIu64 " 枚・≤ 12 枚 %.0f%%)\n",
				assets[a].name.c_str(), c01Triangles, cutTriangles, pixels, pixels > 0.0 ? cutTriangles / pixels : 0.0,
				c01Triangles > 0.0 ? 100.0 * rootOnlyWeight / c01Triangles : 0.0, rootOnlyInstances, placements.size(),
				cutTriangles > 0.0 ? 100.0 * rootCutTriangles / cutTriangles : 0.0, lod0Triangles, rootTriangles, deepestLevel, rootClusters,
				componentSizes.size(), componentSizes.empty() ? 0u : componentSizes[componentSizes.size() / 2],
				lod0Triangles > 0 ? 100.0 * static_cast<double>(smallComponentTriangles) / static_cast<double>(lod0Triangles) : 0.0);
			std::printf("[leaf]   根の三角形の段: %s/ 切り口の三角形の段: %s\n", rootLevels.c_str(), cutLevels.c_str());
			// 段ごとのクラスタの誤差(lodError)÷ 境界球の半径(中央値 / 最小)と、c01 のインスタンスの画面の半径の中央値で T が許す誤差 ÷ 半径
			// (= T ÷ 画面の半径 px)。誤差 ÷ 半径がこれを超える段は選ばれない。
			{
				const double ex{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX() };
				const double ey{ mesh.boundsMax.GetY() - mesh.boundsMin.GetY() };
				const double ez{ mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
				const double radius{ 0.5 * std::sqrt(ex * ex + ey * ey + ez * ez) };
				std::vector<double> screenRadius{};
				for (const ProxyPlacement& placement : placements)
				{
					const std::array<double, 3> d{ center[0] - placement.position[0], center[1] - placement.position[1], center[2] - placement.position[2] };
					const double distance{ std::sqrt(Dot(d, d)) };
					screenRadius.push_back(distance > 0.0 ? lodScale * radius / distance : 0.0);
				}
				std::sort(screenRadius.begin(), screenRadius.end());
				const double medianScreenRadius{ screenRadius.empty() ? 0.0 : screenRadius[screenRadius.size() / 2] };
				std::map<uint32_t, std::vector<double>> errorsOfLevel{};
				for (uint32_t m = 0; m < mesh.meshlets.size(); ++m)
				{
					errorsOfLevel[levelOf[m]].push_back(static_cast<double>(mesh.meshletCullInfo[m].lodError) / radius);
				}
				std::string errors{};
				for (auto& [level, values] : errorsOfLevel)
				{
					std::sort(values.begin(), values.end());
					char cell[64]{};
					std::snprintf(cell, sizeof(cell), "L%u:%.4f/%.4f ", level, values[values.size() / 2], values.front());
					errors += cell;
				}
				std::printf("[leaf]   画面の半径の中央値 %.1f px → T が許す誤差 ÷ 半径 %.4f。段の誤差 ÷ 半径(中央値/最小): %s\n", medianScreenRadius,
					medianScreenRadius > 0.0 ? threshold / medianScreenRadius : 0.0, errors.c_str());
			}
			// 段ごとの簡約(診断)。目標 = 入力の半分。持ち越し = 簡約が進まない / 小さすぎる / 退化 / グループにできない。
			for (size_t level = 1; level < diagnostics.levels.size(); ++level)
			{
				const MeshletBuildLevelDiagnostics& d{ diagnostics.levels[level] };
				if (d.inputClusters == 0)
				{
					continue;
				}
				std::printf("[leaf]   段 %zu: 入力クラスタ %" PRIu64 "・グループ %" PRIu64 "(親を作れた %" PRIu64 "・進まず %" PRIu64 "・小さすぎ %" PRIu64 "・退化 %" PRIu64
					")・単独で根 %" PRIu64 "・三角形 %" PRIu64 " → 目標 %" PRIu64 " → 簡約 %" PRIu64 " → 部品の削除 %" PRIu64 " → 最終 %" PRIu64
					"・持ち越した三角形 %" PRIu64 "・部品を消したグループ %" PRIu64 "・sloppy %" PRIu64 "\n",
					level, d.inputClusters, d.groups, d.groupsProgressed, d.groupsCarriedNoProgress, d.groupsCarriedTooSmall, d.groupsCarriedEmptyEmit,
					d.clustersUngroupable, d.inputTriangles, d.targetTriangles, d.simplifiedTriangles, d.prunedTriangles, d.finalTriangles,
					d.carriedTriangles, d.groupsPruned, d.groupsSloppyAdopted);
			}
			std::fflush(stdout);
			json << (a ? "," : "") << "{\"name\":\"" << assets[a].name << "\",\"guid\":\"" << assets[a].guid << "\",\"instances\":" << placements.size()
				<< ",\"c01Triangles\":" << c01Triangles << ",\"cutTriangles\":" << cutTriangles << ",\"pixels\":" << pixels << ",\"rootOnlyWeight\":" << rootOnlyWeight
				<< ",\"rootOnlyInstances\":" << rootOnlyInstances << ",\"rootCutTriangles\":" << rootCutTriangles << ",\"lod0Triangles\":" << lod0Triangles
				<< ",\"rootTriangles\":" << rootTriangles << ",\"rootClusters\":" << rootClusters << ",\"levels\":" << deepestLevel
				<< ",\"components\":" << componentSizes.size() << ",\"smallComponentTriangles\":" << smallComponentTriangles << "}";
		}
		json << "]}\n";
	}

	namespace cluster_audit
	{
		// クラスタ m の三角形(グローバル頂点 index × 3)と材質の枠を足す。
		void AppendCluster(const RenderMeshData& mesh, const uint32_t m, std::vector<uint32_t>& out, std::vector<uint32_t>& slots)
		{
			const StaticMeshMeshlet& meshlet{ mesh.meshlets[m] };
			const uint32_t triangleCount{ (meshlet.counts >> 8) & 0xFFu };
			std::vector<uint32_t> triangleSlots(triangleCount, MeshletIsMultiMaterial(meshlet) ? 0u : MeshletSingleMaterialSlot(meshlet));
			if (MeshletIsMultiMaterial(meshlet))
			{
				for (uint32_t r = 0; r < MeshletMaterialTableWords(meshlet); ++r)
				{
					const MeshletMaterialRange range{ UnpackMeshletMaterialRange(mesh.meshletTriangles[meshlet.triangleOffset + triangleCount + r]) };
					for (uint32_t t = range.firstTriangle; t < range.firstTriangle + range.triangleCount && t < triangleCount; ++t)
					{
						triangleSlots[t] = range.slot;
					}
				}
			}
			for (uint32_t t = 0; t < triangleCount; ++t)
			{
				const uint32_t packed{ mesh.meshletTriangles[meshlet.triangleOffset + t] };
				for (uint32_t k = 0; k < 3; ++k)
				{
					out.push_back(mesh.meshletVertices[meshlet.vertexOffset + ((packed >> (8 * k)) & 0xFFu)]);
				}
				slots.push_back(triangleSlots[t]);
			}
		}

		// 対称 3×3 の固有値(降順。三角関数による閉じた形)。
		[[nodiscard]] std::array<double, 3> SymmetricEigenvalues(const double a[3][3])
		{
			const double p1{ a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2] };
			const double q{ (a[0][0] + a[1][1] + a[2][2]) / 3.0 };
			if (p1 <= 1.0e-30)
			{
				std::array<double, 3> e{ a[0][0], a[1][1], a[2][2] };
				std::sort(e.begin(), e.end(), std::greater<double>{});
				return e;
			}
			const double p2{ (a[0][0] - q) * (a[0][0] - q) + (a[1][1] - q) * (a[1][1] - q) + (a[2][2] - q) * (a[2][2] - q) + 2.0 * p1 };
			const double p{ std::sqrt(p2 / 6.0) };
			double b[3][3]{};
			for (uint32_t i = 0; i < 3; ++i)
			{
				for (uint32_t j = 0; j < 3; ++j)
				{
					b[i][j] = (a[i][j] - (i == j ? q : 0.0)) / p;
				}
			}
			const double detB{ b[0][0] * (b[1][1] * b[2][2] - b[1][2] * b[2][1]) - b[0][1] * (b[1][0] * b[2][2] - b[1][2] * b[2][0])
				+ b[0][2] * (b[1][0] * b[2][1] - b[1][1] * b[2][0]) };
			const double r{ std::clamp(detB / 2.0, -1.0, 1.0) };
			const double phi{ std::acos(r) / 3.0 };
			const double pi{ static_cast<double>(Math::Pi) };
			const double e1{ q + 2.0 * p * std::cos(phi) };
			const double e3{ q + 2.0 * p * std::cos(phi + 2.0 * pi / 3.0) };
			const double e2{ 3.0 * q - e1 - e3 };
			return { e1, e2, e3 };
		}

		enum class PartKind : uint32_t
		{
			Thin,   // 細い(柱・手すり): 細長く、面の向きがばらつく(筒)
			Rim,    // 縁: 細長い平らな帯(縁取り)/ 鋭い辺の多い角
			Planar, // 平面
			Other,  // 曲面・その他
			Lod0,   // LOD0 のクラスタ(誤差 0。分類しない)
			Count,
		};
		constexpr const char* kPartNames[]{ "細い(柱・手すり)", "縁(帯・角)", "平面", "曲面・その他", "LOD0" };

		struct ClusterShape final
		{
			double coherence{ 0.0 };  // |Σ 面積 × 法線| ÷ Σ 面積(1 = 平ら)
			double elongation{ 0.0 }; // √(λ2 ÷ λ1)(位置の主成分。小さい = 細長い)
			double sharpShare{ 0.0 }; // クラスタ内の辺のうち二面角 > 45° の割合
		};

		// クラスタの三角形(グローバル頂点 index × 3)の形。位置は座標のビット列で溶接する。
		[[nodiscard]] ClusterShape ShapeOf(const RenderMeshData& mesh, const std::vector<uint32_t>& triangles)
		{
			ClusterShape shape{};
			std::array<double, 3> normalSum{ 0.0, 0.0, 0.0 };
			double areaSum{ 0.0 };
			std::map<std::array<float, 3>, uint32_t> positionId{};
			std::vector<std::array<double, 3>> positions{};
			std::vector<std::array<double, 3>> faceNormals{};
			std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> edges{};
			for (size_t t = 0; t + 2 < triangles.size(); t += 3)
			{
				uint32_t ids[3]{};
				std::array<double, 3> p[3]{};
				for (uint32_t k = 0; k < 3; ++k)
				{
					const float* const v{ mesh.vertices[triangles[t + k]].position };
					const auto [it, inserted]{ positionId.emplace(std::array<float, 3>{ v[0], v[1], v[2] }, static_cast<uint32_t>(positions.size())) };
					if (inserted)
					{
						positions.push_back({ v[0], v[1], v[2] });
					}
					ids[k] = it->second;
					p[k] = positions[ids[k]];
				}
				const std::array<double, 3> e1{ p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] };
				const std::array<double, 3> e2{ p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
				const std::array<double, 3> c{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
				const double len{ std::sqrt(Dot(c, c)) };
				areaSum += 0.5 * len;
				for (uint32_t a = 0; a < 3; ++a)
				{
					normalSum[a] += 0.5 * c[a];
				}
				faceNormals.push_back(len > 0.0 ? std::array<double, 3>{ c[0] / len, c[1] / len, c[2] / len } : std::array<double, 3>{ 0.0, 0.0, 0.0 });
				const uint32_t face{ static_cast<uint32_t>(faceNormals.size() - 1) };
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t a{ ids[k] }, b{ ids[(k + 1) % 3] };
					edges[{ std::min(a, b), std::max(a, b) }].push_back(face);
				}
			}
			shape.coherence = areaSum > 0.0 ? std::sqrt(Dot(normalSum, normalSum)) / areaSum : 0.0;
			// 位置の主成分。
			std::array<double, 3> mean{ 0.0, 0.0, 0.0 };
			for (const auto& q : positions)
			{
				for (uint32_t a = 0; a < 3; ++a)
				{
					mean[a] += q[a] / static_cast<double>(positions.size());
				}
			}
			double cov[3][3]{};
			for (const auto& q : positions)
			{
				for (uint32_t i = 0; i < 3; ++i)
				{
					for (uint32_t j = 0; j < 3; ++j)
					{
						cov[i][j] += (q[i] - mean[i]) * (q[j] - mean[j]);
					}
				}
			}
			const std::array<double, 3> eig{ SymmetricEigenvalues(cov) };
			shape.elongation = eig[0] > 0.0 ? std::sqrt(std::max(eig[1], 0.0) / eig[0]) : 1.0;
			uint32_t internalEdges{ 0 }, sharpEdges{ 0 };
			const double sharpCos{ std::cos(static_cast<double>(Math::DegreesToRadians(45.0f))) };
			for (const auto& [edge, faces] : edges)
			{
				if (faces.size() != 2)
				{
					continue;
				}
				++internalEdges;
				sharpEdges += Dot(faceNormals[faces[0]], faceNormals[faces[1]]) < sharpCos ? 1u : 0u;
			}
			shape.sharpShare = internalEdges > 0 ? static_cast<double>(sharpEdges) / internalEdges : 0.0;
			return shape;
		}

		[[nodiscard]] PartKind KindOf(const ClusterShape& shape)
		{
			if (shape.elongation < 0.25)
			{
				return shape.coherence < 0.8 ? PartKind::Thin : PartKind::Rim;
			}
			if (shape.coherence >= 0.95)
			{
				return PartKind::Planar;
			}
			return shape.sharpShare >= 0.2 ? PartKind::Rim : PartKind::Other;
		}
	}

	// クラスタごとの誤差の見積もりと実際(MeshletCookQuality.md §62)。依頼 = Samples/Sandbox/Saved/MeshletClusterAuditRequest.txt
	// (`cooked` / `asset` / `place` / `variant` / `threshold` は DISABLED_LeafAnatomy と同じ)。配置ありの代理の視点ごとに、T の切り口のクラスタについて
	// 予測 = 実行時と同じ式の画面上の誤差(px)、実際 = max(輪郭のずれ, 面のずれ):
	//   輪郭のずれ(px)= (切り口だけが描いた画素 + LOD0 だけが描いた画素)÷ 切り口の輪郭の画素(背景に接する画素)。LOD0 だけが描いた画素は、
	//   その画素の LOD0 のクラスタから DAG を上へたどって切り口に入っている祖先のうち、画面上の重心が最も近いものへ帰属する。
	//   面のずれ(px)= 両方が描いた画素の奥行きの差 × 焦点距離 ÷ 奥行き の中央値(上限 16)。
	// 分類: 予測 ≫ 実際(実際 < 予測 ÷ 4)/ 予測 ≪ 実際(実際 > 2 × 予測 かつ > 0.5 px)/ 合う。重み = クラスタの三角形。
	// 部品の種類はクラスタの形から推定(cluster_audit::KindOf)。出力 = 標準出力の表と Samples/Sandbox/Saved/MeshletClusterAudit.json。
	TEST(MeshletProxyMetric, DISABLED_ClusterErrorAudit)
	{
		using namespace cluster_audit;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletClusterAuditRequest.txt" };
		ASSERT_TRUE(request) << "依頼が無い";
		std::vector<ProxyAsset> assets{};
		std::map<std::string, std::vector<ProxyPlacement>> placementsOf{};
		std::filesystem::path materialsDir{ cookedDir };
		std::string tokens{};
		double threshold{ kBaseThreshold };
		uint32_t viewCount{ 6 };
		double supersample{ 1.0 };
		std::string line{};
		while (std::getline(request, line))
		{
			line = line.substr(0, line.find('#'));
			std::istringstream fields{ line };
			std::string kind{};
			if (!(fields >> kind))
			{
				continue;
			}
			if (kind == "asset")
			{
				ProxyAsset asset{};
				std::string distance{};
				ASSERT_TRUE(fields >> asset.guid >> distance >> asset.name) << line;
				assets.push_back(asset);
			}
			else if (kind == "place")
			{
				std::string hex{};
				ProxyPlacement placement{};
				ASSERT_TRUE(fields >> hex >> placement.weight >> placement.position[0] >> placement.position[1] >> placement.position[2]) << line;
				placementsOf[hex].push_back(placement);
			}
			else if (kind == "cooked")
			{
				std::string rest{};
				std::getline(fields >> std::ws, rest);
				materialsDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } };
			}
			else if (kind == "variant")
			{
				ASSERT_TRUE(fields >> tokens) << line;
			}
			else if (kind == "threshold")
			{
				ASSERT_TRUE(fields >> threshold) << line;
			}
			else if (kind == "views")
			{
				ASSERT_TRUE(fields >> viewCount) << line;
			}
			else if (kind == "supersample")
			{
				ASSERT_TRUE(fields >> supersample) << line;
				ASSERT_GE(supersample, 1.0);
			}
			else if (kind != "masks")
			{
				FAIL() << "知らない行: " << line;
			}
		}
		ASSERT_FALSE(assets.empty());
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::map<std::string, ProxyMaterial> materialCache{};
		constexpr uint32_t kNoTag{ 0xFFFFFFFFu };
		constexpr uint32_t kKinds{ static_cast<uint32_t>(PartKind::Count) };
		// [種類][0 = 予測 ≫ 実際 / 1 = 合う / 2 = 予測 ≪ 実際] の三角形(全資産・全視点の和)。
		double total[kKinds][3]{};
		std::ofstream json{ savedDir / "MeshletClusterAudit.json" };
		ASSERT_TRUE(json);
		json << "{\"threshold\":" << threshold << ",\"variant\":\"" << tokens << "\",\"clusters\":[";
		bool firstRow{ true };
		for (size_t a = 0; a < assets.size(); ++a)
		{
			const auto source{ sources.find(assets[a].guid) };
			ASSERT_NE(source, sources.end()) << assets[a].guid;
			RenderMeshData input{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, input)) << assets[a].name;
			std::vector<const ProxyAlphaMask*> slotMasks{};
			if (const std::optional<Guid> meshGuid{ GuidFromFileHex(assets[a].guid) })
			{
				for (const Guid& material : LoadMeshDefaultMaterials(materialsDir, *meshGuid))
				{
					const std::string key{ CookedFileStem(material) };
					auto it{ materialCache.find(key) };
					if (it == materialCache.end())
					{
						it = materialCache.emplace(key, LoadProxyMaterial(materialsDir, material, kMaskMaxSize)).first;
					}
					slotMasks.push_back(it->second.kind == ProxyMaterialKind::Masked && it->second.mask ? &*it->second.mask : nullptr);
				}
			}
			MeshletBuildOptions options{};
			ASSERT_TRUE(ApplyMeshletBuildVariant(options, tokens)) << tokens;
			RenderMeshData mesh{ input };
			BuildMeshlets(mesh, options);
			ASSERT_FALSE(mesh.meshlets.empty());
			const uint32_t clusterCount{ static_cast<uint32_t>(mesh.meshlets.size()) };
			std::vector<uint32_t> levelOf(clusterCount, 0), memberGroupOf(clusterCount, kNoTag);
			for (uint32_t g = 0; g < mesh.dagGroups.size(); ++g)
			{
				for (const uint32_t m : mesh.dagGroups[g].generated)
				{
					levelOf[m] = mesh.dagGroups[g].level + 1;
				}
				for (const uint32_t m : mesh.dagGroups[g].members)
				{
					memberGroupOf[m] = g;
				}
			}
			// 参照 = LOD0 のクラスタの三角形(札 = クラスタ番号)。
			std::vector<uint32_t> lod0Triangles{}, lod0Slots{}, lod0Tags{};
			for (uint32_t m = 0; m < clusterCount; ++m)
			{
				if (levelOf[m] != 0)
				{
					continue;
				}
				const size_t before{ lod0Slots.size() };
				AppendCluster(mesh, m, lod0Triangles, lod0Slots);
				lod0Tags.insert(lod0Tags.end(), lod0Slots.size() - before, m);
			}
			// クラスタの形(一度だけ)。
			std::vector<std::optional<PartKind>> kindOf(clusterCount);
			const auto kindOfCluster = [&](const uint32_t m)
			{
				if (!kindOf[m])
				{
					std::vector<uint32_t> tris{}, slots{};
					AppendCluster(mesh, m, tris, slots);
					kindOf[m] = levelOf[m] == 0 ? PartKind::Lod0 : KindOf(ShapeOf(mesh, tris));
				}
				return *kindOf[m];
			};
			std::vector<ProxyPlacement> placements{ placementsOf[assets[a].guid] };
			ASSERT_FALSE(placements.empty()) << assets[a].name << ": place 行が無い";
			const std::vector<ProxyCamera> cameras{ CamerasFromPlacements(mesh, placements, viewCount) };
			double assetTotal[kKinds][3]{};
			for (size_t c = 0; c < cameras.size(); ++c)
			{
				const ProxyCamera& camera{ cameras[c] };
				ProxyCamera drawCamera{ camera }; // 描画だけ超標本(選択は camera)
				drawCamera.focal *= supersample;
				drawCamera.supersample = supersample;
				NormalImage reference{ MakeImage(mesh, drawCamera) };
				reference.tag.assign(reference.depth.size(), kNoTag);
				Rasterize(mesh, lod0Triangles, drawCamera, reference, lod0Slots, slotMasks, &lod0Tags);
				// 切り口(実行時と同じ式)。
				std::vector<uint8_t> inCut(clusterCount, 0);
				std::vector<uint32_t> cutTriangles{}, cutSlots{}, cutTags{};
				for (uint32_t m = 0; m < clusterCount; ++m)
				{
					const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
					const bool selfOk{ ProjectClusterErrorPx(camera, cull.lodCenter, cull.lodRadius, cull.lodError) <= threshold };
					const bool root{ cull.parentError > 1.0e30f };
					const bool parentTooCoarse{ root || ProjectClusterErrorPx(camera, cull.parentCenter, cull.parentRadius, cull.parentError) > threshold };
					if (selfOk && parentTooCoarse)
					{
						inCut[m] = 1;
						const size_t before{ cutSlots.size() };
						AppendCluster(mesh, m, cutTriangles, cutSlots);
						cutTags.insert(cutTags.end(), cutSlots.size() - before, m);
					}
				}
				NormalImage image{ reference };
				std::fill(image.depth.begin(), image.depth.end(), std::numeric_limits<float>::infinity());
				std::fill(image.normal.begin(), image.normal.end(), std::array<uint8_t, 3>{ 0, 0, 0 });
				std::fill(image.tag.begin(), image.tag.end(), kNoTag);
				Rasterize(mesh, cutTriangles, drawCamera, image, cutSlots, slotMasks, &cutTags);
				// クラスタごとの集計。1 周目: 画素・重心・輪郭・面のずれ・切り口だけの画素。
				struct Acc final
				{
					double pixels{ 0.0 }, cx{ 0.0 }, cy{ 0.0 }, boundary{ 0.0 }, extra{ 0.0 }, lost{ 0.0 };
					double normalDiffSum{ 0.0 }, normalDiff8{ 0.0 }; // 両方が描いた画素の法線ビューの差(3 成分の最大)の和 / > 8 の画素
					std::vector<double> surface{};
				};
				std::map<uint32_t, Acc> acc{};
				const uint32_t w{ image.width }, h{ image.height };
				for (uint32_t y = 0; y < h; ++y)
				{
					for (uint32_t x = 0; x < w; ++x)
					{
						const size_t i{ size_t{ y } * w + x };
						const uint32_t tag{ image.tag[i] };
						if (tag == kNoTag)
						{
							continue;
						}
						Acc& cell{ acc[tag] };
						cell.pixels += 1.0;
						cell.cx += x;
						cell.cy += y;
						const bool edge{ x == 0 || y == 0 || x + 1 == w || y + 1 == h || image.tag[i - 1] == kNoTag || image.tag[i + 1] == kNoTag
							|| image.tag[i - w] == kNoTag || image.tag[i + w] == kNoTag };
						cell.boundary += edge ? 1.0 : 0.0;
						if (!std::isfinite(reference.depth[i]))
						{
							cell.extra += 1.0;
						}
						else
						{
							const double d{ std::abs(static_cast<double>(image.depth[i]) - reference.depth[i]) * camera.focal / reference.depth[i] }; // 元の画素単位
							cell.surface.push_back(std::min(d, 16.0));
							int32_t nd{ 0 };
							for (uint32_t k = 0; k < 3; ++k)
							{
								nd = std::max(nd, std::abs(int32_t{ image.normal[i][k] } - int32_t{ reference.normal[i][k] }));
							}
							cell.normalDiffSum += nd;
							cell.normalDiff8 += nd > 8 ? 1.0 : 0.0;
						}
					}
				}
				// 2 周目: LOD0 だけが描いた画素を、切り口に入っている祖先のうち重心が最も近いものへ。
				std::map<uint32_t, std::vector<uint32_t>> ancestorsOf{};
				const auto cutAncestors = [&](const uint32_t m0) -> const std::vector<uint32_t>&
				{
					auto it{ ancestorsOf.find(m0) };
					if (it != ancestorsOf.end())
					{
						return it->second;
					}
					std::vector<uint32_t> found{}, stack{ m0 };
					std::vector<uint8_t> seen(clusterCount, 0);
					while (!stack.empty())
					{
						const uint32_t m{ stack.back() };
						stack.pop_back();
						if (seen[m] != 0)
						{
							continue;
						}
						seen[m] = 1;
						if (inCut[m] != 0)
						{
							found.push_back(m);
							continue;
						}
						if (memberGroupOf[m] != kNoTag)
						{
							for (const uint32_t parent : mesh.dagGroups[memberGroupOf[m]].generated)
							{
								stack.push_back(parent);
							}
						}
					}
					return ancestorsOf.emplace(m0, std::move(found)).first->second;
				};
				for (uint32_t y = 0; y < h; ++y)
				{
					for (uint32_t x = 0; x < w; ++x)
					{
						const size_t i{ size_t{ y } * w + x };
						if (image.tag[i] != kNoTag || reference.tag[i] == kNoTag)
						{
							continue;
						}
						const std::vector<uint32_t>& candidates{ cutAncestors(reference.tag[i]) };
						uint32_t best{ kNoTag };
						double bestDistance{ std::numeric_limits<double>::infinity() };
						for (const uint32_t candidate : candidates)
						{
							const auto found{ acc.find(candidate) };
							if (found == acc.end() || found->second.pixels <= 0.0)
							{
								best = best == kNoTag ? candidate : best;
								continue;
							}
							const double dx{ found->second.cx / found->second.pixels - x }, dy{ found->second.cy / found->second.pixels - y };
							const double distance{ dx * dx + dy * dy };
							if (distance < bestDistance)
							{
								bestDistance = distance;
								best = candidate;
							}
						}
						if (best != kNoTag)
						{
							acc[best].lost += 1.0;
						}
					}
				}
				for (auto& [m, cell] : acc)
				{
					const MeshletCullInfo& cull{ mesh.meshletCullInfo[m] };
					const double predicted{ levelOf[m] == 0 ? 0.0 : ProjectClusterErrorPx(camera, cull.lodCenter, cull.lodRadius, cull.lodError) };
					// 輪郭のずれ = 変わった画素 ÷ 輪郭の画素(超標本の画素)を元の画素単位へ(÷ 倍率)。
					const double silhouette{ (cell.extra + cell.lost) / std::max(cell.boundary, 1.0) / supersample };
					double surface{ 0.0 }, surfaceP90{ 0.0 };
					if (!cell.surface.empty())
					{
						std::sort(cell.surface.begin(), cell.surface.end());
						surface = cell.surface[cell.surface.size() / 2];
						surfaceP90 = cell.surface[(cell.surface.size() * 9) / 10];
					}
					const double actual{ std::max(silhouette, surface) };
					const PartKind kind{ kindOfCluster(m) };
					uint32_t bucket{ 1 };
					if (kind != PartKind::Lod0)
					{
						bucket = actual < predicted / 4.0 ? 0u : (actual > 2.0 * predicted && actual > 0.5 ? 2u : 1u);
					}
					const double triangles{ static_cast<double>((mesh.meshlets[m].counts >> 8) & 0xFFu) };
					assetTotal[static_cast<uint32_t>(kind)][bucket] += triangles;
					total[static_cast<uint32_t>(kind)][bucket] += triangles;
					json << (firstRow ? "" : ",") << "{\"asset\":\"" << assets[a].name << "\",\"view\":" << c << ",\"cluster\":" << m << ",\"level\":" << levelOf[m]
						<< ",\"kind\":" << static_cast<uint32_t>(kind) << ",\"triangles\":" << triangles << ",\"predicted\":" << predicted
						<< ",\"silhouette\":" << silhouette << ",\"surface\":" << surface << ",\"surfaceP90\":" << surfaceP90
						<< ",\"normalDiffMean\":" << (cell.surface.empty() ? 0.0 : cell.normalDiffSum / static_cast<double>(cell.surface.size()))
						<< ",\"normalDiff8Share\":" << (cell.surface.empty() ? 0.0 : cell.normalDiff8 / static_cast<double>(cell.surface.size()))
						<< ",\"pixels\":" << cell.pixels / (supersample * supersample) << ",\"extra\":" << cell.extra
						<< ",\"lost\":" << cell.lost << ",\"boundary\":" << cell.boundary << "}";
					firstRow = false;
				}
			}
			double assetSum{ 0.0 };
			for (uint32_t k = 0; k < kKinds; ++k)
			{
				assetSum += assetTotal[k][0] + assetTotal[k][1] + assetTotal[k][2];
			}
			std::printf("[clusteraudit] %-28s", assets[a].name.c_str());
			for (uint32_t k = 0; k < kKinds; ++k)
			{
				const double sum{ assetTotal[k][0] + assetTotal[k][1] + assetTotal[k][2] };
				if (sum <= 0.0)
				{
					continue;
				}
				std::printf(" | %s %.0f%%(≫ %.0f%%・≪ %.0f%%)", kPartNames[k], 100.0 * sum / assetSum, 100.0 * assetTotal[k][0] / sum, 100.0 * assetTotal[k][2] / sum);
			}
			std::printf("\n");
			std::fflush(stdout);
		}
		json << "]}\n";
		double all{ 0.0 };
		for (uint32_t k = 0; k < kKinds; ++k)
		{
			all += total[k][0] + total[k][1] + total[k][2];
		}
		std::printf("[clusteraudit] 全体(三角形の重み): 種類 | 割合 | 予測 ≫ 実際 | 合う | 予測 ≪ 実際\n");
		for (uint32_t k = 0; k < kKinds; ++k)
		{
			const double sum{ total[k][0] + total[k][1] + total[k][2] };
			if (sum <= 0.0)
			{
				continue;
			}
			std::printf("[clusteraudit] %s | %.1f%% | %.1f%% | %.1f%% | %.1f%%\n", kPartNames[k], 100.0 * sum / all, 100.0 * total[k][0] / sum,
				100.0 * total[k][1] / sum, 100.0 * total[k][2] / sum);
		}
	}

	namespace whole_lod
	{
		/** 簡約した三角形の 1 段(描く三角形 = mesh の頂点の index)。 */
		struct Level final
		{
			RenderMeshData mesh{}; // 頂点の持ち主(外のメッシュ・Hoppe の足した頂点)。空 = 元の入力の頂点を使う
			std::vector<uint32_t> indices{};
		};

		// 外のメッシュ(c01 の UE の出力を変換したもの)。形式 = u32 頂点数・u32 index 数・頂点ごとに位置 3 + 法線 3 の float・index(u32)。
		[[nodiscard]] bool LoadExternal(const std::filesystem::path& path, Level& level)
		{
			std::ifstream in{ path, std::ios::binary };
			if (!in)
			{
				return false;
			}
			uint32_t vertexCount{ 0 }, indexCount{ 0 };
			in.read(reinterpret_cast<char*>(&vertexCount), 4);
			in.read(reinterpret_cast<char*>(&indexCount), 4);
			std::vector<float> data(size_t{ vertexCount } * 6);
			in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size() * sizeof(float)));
			level.indices.resize(indexCount);
			in.read(reinterpret_cast<char*>(level.indices.data()), static_cast<std::streamsize>(level.indices.size() * sizeof(uint32_t)));
			if (!in)
			{
				return false;
			}
			level.mesh.vertices.resize(vertexCount);
			for (uint32_t v = 0; v < vertexCount; ++v)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					level.mesh.vertices[v].position[k] = data[size_t{ v } * 6 + k];
					level.mesh.vertices[v].normal[k] = data[size_t{ v } * 6 + 3 + k];
				}
			}
			return true;
		}

		// 段 1 つを外のメッシュと同じ形式で書く(使う頂点だけに詰める)。§65 の単体レベルの確認で glTF に組む。
		void WriteLevel(const std::filesystem::path& path, const RenderMeshData& mesh, const std::vector<uint32_t>& indices)
		{
			std::vector<uint32_t> remap(mesh.vertices.size(), 0xFFFFFFFFu);
			std::vector<float> data{};
			std::vector<uint32_t> out{};
			for (const uint32_t v : indices)
			{
				if (remap[v] == 0xFFFFFFFFu)
				{
					remap[v] = static_cast<uint32_t>(data.size() / 6);
					const StaticMeshVertex& vertex{ mesh.vertices[v] };
					data.insert(data.end(), { vertex.position[0], vertex.position[1], vertex.position[2], vertex.normal[0], vertex.normal[1], vertex.normal[2] });
				}
				out.push_back(remap[v]);
			}
			std::ofstream file{ path, std::ios::binary };
			const uint32_t header[2]{ static_cast<uint32_t>(data.size() / 6), static_cast<uint32_t>(out.size()) };
			file.write(reinterpret_cast<const char*>(header), sizeof(header));
			file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size() * sizeof(float)));
			file.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size() * sizeof(uint32_t)));
		}

		// 位置の代表(座標のビット列が同じ = 同じ代表)。SimplifyHoppe の positionRemap。
		[[nodiscard]] std::vector<uint32_t> PositionRemap(const RenderMeshData& mesh)
		{
			std::vector<uint32_t> out(mesh.vertices.size());
			std::map<std::array<float, 3>, uint32_t> seen{};
			for (uint32_t v = 0; v < mesh.vertices.size(); ++v)
			{
				const float* const p{ mesh.vertices[v].position };
				out[v] = seen.emplace(std::array<float, 3>{ p[0], p[1], p[2] }, v).first->second;
			}
			return out;
		}

		// 視点ごとに、誤差 target に達する三角形数を段々(三角形の多い順、先頭 = LOD0 の誤差 0)から補間する(誤差で三角形数の対数を線形補間)。
		// 粗い端でも target に届かなければ粗い端の三角形数(clamped = true)。
		[[nodiscard]] double TrianglesAtError(const std::vector<std::pair<double, double>>& ladder, const double target, bool& clamped)
		{
			for (size_t i = 0; i + 1 < ladder.size(); ++i)
			{
				const auto [n0, e0]{ ladder[i] };
				const auto [n1, e1]{ ladder[i + 1] };
				if (e0 <= target && target <= e1)
				{
					if (e1 == e0 || n0 <= 0.0 || n1 <= 0.0)
					{
						return n0;
					}
					const double t{ (target - e0) / (e1 - e0) };
					return std::exp(std::log(n0) + t * (std::log(n1) - std::log(n0)));
				}
			}
			clamped = true;
			return ladder.empty() ? 0.0 : ladder.back().first;
		}
	}

	// DAG の作り方の損と簡約器の損の切り分け(MeshletCookQuality.md §65)。依頼 = Samples/Sandbox/Saved/MeshletWholeLodRequest.txt:
	//   `asset` / `place` / `views`(配置ありの代理と同じ)/ `external <GUID の 16 進> <ファイル>`(UE の全体 1 回の簡約の段 1 つ。何行でも)。
	// 視点ごとに、(a) 既定の DAG の T 0.8 の切り口の誤差(平均誤差 = 法線の差の和)を目標にして、同じ誤差に要る三角形を
	//   (b) meshoptimizer の全体 1 回の簡約(§19 の現設定: 法線 0.5・UV0 0.25・ErrorAbsolute | Permissive。固定なし)の段々、
	//   (bH) Hoppe の全体 1 回の簡約(cook の既定の Hoppe の設定。固定なし)の段々、(c) 外のメッシュの段々 から補間する。
	// 段々 = 元の三角形の 2^(-k/2)(k = 1..、64 枚まで)。Masked の抜きは描かない(葉の資産は対象外)。出力 = 標準出力と MeshletWholeLod.json。
	// §103.4(計測用): 細い部品の資産で、Zen の全体 1 回の段(§68 の dump = meshopt / hoppe)と UE の書き出し(外のメッシュ)の、元(LOD0)からの被覆(輪郭)のずれを
	// 同じ物差し(MeshletCoverageDeviationOf = 13 方向の正射影の被覆の差。Hausdorff / 面積 ÷ 周長 / 失った面積の割合)で段ごとに出す。
	// 依頼 Saved/MeshletThinEdgeRequest.txt: `dump <dir>`・`resolution <n>`・`asset <名前> <GUID> <UE の bin の dir> <UE の名前>`。出力 Saved/MeshletThinEdge.json。
	// 動かし方: --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.DISABLED_ThinEdgeCoverage
	TEST(MeshletProxyMetric, DISABLED_ThinEdgeCoverage)
	{
		using namespace whole_lod;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletThinEdgeRequest.txt" };
		ASSERT_TRUE(request) << "依頼が無い";
		struct Asset final
		{
			std::string name{}, guid{}, ueShort{};
			std::filesystem::path ueDir{};
		};
		std::vector<Asset> assets{};
		std::filesystem::path dumpDir{};
		uint32_t resolution{ 512 };
		std::string line{};
		while (std::getline(request, line))
		{
			line = line.substr(0, line.find('#'));
			std::istringstream fields{ line };
			std::string kind{};
			if (!(fields >> kind))
			{
				continue;
			}
			if (kind == "asset")
			{
				Asset asset{};
				std::string dir{};
				ASSERT_TRUE(fields >> asset.name >> asset.guid >> dir >> asset.ueShort) << line;
				asset.ueDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(dir.c_str()) } };
				assets.push_back(asset);
			}
			else if (kind == "dump")
			{
				std::string rest{};
				std::getline(fields >> std::ws, rest);
				dumpDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } };
			}
			else if (kind == "resolution")
			{
				ASSERT_TRUE(fields >> resolution) << line;
			}
			else
			{
				FAIL() << "知らない行: " << line;
			}
		}
		ASSERT_FALSE(assets.empty());
		ASSERT_FALSE(dumpDir.empty());
		// 置き場の中で <prefix> で始まる .bin を集める(三角形数の降順)。
		const auto filesWithPrefix = [](const std::filesystem::path& dir, const std::string& prefix)
		{
			std::vector<std::pair<uint64_t, std::filesystem::path>> out{};
			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ dir })
			{
				const std::string file{ entry.path().filename().string() };
				if (entry.is_regular_file() && file.rfind(prefix, 0) == 0 && entry.path().extension() == ".bin")
				{
					out.emplace_back(0u, entry.path());
				}
			}
			return out;
		};
		std::ofstream json{ savedDir / "MeshletThinEdge.json" };
		ASSERT_TRUE(json);
		json << "{\"resolution\":" << resolution << ",\"assets\":{";
		bool firstAsset{ true };
		for (const Asset& asset : assets)
		{
			const std::vector<std::pair<uint64_t, std::filesystem::path>> sourceFiles{ filesWithPrefix(dumpDir, asset.guid + "__source__") };
			ASSERT_EQ(sourceFiles.size(), 1u) << asset.name << ": 元の段が 1 つでない";
			Level source{};
			ASSERT_TRUE(LoadExternal(sourceFiles[0].second, source)) << asset.name;
			const uint64_t sourceTriangles{ source.indices.size() / 3 };
			json << (firstAsset ? "" : ",") << "\"" << asset.name << "\":{\"sourceTriangles\":" << sourceTriangles << ",\"levels\":[";
			firstAsset = false;
			bool firstLevel{ true };
			const auto evaluate = [&](const char* const kind, const std::filesystem::path& path)
			{
				Level level{};
				ASSERT_TRUE(LoadExternal(path, level)) << path.string();
				// 元の頂点の後ろに段の頂点を足した 1 つのメッシュにして、参照 = 元・出力 = 段 で被覆の差を測る。
				RenderMeshData merged{};
				merged.vertices = source.mesh.vertices;
				merged.vertices.insert(merged.vertices.end(), level.mesh.vertices.begin(), level.mesh.vertices.end());
				std::vector<uint32_t> output{ level.indices };
				const uint32_t offset{ static_cast<uint32_t>(source.mesh.vertices.size()) };
				for (uint32_t& v : output)
				{
					v += offset;
				}
				const MeshletCoverageDeviation deviation{ MeshletCoverageDeviationOf(merged, source.indices, output, resolution) };
				std::printf("[thinedge] %s %s tris %zu hausdorff %.6g areaPerPerimeter %.6g lostFraction %.4f\n", asset.name.c_str(), kind, level.indices.size() / 3,
					static_cast<double>(deviation.hausdorff), static_cast<double>(deviation.areaPerPerimeter), static_cast<double>(deviation.lostAreaFraction));
				json << (firstLevel ? "" : ",") << "{\"kind\":\"" << kind << "\",\"tris\":" << level.indices.size() / 3 << ",\"hausdorff\":" << deviation.hausdorff
					<< ",\"areaPerPerimeter\":" << deviation.areaPerPerimeter << ",\"lostFraction\":" << deviation.lostAreaFraction << "}";
				firstLevel = false;
			};
			for (const char* const kind : { "meshopt", "hoppe", "noattr" })
			{
				for (const auto& [unused, path] : filesWithPrefix(dumpDir, asset.guid + "__" + kind + "__"))
				{
					evaluate(kind, path);
				}
			}
			for (const auto& [unused, path] : filesWithPrefix(asset.ueDir, asset.ueShort + "__"))
			{
				evaluate("ue", path);
			}
			json << "]}";
		}
		json << "}}";
	}

	TEST(MeshletProxyMetric, DISABLED_WholeLodCompare)
	{
		using namespace whole_lod;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletWholeLodRequest.txt" };
		ASSERT_TRUE(request) << "依頼が無い";
		std::vector<ProxyAsset> assets{};
		std::map<std::string, std::vector<ProxyPlacement>> placementsOf{};
		std::map<std::string, std::vector<std::filesystem::path>> externalOf{};
		uint32_t viewCount{ 6 };
		std::filesystem::path dumpDir{}; // 空でなければ、元・(b)・(bH) の段々をここへ書く(<GUID>__<種類>__<三角形>.bin)
		bool variants{ false };
		std::string line{};
		while (std::getline(request, line))
		{
			line = line.substr(0, line.find('#'));
			std::istringstream fields{ line };
			std::string kind{};
			if (!(fields >> kind))
			{
				continue;
			}
			if (kind == "asset")
			{
				ProxyAsset asset{};
				std::string distance{};
				ASSERT_TRUE(fields >> asset.guid >> distance >> asset.name) << line;
				assets.push_back(asset);
			}
			else if (kind == "place")
			{
				std::string hex{};
				ProxyPlacement placement{};
				ASSERT_TRUE(fields >> hex >> placement.weight >> placement.position[0] >> placement.position[1] >> placement.position[2]) << line;
				placementsOf[hex].push_back(placement);
			}
			else if (kind == "external")
			{
				std::string hex{}, rest{};
				ASSERT_TRUE(fields >> hex) << line;
				std::getline(fields >> std::ws, rest);
				externalOf[hex].push_back(std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } });
			}
			else if (kind == "views")
			{
				ASSERT_TRUE(fields >> viewCount) << line;
			}
			else if (kind == "variants")
			{
				variants = true; // §68: 全体 1 回の簡約の切り替え(prune / noattr / sloppy)も書き出す
			}
			else if (kind == "dump")
			{
				std::string rest{};
				std::getline(fields >> std::ws, rest);
				dumpDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } };
				std::filesystem::create_directories(dumpDir);
			}
			else if (kind != "cooked" && kind != "masks")
			{
				FAIL() << "知らない行: " << line;
			}
		}
		ASSERT_FALSE(assets.empty());
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::ofstream json{ savedDir / "MeshletWholeLod.json" };
		ASSERT_TRUE(json);
		json << "{\"assets\":[";
		for (size_t a = 0; a < assets.size(); ++a)
		{
			const auto source{ sources.find(assets[a].guid) };
			ASSERT_NE(source, sources.end()) << assets[a].guid;
			RenderMeshData input{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, input)) << assets[a].name;
			const std::vector<ProxyPlacement>& placements{ placementsOf[assets[a].guid] };
			ASSERT_FALSE(placements.empty()) << assets[a].name;
			RenderMeshData dag{ input };
			BuildMeshlets(dag, MeshletBuildOptions{});
			const std::vector<ProxyCamera> cameras{ CamerasFromPlacements(dag, placements, viewCount) };
			const uint64_t lod0Triangles{ input.indices.size() / 3 };

			// 部品の種類(LOD0 のクラスタの形の三角形の重み。cluster_audit::KindOf)。
			double kindTriangles[static_cast<uint32_t>(cluster_audit::PartKind::Count)]{};
			{
				std::vector<uint8_t> generated(dag.meshlets.size(), 0);
				for (const MeshletDagGroup& g : dag.dagGroups)
				{
					for (const uint32_t m : g.generated)
					{
						generated[m] = 1;
					}
				}
				for (uint32_t m = 0; m < dag.meshlets.size(); ++m)
				{
					if (generated[m] != 0)
					{
						continue;
					}
					std::vector<uint32_t> tris{}, slots{};
					cluster_audit::AppendCluster(dag, m, tris, slots);
					kindTriangles[static_cast<uint32_t>(cluster_audit::KindOf(cluster_audit::ShapeOf(dag, tris)))] += static_cast<double>(tris.size() / 3);
				}
			}

			// 参照(LOD0)と、(a) の T 0.8 の切り口の誤差・三角形。
			std::vector<NormalImage> references{};
			std::vector<double> target(cameras.size(), 0.0), dagTriangles(cameras.size(), 0.0);
			const auto errorOf = [&](const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const size_t c)
			{
				NormalImage image{ references[c] };
				std::fill(image.depth.begin(), image.depth.end(), std::numeric_limits<float>::infinity());
				std::fill(image.normal.begin(), image.normal.end(), std::array<uint8_t, 3>{ 0, 0, 0 });
				Rasterize(mesh, indices, cameras[c], image);
				return static_cast<double>(Compare(image, references[c]).sumAbs);
			};
			for (size_t c = 0; c < cameras.size(); ++c)
			{
				NormalImage reference{ MakeImage(input, cameras[c]) };
				Rasterize(input, input.indices, cameras[c], reference);
				references.push_back(std::move(reference));
			}
			for (size_t c = 0; c < cameras.size(); ++c)
			{
				const std::vector<uint32_t> cut{ CutTriangles(dag, cameras[c], kBaseThreshold) };
				target[c] = errorOf(dag, cut, c);
				dagTriangles[c] = static_cast<double>(cut.size() / 3);
			}

			// 段々の三角形数(元の 2^(-k/2)、64 枚まで)。
			std::vector<size_t> targets{};
			for (uint32_t k = 1; k < 40; ++k)
			{
				const size_t t{ static_cast<size_t>(static_cast<double>(lod0Triangles) * std::pow(2.0, -0.5 * k)) };
				if (t < 64)
				{
					break;
				}
				targets.push_back(t);
			}
			// ladder[c] = (三角形, 誤差) の列。先頭 = LOD0。
			const auto evaluateLadder = [&](const std::vector<Level>& levels, const char* label, double& outSum, uint32_t& outClamped)
			{
				outSum = 0.0;
				outClamped = 0;
				for (size_t c = 0; c < cameras.size(); ++c)
				{
					std::vector<std::pair<double, double>> ladder{ { static_cast<double>(lod0Triangles), 0.0 } };
					for (const Level& level : levels)
					{
						const RenderMeshData& mesh{ level.mesh.vertices.empty() ? input : level.mesh };
						ladder.emplace_back(static_cast<double>(level.indices.size() / 3), errorOf(mesh, level.indices, c));
					}
					// 誤差は粗くなるほど増えるはずだが、揺れで逆転したら累積最大にする(補間を単調に)。
					for (size_t i = 1; i < ladder.size(); ++i)
					{
						ladder[i].second = std::max(ladder[i].second, ladder[i - 1].second);
					}
					bool clamped{ false };
					outSum += target[c] <= 0.0 ? static_cast<double>(lod0Triangles) : TrianglesAtError(ladder, target[c], clamped);
					outClamped += clamped ? 1u : 0u;
				}
				(void)label;
			};
			// (b) meshoptimizer。
			std::vector<Level> meshoptLevels{};
			{
				const float weights[5]{ 0.5f, 0.5f, 0.5f, 0.25f, 0.25f };
				const uint32_t options{ static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive) };
				for (const size_t t : targets)
				{
					Level level{};
					level.indices.assign(input.indices.size(), 0);
					float error{ 0.0f };
					level.indices.resize(meshopt_simplifyWithAttributes(level.indices.data(), input.indices.data(), input.indices.size(), input.vertices[0].position,
						input.vertices.size(), sizeof(StaticMeshVertex), input.vertices[0].normal, sizeof(StaticMeshVertex), weights, 5, nullptr, t * 3, FLT_MAX,
						options, &error));
					// §68: 目標に届いたか(目標・結果・meshoptimizer の返す誤差)
					std::printf("[wholelodb] %s meshopt target %zu result %zu error %.6g\n", assets[a].name.c_str(), t, level.indices.size() / 3, static_cast<double>(error));
					if (!meshoptLevels.empty() && level.indices.size() >= meshoptLevels.back().indices.size())
					{
						std::printf("[wholelodb] %s meshopt 進まないので打ち切り(目標 %zu)\n", assets[a].name.c_str(), t);
						break; // 進まない
					}
					meshoptLevels.push_back(std::move(level));
				}
			}
			// §68: 全体 1 回の簡約の安い切り替え(依頼に「variants」行があるときだけ。dump に <GUID>__<変種>__<三角形>.bin を書く)
			//   prune  = 上と同じ + meshopt_SimplifyPrune(小さい塊を消してよい)
			//   noattr = 属性の重み 0(位置だけ。meshopt_simplify・同じ印)
			//   sloppy = 粗い側の段(目標 ≤ LOD0 / 16)と、届かなかった段から先を meshopt_simplifySloppy(位置の格子で併合。元から)で作る
			if (variants && !dumpDir.empty())
			{
				const float weights[5]{ 0.5f, 0.5f, 0.5f, 0.25f, 0.25f };
				const uint32_t options{ static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive) };
				bool stalled{ false };
				for (const size_t t : targets)
				{
					std::vector<uint32_t> out(input.indices.size());
					float error{ 0.0f };
					out.resize(meshopt_simplifyWithAttributes(out.data(), input.indices.data(), input.indices.size(), input.vertices[0].position,
						input.vertices.size(), sizeof(StaticMeshVertex), input.vertices[0].normal, sizeof(StaticMeshVertex), weights, 5, nullptr, t * 3, FLT_MAX,
						options | static_cast<uint32_t>(meshopt_SimplifyPrune), &error));
					std::printf("[wholelodb] %s prune target %zu result %zu error %.6g\n", assets[a].name.c_str(), t, out.size() / 3, static_cast<double>(error));
					WriteLevel(dumpDir / (assets[a].guid + "__prune__" + std::to_string(out.size() / 3) + ".bin"), input, out);

					std::vector<uint32_t> shape(input.indices.size());
					float shapeError{ 0.0f };
					shape.resize(meshopt_simplify(shape.data(), input.indices.data(), input.indices.size(), input.vertices[0].position, input.vertices.size(),
						sizeof(StaticMeshVertex), t * 3, FLT_MAX, options, &shapeError));
					std::printf("[wholelodb] %s noattr target %zu result %zu error %.6g\n", assets[a].name.c_str(), t, shape.size() / 3, static_cast<double>(shapeError));
					WriteLevel(dumpDir / (assets[a].guid + "__noattr__" + std::to_string(shape.size() / 3) + ".bin"), input, shape);

					std::vector<uint32_t> regular(input.indices.size());
					float regularError{ 0.0f };
					regular.resize(meshopt_simplifyWithAttributes(regular.data(), input.indices.data(), input.indices.size(), input.vertices[0].position,
						input.vertices.size(), sizeof(StaticMeshVertex), input.vertices[0].normal, sizeof(StaticMeshVertex), weights, 5, nullptr, t * 3, FLT_MAX,
						options, &regularError));
					// 粗い側の段(目標が LOD0 の 1/16 以下)か、上の meshopt が目標の 1.1 倍より多く残した(届かなかった)段から先を sloppy にする
					// (§68: 4 資産とも全段で目標に届いたので「届かなかった段から」だけでは一度も切り替わらなかった)
					stalled = stalled || regular.size() / 3 > t + t / 10 || t * 16 <= lod0Triangles;
					if (stalled)
					{
						std::vector<uint32_t> sloppy(input.indices.size());
						float sloppyError{ 0.0f };
						sloppy.resize(meshopt_simplifySloppy(sloppy.data(), input.indices.data(), input.indices.size(), input.vertices[0].position, input.vertices.size(),
							sizeof(StaticMeshVertex), nullptr, t * 3, FLT_MAX, &sloppyError));
						std::printf("[wholelodb] %s sloppy target %zu result %zu error %.6g\n", assets[a].name.c_str(), t, sloppy.size() / 3, static_cast<double>(sloppyError));
						WriteLevel(dumpDir / (assets[a].guid + "__sloppy__" + std::to_string(sloppy.size() / 3) + ".bin"), input, sloppy);
					}
					else
					{
						WriteLevel(dumpDir / (assets[a].guid + "__sloppy__" + std::to_string(regular.size() / 3) + ".bin"), input, regular);
					}
				}
			}
			// (bH) Hoppe(1 回ずつ元から)。
			std::vector<Level> hoppeLevels{};
			{
				const HoppeSimplifySettings settings{ MeshletBuildOptions{}.hoppe };
				for (const size_t t : targets)
				{
					Level level{};
					level.mesh = input;
					std::vector<uint32_t> remap{ PositionRemap(level.mesh) };
					const HoppeSimplifyResult result{ SimplifyHoppe(level.mesh, remap, std::vector<unsigned char>{}, level.mesh.indices, settings, t * 3) };
					level.indices = result.indices;
					if (!hoppeLevels.empty() && level.indices.size() >= hoppeLevels.back().indices.size())
					{
						break;
					}
					hoppeLevels.push_back(std::move(level));
				}
			}
			// (c) 外のメッシュ(三角形の多い順に並べる)。
			std::vector<Level> externalLevels{};
			for (const std::filesystem::path& path : externalOf[assets[a].guid])
			{
				Level level{};
				if (LoadExternal(path, level))
				{
					externalLevels.push_back(std::move(level));
				}
				else
				{
					std::printf("[wholelod] %s: 外のメッシュを読めない %s\n", assets[a].name.c_str(), path.string().c_str());
				}
			}
			std::sort(externalLevels.begin(), externalLevels.end(), [](const Level& x, const Level& y) { return x.indices.size() > y.indices.size(); });
			if (!dumpDir.empty())
			{
				WriteLevel(dumpDir / (assets[a].guid + "__source__" + std::to_string(input.indices.size() / 3) + ".bin"), input, input.indices);
				for (const Level& level : meshoptLevels)
				{
					WriteLevel(dumpDir / (assets[a].guid + "__meshopt__" + std::to_string(level.indices.size() / 3) + ".bin"), input, level.indices);
				}
				for (const Level& level : hoppeLevels)
				{
					WriteLevel(dumpDir / (assets[a].guid + "__hoppe__" + std::to_string(level.indices.size() / 3) + ".bin"), level.mesh, level.indices);
				}
			}

			double sumA{ 0.0 };
			for (const double t : dagTriangles)
			{
				sumA += t;
			}
			double sumB{ 0.0 }, sumH{ 0.0 }, sumC{ 0.0 };
			uint32_t clampB{ 0 }, clampH{ 0 }, clampC{ 0 };
			evaluateLadder(meshoptLevels, "b", sumB, clampB);
			evaluateLadder(hoppeLevels, "bH", sumH, clampH);
			if (!externalLevels.empty())
			{
				evaluateLadder(externalLevels, "c", sumC, clampC);
			}
			// 外のメッシュの位置が Zen の資産と同じ空間か(境界の比較)。
			double boundsGap{ -1.0 };
			if (!externalLevels.empty())
			{
				float lo[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
				for (const StaticMeshVertex& v : externalLevels.front().mesh.vertices)
				{
					for (uint32_t k = 0; k < 3; ++k)
					{
						lo[k] = std::min(lo[k], v.position[k]);
						hi[k] = std::max(hi[k], v.position[k]);
					}
				}
				const double zlo[3]{ input.boundsMin.GetX(), input.boundsMin.GetY(), input.boundsMin.GetZ() };
				const double zhi[3]{ input.boundsMax.GetX(), input.boundsMax.GetY(), input.boundsMax.GetZ() };
				double extent{ 0.0 };
				boundsGap = 0.0;
				for (uint32_t k = 0; k < 3; ++k)
				{
					extent = std::max(extent, zhi[k] - zlo[k]);
					boundsGap = std::max({ boundsGap, std::abs(lo[k] - zlo[k]), std::abs(hi[k] - zhi[k]) });
				}
				boundsGap /= std::max(extent, 1.0e-9);
			}
			std::printf("[wholelod] %-28s LOD0 %8" PRIu64 " | (a) DAG %9.0f | (b) meshopt %9.0f(届かず %u)| (bH) Hoppe %9.0f(%u)| (c) 外 %9.0f(%u・段 %zu・境界のずれ %.3f)\n",
				assets[a].name.c_str(), lod0Triangles, sumA, sumB, clampB, sumH, clampH, sumC, clampC, externalLevels.size(), boundsGap);
			std::fflush(stdout);
			json << (a ? "," : "") << "{\"name\":\"" << assets[a].name << "\",\"guid\":\"" << assets[a].guid << "\",\"lod0\":" << lod0Triangles
				<< ",\"a\":" << sumA << ",\"b\":" << sumB << ",\"bH\":" << sumH << ",\"c\":" << sumC << ",\"clampB\":" << clampB << ",\"clampH\":" << clampH
				<< ",\"clampC\":" << clampC << ",\"externalLevels\":" << externalLevels.size() << ",\"boundsGap\":" << boundsGap << ",\"kinds\":[";
			for (uint32_t k = 0; k < static_cast<uint32_t>(cluster_audit::PartKind::Count); ++k)
			{
				json << (k ? "," : "") << kindTriangles[k];
			}
			json << "]}";
		}
		json << "]}\n";
	}
	// §71 項目 3 の (i) / (ii): cook の時点で求められる「報告した誤差 ÷ 形のずれ」を資産ごとに出す(資産ごとの誤差の係数の予測)。
	// 依頼 = Samples/Sandbox/Saved/MeshletErrorScaleRequest.txt の行「asset <GUID> auto <名前>」と「variant <ラベル> <変種の印 | ->」。
	// 変種ごとに元から DAG を作り、LOD0 でないクラスタ(lodError > 0)ごとに:
	//   形のずれ = クラスタの三角形の頂点と重心から LOD0 の面までの距離の最大(片側のハウスドルフ)
	//   法線のずれ = クラスタの三角形の面法線と、最も近い LOD0 の三角形の面法線の (1 − cos) の平均 × クラスタの球の半径(長さにそろえる)
	//   比 (i) = lodError ÷ 形のずれ、比 (ii) = lodError ÷ (形のずれ + 法線のずれ)
	// 資産・変種ごとに比の中央値を出す(形のずれが資産の大きさの 1e-6 未満のクラスタは除く)。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.DISABLED_ErrorScaleEstimate
	namespace error_scale_estimate
	{
		struct Tri
		{
			float a[3], b[3], c[3], n[3];
		};

		void Sub(const float* x, const float* y, float* o) { o[0] = x[0] - y[0]; o[1] = x[1] - y[1]; o[2] = x[2] - y[2]; }
		float Dot(const float* x, const float* y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; }

		// 点 p と三角形の最近点の距離の 2 乗(Ericson「Real-Time Collision Detection」5.1.5 の領域分け)。
		float PointTriangleDistanceSquared(const float* p, const Tri& t)
		{
			float ab[3], ac[3], ap[3];
			Sub(t.b, t.a, ab); Sub(t.c, t.a, ac); Sub(p, t.a, ap);
			const float d1{ Dot(ab, ap) }, d2{ Dot(ac, ap) };
			float q[3]{};
			if (d1 <= 0.0f && d2 <= 0.0f) { q[0] = t.a[0]; q[1] = t.a[1]; q[2] = t.a[2]; }
			else
			{
				float bp[3];
				Sub(p, t.b, bp);
				const float d3{ Dot(ab, bp) }, d4{ Dot(ac, bp) };
				float cp[3];
				Sub(p, t.c, cp);
				const float d5{ Dot(ab, cp) }, d6{ Dot(ac, cp) };
				const float vc{ d1 * d4 - d3 * d2 }, vb{ d5 * d2 - d1 * d6 }, va{ d3 * d6 - d5 * d4 };
				if (d3 >= 0.0f && d4 <= d3) { q[0] = t.b[0]; q[1] = t.b[1]; q[2] = t.b[2]; }
				else if (d6 >= 0.0f && d5 <= d6) { q[0] = t.c[0]; q[1] = t.c[1]; q[2] = t.c[2]; }
				else if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
				{
					const float v{ d1 / (d1 - d3) };
					for (uint32_t i = 0; i < 3; ++i) q[i] = t.a[i] + v * ab[i];
				}
				else if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
				{
					const float w{ d2 / (d2 - d6) };
					for (uint32_t i = 0; i < 3; ++i) q[i] = t.a[i] + w * ac[i];
				}
				else if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
				{
					const float w{ (d4 - d3) / ((d4 - d3) + (d5 - d6)) };
					for (uint32_t i = 0; i < 3; ++i) q[i] = t.b[i] + w * (t.c[i] - t.b[i]);
				}
				else
				{
					const float denom{ 1.0f / (va + vb + vc) };
					const float v{ vb * denom }, w{ vc * denom };
					for (uint32_t i = 0; i < 3; ++i) q[i] = t.a[i] + ab[i] * v + ac[i] * w;
				}
			}
			const float dx{ p[0] - q[0] }, dy{ p[1] - q[1] }, dz{ p[2] - q[2] };
			return dx * dx + dy * dy + dz * dz;
		}

		// LOD0 の三角形の一様格子(三角形の箱が触れるセルすべてに登録)。最近の三角形を、セルの輪を広げて探す。
		struct Grid
		{
			std::vector<Tri> tris{};
			float lo[3]{}, cell{ 1.0f };
			int32_t dims[3]{ 1, 1, 1 };
			std::vector<std::vector<uint32_t>> cells{};

			void Build(const RenderMeshData& mesh)
			{
				for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
				{
					Tri t{};
					for (uint32_t k = 0; k < 3; ++k)
					{
						t.a[k] = mesh.vertices[mesh.indices[i]].position[k];
						t.b[k] = mesh.vertices[mesh.indices[i + 1]].position[k];
						t.c[k] = mesh.vertices[mesh.indices[i + 2]].position[k];
					}
					float e1[3], e2[3];
					Sub(t.b, t.a, e1); Sub(t.c, t.a, e2);
					t.n[0] = e1[1] * e2[2] - e1[2] * e2[1]; t.n[1] = e1[2] * e2[0] - e1[0] * e2[2]; t.n[2] = e1[0] * e2[1] - e1[1] * e2[0];
					const float len{ std::sqrt(Dot(t.n, t.n)) };
					if (len > 0.0f) { t.n[0] /= len; t.n[1] /= len; t.n[2] /= len; }
					tris.push_back(t);
				}
				float hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
				lo[0] = lo[1] = lo[2] = FLT_MAX;
				for (const Tri& t : tris)
				{
					for (const float* v : { t.a, t.b, t.c })
					{
						for (uint32_t k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], v[k]); hi[k] = std::max(hi[k], v[k]); }
					}
				}
				const float ext{ std::max({ hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], 1.0e-6f }) };
				const double target{ std::cbrt(static_cast<double>(tris.size()) / 2.0) };
				cell = ext / static_cast<float>(std::max(1.0, target));
				for (uint32_t k = 0; k < 3; ++k) dims[k] = std::max(1, static_cast<int32_t>(std::ceil((hi[k] - lo[k]) / cell)) + 1);
				cells.assign(static_cast<size_t>(dims[0]) * dims[1] * dims[2], {});
				for (uint32_t i = 0; i < tris.size(); ++i)
				{
					const Tri& t{ tris[i] };
					int32_t c0[3], c1[3];
					for (uint32_t k = 0; k < 3; ++k)
					{
						const float mn{ std::min({ t.a[k], t.b[k], t.c[k] }) }, mx{ std::max({ t.a[k], t.b[k], t.c[k] }) };
						c0[k] = Clamp(static_cast<int32_t>((mn - lo[k]) / cell), k);
						c1[k] = Clamp(static_cast<int32_t>((mx - lo[k]) / cell), k);
					}
					for (int32_t x = c0[0]; x <= c1[0]; ++x)
						for (int32_t y = c0[1]; y <= c1[1]; ++y)
							for (int32_t z = c0[2]; z <= c1[2]; ++z)
								cells[(static_cast<size_t>(z) * dims[1] + y) * dims[0] + x].push_back(i);
				}
			}
			int32_t Clamp(const int32_t v, const uint32_t k) const { return std::min(std::max(v, 0), dims[k] - 1); }

			// 最近の三角形(距離の 2 乗と番号)。
			std::pair<float, uint32_t> Nearest(const float* p) const
			{
				int32_t c[3];
				for (uint32_t k = 0; k < 3; ++k) c[k] = Clamp(static_cast<int32_t>((p[k] - lo[k]) / cell), k);
				float best{ FLT_MAX };
				uint32_t bestIndex{ 0 };
				const int32_t maxRing{ std::max({ dims[0], dims[1], dims[2] }) };
				for (int32_t ring = 0; ring <= maxRing; ++ring)
				{
					for (int32_t x = c[0] - ring; x <= c[0] + ring; ++x)
						for (int32_t y = c[1] - ring; y <= c[1] + ring; ++y)
							for (int32_t z = c[2] - ring; z <= c[2] + ring; ++z)
							{
								if (std::max({ std::abs(x - c[0]), std::abs(y - c[1]), std::abs(z - c[2]) }) != ring) continue;
								if (x < 0 || y < 0 || z < 0 || x >= dims[0] || y >= dims[1] || z >= dims[2]) continue;
								for (const uint32_t i : cells[(static_cast<size_t>(z) * dims[1] + y) * dims[0] + x])
								{
									const float d{ PointTriangleDistanceSquared(p, tris[i]) };
									if (d < best) { best = d; bestIndex = i; }
								}
							}
					// 輪の外側のセルまでの距離 = ring × cell。それより近い候補があれば終わり。
					if (best < FLT_MAX && std::sqrt(best) <= static_cast<float>(ring) * cell) break;
				}
				return { best, bestIndex };
			}
		};
	}

	TEST(MeshletProxyMetric, DISABLED_ErrorScaleEstimate)
	{
		using namespace error_scale_estimate;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletErrorScaleRequest.txt" };
		ASSERT_TRUE(request) << "MeshletErrorScaleRequest.txt が無い";
		std::vector<std::pair<std::string, std::string>> assets{}, variants{};
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream fields{ line };
			std::string kind{}, a{}, b{}, c{};
			if (!(fields >> kind)) continue;
			if (kind == "asset" && (fields >> a >> b >> c)) assets.emplace_back(a, c);
			else if (kind == "variant" && (fields >> a >> b)) variants.emplace_back(a, b);
		}
		ASSERT_FALSE(assets.empty());
		ASSERT_FALSE(variants.empty());
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::ofstream json{ savedDir / "MeshletErrorScaleEstimate.json" };
		json << "[";
		for (size_t ai = 0; ai < assets.size(); ++ai)
		{
			const auto source{ sources.find(assets[ai].first) };
			ASSERT_NE(source, sources.end()) << assets[ai].first;
			RenderMeshData input{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(source->second, input)) << assets[ai].second;
			Grid grid{};
			grid.Build(input);
			float diag{ 0.0f };
			{
				const float dx{ input.boundsMax.GetX() - input.boundsMin.GetX() }, dy{ input.boundsMax.GetY() - input.boundsMin.GetY() },
					dz{ input.boundsMax.GetZ() - input.boundsMin.GetZ() };
				diag = std::sqrt(dx * dx + dy * dy + dz * dz);
			}
			json << (ai ? "," : "") << "{\"guid\":\"" << assets[ai].first << "\",\"name\":\"" << assets[ai].second << "\",\"variants\":{";
			for (size_t vi = 0; vi < variants.size(); ++vi)
			{
				MeshletBuildOptions options{};
				ASSERT_TRUE(ApplyMeshletBuildVariant(options, variants[vi].second == "-" ? std::string_view{} : std::string_view{ variants[vi].second }));
				RenderMeshData mesh{ input };
				BuildMeshlets(mesh, options);
				std::vector<double> ratioShape{}, ratioNormal{}, ratioCover{};
				// §72 (iv): 輪郭の変化の項。LOD0 の三角形の重心の点の格子(クラスタの球の内側 = 半径 × 0.5 の点を引く)。
				std::vector<std::array<float, 3>> lod0Points{};
				lod0Points.reserve(grid.tris.size());
				for (const Tri& t : grid.tris)
				{
					lod0Points.push_back({ (t.a[0] + t.b[0] + t.c[0]) / 3.0f, (t.a[1] + t.b[1] + t.c[1]) / 3.0f, (t.a[2] + t.b[2] + t.c[2]) / 3.0f });
				}
				std::vector<std::vector<uint32_t>> pointCells(static_cast<size_t>(grid.dims[0]) * grid.dims[1] * grid.dims[2]);
				for (uint32_t i = 0; i < lod0Points.size(); ++i)
				{
					int32_t c[3];
					for (uint32_t k = 0; k < 3; ++k) c[k] = grid.Clamp(static_cast<int32_t>((lod0Points[i][k] - grid.lo[k]) / grid.cell), k);
					pointCells[(static_cast<size_t>(c[2]) * grid.dims[1] + c[1]) * grid.dims[0] + c[0]].push_back(i);
				}

				for (size_t m = 0; m < mesh.meshlets.size() && m < mesh.meshletCullInfo.size(); ++m)
				{
					const float lodError{ mesh.meshletCullInfo[m].lodError };
					if (!(lodError > 0.0f) || lodError >= FLT_MAX) continue;
					const StaticMeshMeshlet& h{ mesh.meshlets[m] };
					const uint32_t triCount{ (h.counts >> 8) & 0xFFu };
					float shape{ 0.0f };
					double normalSum{ 0.0 };
					std::vector<Tri> clusterTris{};
					for (uint32_t t = 0; t < triCount; ++t)
					{
						const uint32_t packed{ mesh.meshletTriangles[h.triangleOffset + t] };
						const uint32_t local[3]{ packed & 0xFFu, (packed >> 8) & 0xFFu, (packed >> 16) & 0xFFu };
						float v[3][3];
						for (uint32_t k = 0; k < 3; ++k)
						{
							const StaticMeshVertex& vx{ mesh.vertices[mesh.meshletVertices[h.vertexOffset + local[k]]] };
							v[k][0] = vx.position[0]; v[k][1] = vx.position[1]; v[k][2] = vx.position[2];
						}
						const float centroid[3]{ (v[0][0] + v[1][0] + v[2][0]) / 3.0f, (v[0][1] + v[1][1] + v[2][1]) / 3.0f, (v[0][2] + v[1][2] + v[2][2]) / 3.0f };
						{
							Tri ct{};
							for (uint32_t k = 0; k < 3; ++k) { ct.a[k] = v[0][k]; ct.b[k] = v[1][k]; ct.c[k] = v[2][k]; }
							clusterTris.push_back(ct);
						}
						const float* const samples[4]{ v[0], v[1], v[2], centroid };
						for (const float* p : samples)
						{
							shape = std::max(shape, std::sqrt(grid.Nearest(p).first));
						}
						float e1[3], e2[3], n[3];
						Sub(v[1], v[0], e1); Sub(v[2], v[0], e2);
						n[0] = e1[1] * e2[2] - e1[2] * e2[1]; n[1] = e1[2] * e2[0] - e1[0] * e2[2]; n[2] = e1[0] * e2[1] - e1[1] * e2[0];
						const float len{ std::sqrt(Dot(n, n)) };
						if (len > 0.0f)
						{
							n[0] /= len; n[1] /= len; n[2] /= len;
							const Tri& nearest{ grid.tris[grid.Nearest(centroid).second] };
							normalSum += 1.0 - std::clamp(static_cast<double>(Dot(n, nearest.n)), -1.0, 1.0);
						}
					}
					if (shape < 1.0e-6f * diag || triCount == 0) continue;
					const double normalTerm{ normalSum / triCount * static_cast<double>(h.radius) };
					ratioShape.push_back(static_cast<double>(lodError) / shape);
					ratioNormal.push_back(static_cast<double>(lodError) / (shape + normalTerm));
					// (iv): クラスタの球の内側(半径 × 0.5)の LOD0 の点から、このクラスタの面までの距離の最大(細い部分が消えた・輪郭が縮んだ分)。
					float back{ 0.0f };
					{
						const float rr{ 0.5f * h.radius };
						int32_t c0[3], c1[3];
						for (uint32_t k = 0; k < 3; ++k)
						{
							c0[k] = grid.Clamp(static_cast<int32_t>((h.center[k] - rr - grid.lo[k]) / grid.cell), k);
							c1[k] = grid.Clamp(static_cast<int32_t>((h.center[k] + rr - grid.lo[k]) / grid.cell), k);
						}
						for (int32_t x = c0[0]; x <= c1[0]; ++x)
							for (int32_t y = c0[1]; y <= c1[1]; ++y)
								for (int32_t z = c0[2]; z <= c1[2]; ++z)
									for (const uint32_t i : pointCells[(static_cast<size_t>(z) * grid.dims[1] + y) * grid.dims[0] + x])
									{
										const std::array<float, 3>& q{ lod0Points[i] };
										const float dx{ q[0] - h.center[0] }, dy{ q[1] - h.center[1] }, dz{ q[2] - h.center[2] };
										if (dx * dx + dy * dy + dz * dz > rr * rr) continue;
										float best{ FLT_MAX };
										for (const Tri& ct : clusterTris)
										{
											best = std::min(best, PointTriangleDistanceSquared(q.data(), ct));
										}
										back = std::max(back, std::sqrt(best));
									}
					}
					ratioCover.push_back(static_cast<double>(lodError) / std::max(shape, back));

				}
				const auto median = [](std::vector<double> x) { if (x.empty()) return 0.0; std::sort(x.begin(), x.end()); return x[x.size() / 2]; };
				const double mi{ median(ratioShape) }, mii{ median(ratioNormal) };
				// §72: 比の分位(高い側 = 誤差を形のずれより大きく報告したクラスタ)。
				const auto quantile = [](std::vector<double> x, const double q) { if (x.empty()) return 0.0; std::sort(x.begin(), x.end());
					return x[std::min(x.size() - 1, static_cast<size_t>(q * static_cast<double>(x.size())))]; };
				const double p90{ quantile(ratioShape, 0.9) }, p99{ quantile(ratioShape, 0.99) }, pmax{ quantile(ratioShape, 1.0) };
				const double cover50{ quantile(ratioCover, 0.5) }, cover90{ quantile(ratioCover, 0.9) };
				std::printf("[errscale] %s %s clusters %zu ratio(i) %.6g ratio(ii) %.6g p90 %.6g p99 %.6g max %.6g cover50 %.6g cover90 %.6g\n", assets[ai].second.c_str(),
					variants[vi].first.c_str(), ratioShape.size(), mi, mii, p90, p99, pmax, cover50, cover90);
				json << (vi ? "," : "") << "\"" << variants[vi].first << "\":{\"clusters\":" << ratioShape.size() << ",\"i\":" << mi << ",\"ii\":" << mii
					<< ",\"p90\":" << p90 << ",\"p99\":" << p99 << ",\"max\":" << pmax << ",\"cover50\":" << cover50 << ",\"cover90\":" << cover90 << "}";
			}
			json << "}}";
			std::fflush(stdout);
		}
		json << "]\n";
	}

	// ---------------------------------------------------------------------------------------------------------------------------------------
	// §82.1 粗い段の誤差が大きい理由の分解(合否なし・opt-in)。資産ごとに既定で cook し、DAG の段 L の切り口(作られた段 ≤ L < 親の段)について、
	// 三角形の数・段の誤差(メッシュの半径に対する割合。既定 / 印 E = LOD0 との標本距離の最大 / 印 E+QM = その平均)・元の形(LOD0)からの両方向の
	// 標本距離(最大・平均・P99)・大きくずれた標本の場所(小さな部品 / 開いた縁 / 材質の境 / UV の継ぎ目 / 法線の継ぎ目 / 面)を出し、
	// 根と根の 1〜2 段下を半径 10 px / 40 px で元の形と並べて描く(Samples/Sandbox/Saved/MeshletLevelError/)。
	// 依頼: Samples/Sandbox/Saved/MeshletLevelErrorRequest.txt の行 `asset <Assets からの相対パス> <名前>`(# から行末は注釈)。
	// 動かす: Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.DISABLED_LevelErrorBreakdown
	namespace level_error
	{
		using error_scale_estimate::Grid;

		// 段 L の切り口: 作られた段(生成したグループの段 + 1。LOD0 = 0)≤ L < 親の段(属するグループの段 + 1。根 = 無限)。
		[[nodiscard]] uint32_t CreatedLevelOf(const RenderMeshData& mesh, const uint32_t m)
		{
			const uint32_t g{ m < mesh.meshletChildGroup.size() ? mesh.meshletChildGroup[m] : kNoMeshletDagGroup };
			return g == kNoMeshletDagGroup ? 0u : mesh.dagGroups[g].level + 1u;
		}
		[[nodiscard]] uint32_t ParentLevelOf(const RenderMeshData& mesh, const uint32_t m)
		{
			const uint32_t g{ m < mesh.meshletGroup.size() ? mesh.meshletGroup[m] : kNoMeshletDagGroup };
			return g == kNoMeshletDagGroup ? UINT32_MAX : mesh.dagGroups[g].level + 1u;
		}

		struct Cut final
		{
			std::vector<uint32_t> clusters{};
			std::vector<uint32_t> triangles{}; // グローバル頂点 index × 3
			std::vector<uint32_t> slots{};
		};

		[[nodiscard]] Cut CutAtLevel(const RenderMeshData& mesh, const uint32_t level)
		{
			Cut cut{};
			for (uint32_t m = 0; m < static_cast<uint32_t>(mesh.meshlets.size()); ++m)
			{
				if (CreatedLevelOf(mesh, m) <= level && level < ParentLevelOf(mesh, m))
				{
					cut.clusters.push_back(m);
					cluster_audit::AppendCluster(mesh, m, cut.triangles, cut.slots);
				}
			}
			return cut;
		}

		[[nodiscard]] Grid GridOf(const RenderMeshData& mesh, const std::vector<uint32_t>& triangles)
		{
			RenderMeshData temp{};
			temp.vertices = mesh.vertices;
			temp.indices = triangles;
			Grid grid{};
			grid.Build(temp);
			return grid;
		}

		// 場所の分類(LOD0 の三角形ごと)。優先: 小さな部品 > 開いた縁 > 材質の境 > UV の継ぎ目 > 法線の継ぎ目 > 面。
		enum Place : uint32_t { kSmallPart = 0, kBorder, kMaterial, kUvSeam, kNormalSeam, kSurface, kPlaceCount };
		constexpr const char* kPlaceNames[kPlaceCount]{ "small_part", "open_border", "material_border", "uv_seam", "normal_seam", "surface" };

		[[nodiscard]] std::vector<uint32_t> ClassifyLod0(const RenderMeshData& mesh, const Cut& lod0, const double meshRadius)
		{
			const size_t vertexCount{ mesh.vertices.size() };
			std::vector<uint32_t> remap(vertexCount);
			meshopt_generatePositionRemap(remap.data(), &mesh.vertices[0].position[0], vertexCount, sizeof(StaticMeshVertex));
			const size_t triangleCount{ lod0.triangles.size() / 3 };
			// 開いた縁(位置で溶接した辺を 1 枚だけが使う)
			std::map<uint64_t, uint32_t> edgeUse{};
			for (size_t t = 0; t < triangleCount; ++t)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t a{ remap[lod0.triangles[t * 3 + k]] };
					const uint32_t b{ remap[lod0.triangles[t * 3 + (k + 1) % 3]] };
					++edgeUse[(uint64_t{ std::min(a, b) } << 32) | std::max(a, b)];
				}
			}
			// 位置ごとの材質の枠・UV・法線の違い
			std::map<uint32_t, std::vector<uint32_t>> wedges{};
			std::map<uint32_t, uint32_t> firstSlot{};
			std::vector<uint8_t> materialBorder(vertexCount, 0);
			for (size_t t = 0; t < triangleCount; ++t)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t v{ lod0.triangles[t * 3 + k] };
					wedges[remap[v]].push_back(v);
					const auto found{ firstSlot.find(remap[v]) };
					if (found == firstSlot.end())
					{
						firstSlot[remap[v]] = lod0.slots[t];
					}
					else if (found->second != lod0.slots[t])
					{
						materialBorder[remap[v]] = 1;
					}
				}
			}
			std::vector<uint8_t> uvSeam(vertexCount, 0), normalSeam(vertexCount, 0);
			for (const auto& [position, list] : wedges)
			{
				const StaticMeshVertex& a{ mesh.vertices[list.front()] };
				for (const uint32_t v : list)
				{
					const StaticMeshVertex& b{ mesh.vertices[v] };
					if (std::abs(a.uv[0] - b.uv[0]) > 1.0e-5f || std::abs(a.uv[1] - b.uv[1]) > 1.0e-5f)
					{
						uvSeam[position] = 1;
					}
					const float d{ a.normal[0] * b.normal[0] + a.normal[1] * b.normal[1] + a.normal[2] * b.normal[2] };
					if (d < 0.9998f) // 約 1.1°
					{
						normalSeam[position] = 1;
					}
				}
			}
			// 位置でつながった部品(union-find)と、その箱の対角
			std::vector<uint32_t> parent(vertexCount);
			for (uint32_t i = 0; i < vertexCount; ++i)
			{
				parent[i] = i;
			}
			const auto find = [&](uint32_t x)
			{
				while (parent[x] != x)
				{
					parent[x] = parent[parent[x]];
					x = parent[x];
				}
				return x;
			};
			for (size_t t = 0; t < triangleCount; ++t)
			{
				const uint32_t a{ find(remap[lod0.triangles[t * 3]]) };
				for (uint32_t k = 1; k < 3; ++k)
				{
					const uint32_t b{ find(remap[lod0.triangles[t * 3 + k]]) };
					if (a != b)
					{
						parent[b] = a;
					}
				}
			}
			std::map<uint32_t, std::array<float, 6>> boxes{};
			for (size_t t = 0; t < triangleCount * 3; ++t)
			{
				const uint32_t root{ find(remap[lod0.triangles[t]]) };
				const float* p{ mesh.vertices[lod0.triangles[t]].position };
				auto [it, inserted] = boxes.try_emplace(root, std::array<float, 6>{ p[0], p[1], p[2], p[0], p[1], p[2] });
				for (uint32_t k = 0; k < 3; ++k)
				{
					it->second[k] = std::min(it->second[k], p[k]);
					it->second[3 + k] = std::max(it->second[3 + k], p[k]);
				}
			}
			std::vector<uint32_t> place(triangleCount, kSurface);
			for (size_t t = 0; t < triangleCount; ++t)
			{
				const std::array<float, 6>& box{ boxes[find(remap[lod0.triangles[t * 3]])] };
				const double diagonal{ std::sqrt(double(box[3] - box[0]) * (box[3] - box[0]) + double(box[4] - box[1]) * (box[4] - box[1])
					+ double(box[5] - box[2]) * (box[5] - box[2])) };
				bool border{ false }, material{ false }, uv{ false }, normal{ false };
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t a{ remap[lod0.triangles[t * 3 + k]] };
					const uint32_t b{ remap[lod0.triangles[t * 3 + (k + 1) % 3]] };
					border = border || edgeUse[(uint64_t{ std::min(a, b) } << 32) | std::max(a, b)] == 1;
					material = material || materialBorder[a] != 0;
					uv = uv || uvSeam[a] != 0;
					normal = normal || normalSeam[a] != 0;
				}
				place[t] = diagonal < 0.1 * 2.0 * meshRadius ? kSmallPart
					: (border ? kBorder : (material ? kMaterial : (uv ? kUvSeam : (normal ? kNormalSeam : kSurface))));
			}
			return place;
		}

		struct Directed final
		{
			double max{ 0.0 };
			double mean{ 0.0 };
			double p99{ 0.0 };
			std::array<double, kPlaceCount> topShare{}; // 最大の半分以上の標本の場所の割合
			uint32_t maxPlace{ kSurface };
			std::array<double, 3> maxAt{};
		};

		// from の三角形の標本点(頂点・辺の中点・重心)から to の面への距離。place = 標本の場所(fromIsLod0 なら from の三角形、そうでなければ
		// 最近の LOD0 の三角形の分類。to が LOD0 のとき)。
		[[nodiscard]] Directed Measure(const RenderMeshData& mesh, const std::vector<uint32_t>& from, const Grid& to, const std::vector<uint32_t>& lod0Place,
			const bool fromIsLod0)
		{
			std::vector<float> distances{};
			std::vector<uint32_t> places{};
			std::vector<std::array<float, 3>> points{};
			constexpr float kThird{ 1.0f / 3.0f };
			constexpr float kWeights[7][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0.5f, 0.5f, 0 }, { 0, 0.5f, 0.5f }, { 0.5f, 0, 0.5f }, { kThird, kThird, kThird } };
			for (size_t t = 0; t + 2 < from.size(); t += 3)
			{
				const float* a{ mesh.vertices[from[t]].position };
				const float* b{ mesh.vertices[from[t + 1]].position };
				const float* c{ mesh.vertices[from[t + 2]].position };
				for (const auto& w : kWeights)
				{
					const float p[3]{ a[0] * w[0] + b[0] * w[1] + c[0] * w[2], a[1] * w[0] + b[1] * w[1] + c[1] * w[2], a[2] * w[0] + b[2] * w[1] + c[2] * w[2] };
					const auto [d2, nearest] = to.Nearest(p);
					distances.push_back(std::sqrt(d2));
					places.push_back(fromIsLod0 ? lod0Place[t / 3] : lod0Place[nearest]);
					points.push_back({ p[0], p[1], p[2] });
				}
			}
			Directed out{};
			if (distances.empty())
			{
				return out;
			}
			size_t argmax{ 0 };
			double sum{ 0.0 };
			for (size_t i = 0; i < distances.size(); ++i)
			{
				sum += distances[i];
				if (distances[i] > distances[argmax])
				{
					argmax = i;
				}
			}
			out.max = distances[argmax];
			out.mean = sum / static_cast<double>(distances.size());
			out.maxPlace = places[argmax];
			out.maxAt = { points[argmax][0], points[argmax][1], points[argmax][2] };
			std::vector<float> sorted{ distances };
			std::sort(sorted.begin(), sorted.end());
			out.p99 = sorted[std::min(sorted.size() - 1, static_cast<size_t>(0.99 * static_cast<double>(sorted.size())))];
			uint32_t top{ 0 };
			for (size_t i = 0; i < distances.size(); ++i)
			{
				if (distances[i] >= 0.5 * out.max && out.max > 0.0)
				{
					out.topShare[places[i]] += 1.0;
					++top;
				}
			}
			for (double& s : out.topShare)
			{
				s = top > 0 ? s / top : 0.0;
			}
			return out;
		}

		void WritePng(const std::vector<uint8_t>& rgba, const uint32_t width, const uint32_t height, const std::filesystem::path& path)
		{
			std::vector<uint8_t> encoded{};
			// presubmit-allow(cpp-no-plain-int): stb_image_write のコールバックの型(int)に合わせる
			const auto append{ [](void* context, void* data, int size) {
				auto* buffer{ static_cast<std::vector<uint8_t>*>(context) };
				const auto* bytes{ static_cast<const uint8_t*>(data) };
				buffer->insert(buffer->end(), bytes, bytes + size);
			} };
			// presubmit-allow(cpp-no-plain-int): stb_image_write の引数の型(int)に合わせる
			if (stbi_write_png_to_func(append, &encoded, static_cast<int>(width), static_cast<int>(height), 4, rgba.data(), static_cast<int>(width * 4)) == 0)
			{
				ADD_FAILURE() << "PNG エンコードに失敗: " << path.string();
				return;
			}
			std::ofstream out{ path, std::ios::binary };
			out.write(reinterpret_cast<const char*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
		}

		// 法線の画像を scale 倍に拡大して (ox, oy) に貼る。diffWith(非 null)= 差の画像(diff32 = 赤、diff8 = 黄、同じ = 暗い灰)。
		void Blit(std::vector<uint8_t>& canvas, const uint32_t canvasWidth, const NormalImage& image, const uint32_t ox, const uint32_t oy,
			const uint32_t scale, const NormalImage* diffWith)
		{
			for (uint32_t y = 0; y < image.height * scale; ++y)
			{
				for (uint32_t x = 0; x < image.width * scale; ++x)
				{
					const size_t pixel{ size_t{ y / scale } * image.width + x / scale };
					std::array<uint8_t, 3> color{ image.normal[pixel] };
					if (diffWith != nullptr)
					{
						uint32_t d{ 0 };
						for (uint32_t c = 0; c < 3; ++c)
						{
							d = std::max<uint32_t>(d, static_cast<uint32_t>(std::abs(int32_t{ image.normal[pixel][c] } - int32_t{ diffWith->normal[pixel][c] })));
						}
						color = d > 32 ? std::array<uint8_t, 3>{ 255, 0, 0 } : (d > 8 ? std::array<uint8_t, 3>{ 255, 220, 0 } : std::array<uint8_t, 3>{ 40, 40, 40 });
					}
					uint8_t* out{ &canvas[(size_t{ oy + y } * canvasWidth + ox + x) * 4] };
					out[0] = color[0];
					out[1] = color[1];
					out[2] = color[2];
					out[3] = 255;
				}
			}
		}

		[[nodiscard]] double MeanLodErrorOf(const RenderMeshData& mesh, const std::vector<uint32_t>& clusters, const bool max)
		{
			double sum{ 0.0 }, best{ 0.0 };
			for (const uint32_t m : clusters)
			{
				sum += mesh.meshletCullInfo[m].lodError;
				best = std::max(best, static_cast<double>(mesh.meshletCullInfo[m].lodError));
			}
			return max ? best : (clusters.empty() ? 0.0 : sum / static_cast<double>(clusters.size()));
		}
	}

	TEST(MeshletProxyMetric, DISABLED_LevelErrorBreakdown)
	{
		using namespace level_error;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path projectDir{ cookedDir.parent_path().parent_path() };
		const std::filesystem::path savedDir{ projectDir / "Saved" };
		std::ifstream request{ savedDir / "MeshletLevelErrorRequest.txt" };
		ASSERT_TRUE(request) << "MeshletLevelErrorRequest.txt が無い";
		std::vector<std::pair<std::string, std::string>> assets{};
		std::string line{};
		while (std::getline(request, line))
		{
			line = line.substr(0, line.find('#'));
			std::istringstream in{ line };
			std::string kind{}, path{}, name{};
			if (in >> kind >> path >> name && kind == "asset")
			{
				assets.emplace_back(path, name);
			}
		}
		ASSERT_FALSE(assets.empty());
		const std::filesystem::path outDir{ savedDir / "MeshletLevelError" };
		std::filesystem::create_directories(outDir);
		std::ofstream json{ outDir / "levels.json" };
		json << "[";
		const double lodScale{ 0.5 * kScreenHeight / std::tan(static_cast<double>(Math::DegreesToRadians(static_cast<float>(0.5 * kFovYDegrees)))) };
		for (size_t ai = 0; ai < assets.size(); ++ai)
		{
			RenderMeshData source{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(projectDir / "Assets" / assets[ai].first, source)) << assets[ai].first;
			RenderMeshData mesh{ source };
			BuildMeshlets(mesh, MeshletBuildOptions{});
			// 同じ DAG で誤差だけ違う 2 つ(E = LOD0 との標本距離の最大、E+QM = 平均)。E+QM は試作の印(MeshletCookQuality.md §82.2)で、
			// cook に無ければその列は -1(印が無いことを黙って 0 にしない)。
			std::array<RenderMeshData, 2> alt{ source, source };
			std::array<bool, 2> altBuilt{ false, false };
			for (uint32_t i = 0; i < 2; ++i)
			{
				MeshletBuildOptions options{};
				const bool known{ ApplyMeshletBuildVariant(options, i == 0 ? "E" : "E+QM") };
				if (i == 0)
				{
					ASSERT_TRUE(known) << "印 E が無い";
				}
				else if (!known)
				{
					std::printf("[levelerr] 印 E+QM が cook に無いので平均の列は -1\n");
					continue;
				}
				BuildMeshlets(alt[i], options);
				ASSERT_EQ(alt[i].meshlets.size(), mesh.meshlets.size()) << "誤差の測り方で DAG が変わった";
				altBuilt[i] = true;
			}
			const std::array<double, 3> center{ 0.5 * (mesh.boundsMin.GetX() + mesh.boundsMax.GetX()), 0.5 * (mesh.boundsMin.GetY() + mesh.boundsMax.GetY()),
				0.5 * (mesh.boundsMin.GetZ() + mesh.boundsMax.GetZ()) };
			const std::array<double, 3> extent{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX(), mesh.boundsMax.GetY() - mesh.boundsMin.GetY(),
				mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
			const double radius{ 0.5 * std::sqrt(Dot(extent, extent)) };
			uint32_t maxLevel{ 0 };
			for (uint32_t m = 0; m < static_cast<uint32_t>(mesh.meshlets.size()); ++m)
			{
				maxLevel = std::max(maxLevel, CreatedLevelOf(mesh, m));
			}
			const Cut lod0{ CutAtLevel(mesh, 0) };
			const std::vector<uint32_t> lod0Place{ ClassifyLod0(mesh, lod0, radius) };
			const Grid lod0Grid{ GridOf(mesh, lod0.triangles) };
			std::printf("[levelerr] %s R %.4f m LOD0 %zu tris levels 0..%u\n", assets[ai].second.c_str(), radius, lod0.triangles.size() / 3, maxLevel);
			json << (ai ? "," : "") << "{\"name\":\"" << assets[ai].second << "\",\"radius\":" << radius << ",\"levels\":[";
			std::vector<Cut> cuts{};
			for (uint32_t level = 0; level <= maxLevel; ++level)
			{
				cuts.push_back(CutAtLevel(mesh, level));
				const Cut& cut{ cuts.back() };
				const Grid cutGrid{ GridOf(mesh, cut.triangles) };
				const Directed fromLod0{ Measure(mesh, lod0.triangles, cutGrid, lod0Place, true) };
				const Directed toLod0{ Measure(mesh, cut.triangles, lod0Grid, lod0Place, false) };
				const double errMax{ MeanLodErrorOf(mesh, cut.clusters, true) / radius };
				const double errMean{ MeanLodErrorOf(mesh, cut.clusters, false) / radius };
				const double eMax{ MeanLodErrorOf(alt[0], cut.clusters, true) / radius };
				const double qmMax{ altBuilt[1] ? MeanLodErrorOf(alt[1], cut.clusters, true) / radius : -1.0 };
				std::printf("[levelerr] %s L%u clusters %zu tris %zu | err(default) max %.4f mean %.4f | E max %.4f | E+QM max %.4f | "
					"LOD0->cut max %.4f mean %.5f p99 %.4f (%s) | cut->LOD0 max %.4f mean %.5f p99 %.4f (%s)\n",
					assets[ai].second.c_str(), level, cut.clusters.size(), cut.triangles.size() / 3, errMax, errMean, eMax, qmMax,
					fromLod0.max / radius, fromLod0.mean / radius, fromLod0.p99 / radius, kPlaceNames[fromLod0.maxPlace],
					toLod0.max / radius, toLod0.mean / radius, toLod0.p99 / radius, kPlaceNames[toLod0.maxPlace]);
				json << (level ? "," : "") << "{\"level\":" << level << ",\"clusters\":" << cut.clusters.size() << ",\"tris\":" << cut.triangles.size() / 3
					<< ",\"errMax\":" << errMax << ",\"errMean\":" << errMean << ",\"eMax\":" << eMax << ",\"qmMax\":" << qmMax
					<< ",\"fromLod0\":{\"max\":" << fromLod0.max / radius << ",\"mean\":" << fromLod0.mean / radius << ",\"p99\":" << fromLod0.p99 / radius
					<< ",\"maxPlace\":\"" << kPlaceNames[fromLod0.maxPlace] << "\",\"maxAt\":[" << fromLod0.maxAt[0] << "," << fromLod0.maxAt[1] << "," << fromLod0.maxAt[2]
					<< "],\"top\":{";
				for (uint32_t p = 0; p < kPlaceCount; ++p)
				{
					json << (p ? "," : "") << "\"" << kPlaceNames[p] << "\":" << fromLod0.topShare[p];
				}
				json << "}},\"toLod0\":{\"max\":" << toLod0.max / radius << ",\"mean\":" << toLod0.mean / radius << ",\"p99\":" << toLod0.p99 / radius
					<< ",\"maxPlace\":\"" << kPlaceNames[toLod0.maxPlace] << "\",\"top\":{";
				for (uint32_t p = 0; p < kPlaceCount; ++p)
				{
					json << (p ? "," : "") << "\"" << kPlaceNames[p] << "\":" << toLod0.topShare[p];
				}
				json << "}}}";
				std::fflush(stdout);
			}
			json << "],\"images\":[";
			// 画像: 根・根の 1 段下・2 段下と、実行時の T 0.8 の切り口を、半径 10 / 40 px で LOD0 と並べる(+X 側から -X を見る。上 = +Y)。
			bool firstImage{ true };
			for (const double pixels : { 10.0, 40.0 })
			{
				const double distance{ radius * lodScale / pixels };
				const ProxyCamera camera{ CameraLookingAt(center, { center[0] + distance, center[1], center[2] }, lodScale) };
				NormalImage reference{ MakeImage(mesh, camera) };
				Rasterize(mesh, lod0.triangles, camera, reference);
				struct Row final
				{
					std::string label{};
					std::vector<uint32_t> triangles{};
				};
				std::vector<Row> rows{};
				for (uint32_t back = 0; back < 3 && back <= maxLevel; ++back)
				{
					rows.push_back({ "L" + std::to_string(maxLevel - back), cuts[maxLevel - back].triangles });
				}
				rows.push_back({ "T0.8", CutTriangles(mesh, camera, kBaseThreshold) });
				const uint32_t scale{ std::max(1u, 240u / std::max(reference.height, 1u)) };
				const uint32_t cellW{ reference.width * scale }, cellH{ reference.height * scale }, gap{ 4 };
				const uint32_t canvasW{ cellW * 3 + gap * 2 }, canvasH{ static_cast<uint32_t>(rows.size()) * (cellH + gap) };
				std::vector<uint8_t> canvas(size_t{ canvasW } * canvasH * 4, 255);
				for (size_t r = 0; r < rows.size(); ++r)
				{
					NormalImage image{ MakeImage(mesh, camera) };
					Rasterize(mesh, rows[r].triangles, camera, image);
					const ImageDiff diff{ Compare(reference, image) };
					uint64_t covered{ 0 }, silhouette{ 0 };
					for (size_t i = 0; i < image.normal.size(); ++i)
					{
						const bool a{ reference.depth[i] < std::numeric_limits<float>::infinity() };
						const bool b{ image.depth[i] < std::numeric_limits<float>::infinity() };
						covered += (a || b) ? 1u : 0u;
						silhouette += a != b ? 1u : 0u; // 輪郭(覆う / 覆わない)が変わった画素
					}
					const uint32_t oy{ static_cast<uint32_t>(r) * (cellH + gap) };
					Blit(canvas, canvasW, reference, 0, oy, scale, nullptr);
					Blit(canvas, canvasW, image, cellW + gap, oy, scale, nullptr);
					Blit(canvas, canvasW, image, (cellW + gap) * 2, oy, scale, &reference);
					std::printf("[levelimg] %s %.0fpx %s tris %zu covered %" PRIu64 " silhouette %" PRIu64 " (%.1f%%) diff8 %" PRIu64 " (%.1f%%) diff32 %" PRIu64 " (%.1f%%)\n",
						assets[ai].second.c_str(), pixels, rows[r].label.c_str(), rows[r].triangles.size() / 3, covered, silhouette,
						covered ? 100.0 * silhouette / covered : 0.0, diff.diff8,
						covered ? 100.0 * diff.diff8 / covered : 0.0, diff.diff32, covered ? 100.0 * diff.diff32 / covered : 0.0);
					json << (firstImage ? "" : ",") << "{\"px\":" << pixels << ",\"row\":\"" << rows[r].label << "\",\"tris\":" << rows[r].triangles.size() / 3
						<< ",\"covered\":" << covered << ",\"silhouette\":" << silhouette << ",\"diff8\":" << diff.diff8 << ",\"diff32\":" << diff.diff32 << "}";
					firstImage = false;
				}
				char file[256];
				std::snprintf(file, sizeof(file), "%s_%02.0fpx.png", assets[ai].second.c_str(), pixels);
				WritePng(canvas, canvasW, canvasH, outDir / file);
			}
			json << "]}";
			std::fflush(stdout);
		}
		json << "]\n";
	}

	// ---------------------------------------------------------------------------------------------------------------------------------------
	// §84.2 簡略化の効率の分解(合否なし・opt-in)。資産ごとに既定で cook し(段ごとの診断つき)、DAG の段 L の切り口と、同じ設定の簡略化
	// (meshopt_simplifyWithAttributes・ErrorAbsolute | Permissive・cook と同じ属性の重み)を**グループに分けずメッシュ全体に一度に**かけて同じ三角形の数にしたものを、
	// 元の形(LOD0)からの両方向の標本距離(最大・平均)と、法線のずれ(標本点の頂点法線と、元の面の最近点の頂点法線の角度。平均・P95)で比べる。
	// 段ごとの三角形の減り方(前の段との比)と、簡約の入力の一意位置のうち固定・継ぎ目の割合(cook の診断 = グループ境界 / サブメッシュ境界 = 材質の境 /
	// UV などの継ぎ目)も出す。依頼: Samples/Sandbox/Saved/MeshletEfficiencyRequest.txt の行 `asset <GUID 16 進 32 文字> <名前>`。
	// 出力: Saved/MeshletEfficiency/efficiency.json。動かす: --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.DISABLED_SimplifyEfficiencyBreakdown
	namespace efficiency
	{
		using error_scale_estimate::Grid;

		struct SurfaceStats final
		{
			double maxFrom{ 0.0 }, meanFrom{ 0.0 }, maxTo{ 0.0 }, meanTo{ 0.0 };
			double normalMeanDeg{ 0.0 }, normalP95Deg{ 0.0 };
		};

		// p に最も近い三角形 (a, b, c) 上の点の重心座標(Ericson「Real-Time Collision Detection」5.1.5 の領域分け)。
		[[nodiscard]] std::array<double, 3> ClosestBarycentric(const float* p, const float* a, const float* b, const float* c)
		{
			const auto sub = [](const float* x, const float* y) { return std::array<double, 3>{ double(x[0]) - y[0], double(x[1]) - y[1], double(x[2]) - y[2] }; };
			const std::array<double, 3> ab{ sub(b, a) }, ac{ sub(c, a) }, ap{ sub(p, a) };
			const double d1{ Dot(ab, ap) }, d2{ Dot(ac, ap) };
			if (d1 <= 0.0 && d2 <= 0.0) return { 1.0, 0.0, 0.0 };
			const std::array<double, 3> bp{ sub(p, b) };
			const double d3{ Dot(ab, bp) }, d4{ Dot(ac, bp) };
			if (d3 >= 0.0 && d4 <= d3) return { 0.0, 1.0, 0.0 };
			const double vc{ d1 * d4 - d3 * d2 };
			if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) { const double v{ d1 / (d1 - d3) }; return { 1.0 - v, v, 0.0 }; }
			const std::array<double, 3> cp{ sub(p, c) };
			const double d5{ Dot(ab, cp) }, d6{ Dot(ac, cp) };
			if (d6 >= 0.0 && d5 <= d6) return { 0.0, 0.0, 1.0 };
			const double vb{ d5 * d2 - d1 * d6 };
			if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) { const double w{ d2 / (d2 - d6) }; return { 1.0 - w, 0.0, w }; }
			const double va{ d3 * d6 - d5 * d4 };
			if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0) { const double w{ (d4 - d3) / ((d4 - d3) + (d5 - d6)) }; return { 0.0, 1.0 - w, w }; }
			const double denom{ 1.0 / (va + vb + vc) };
			const double v{ vb * denom }, w{ vc * denom };
			return { 1.0 - v - w, v, w };
		}

		[[nodiscard]] std::array<double, 3> NormalAt(const RenderMeshData& mesh, const std::vector<uint32_t>& tris, const size_t t, const std::array<double, 3>& w)
		{
			std::array<double, 3> n{};
			for (uint32_t k = 0; k < 3; ++k)
			{
				const float* v{ mesh.vertices[tris[t * 3 + k]].normal };
				for (uint32_t a = 0; a < 3; ++a) n[a] += w[k] * v[a];
			}
			const double l{ std::sqrt(Dot(n, n)) };
			if (l > 0.0) for (double& x : n) x /= l;
			return n;
		}

		// from の標本(頂点・辺の中点・重心)から to の面への距離と、法線の角度(withNormals のとき。from の頂点法線 vs to の最近点の頂点法線)。
		void Sample(const RenderMeshData& fromMesh, const std::vector<uint32_t>& from, const RenderMeshData& toMesh, const std::vector<uint32_t>& to,
			const Grid& toGrid, std::vector<double>& distances, std::vector<double>* angles)
		{
			constexpr double kThird{ 1.0 / 3.0 };
			constexpr double kWeights[7][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0.5, 0.5, 0 }, { 0, 0.5, 0.5 }, { 0.5, 0, 0.5 }, { kThird, kThird, kThird } };
			for (size_t t = 0; t + 2 < from.size(); t += 3)
			{
				const float* a{ fromMesh.vertices[from[t]].position };
				const float* b{ fromMesh.vertices[from[t + 1]].position };
				const float* c{ fromMesh.vertices[from[t + 2]].position };
				for (const auto& w : kWeights)
				{
					const float p[3]{ static_cast<float>(a[0] * w[0] + b[0] * w[1] + c[0] * w[2]), static_cast<float>(a[1] * w[0] + b[1] * w[1] + c[1] * w[2]),
						static_cast<float>(a[2] * w[0] + b[2] * w[1] + c[2] * w[2]) };
					const auto [d2, nearest] = toGrid.Nearest(p);
					distances.push_back(std::sqrt(static_cast<double>(d2)));
					if (angles != nullptr)
					{
						const std::array<double, 3> nFrom{ NormalAt(fromMesh, from, t / 3, { w[0], w[1], w[2] }) };
						const float* ta{ toMesh.vertices[to[nearest * 3]].position };
						const float* tb{ toMesh.vertices[to[nearest * 3 + 1]].position };
						const float* tc{ toMesh.vertices[to[nearest * 3 + 2]].position };
						const std::array<double, 3> nTo{ NormalAt(toMesh, to, nearest, ClosestBarycentric(p, ta, tb, tc)) };
						angles->push_back(static_cast<double>(Math::RadiansToDegrees(static_cast<float>(std::acos(std::clamp(Dot(nFrom, nTo), -1.0, 1.0))))));
					}
				}
			}
		}

		[[nodiscard]] SurfaceStats Compare(const RenderMeshData& lod0Mesh, const std::vector<uint32_t>& lod0, const Grid& lod0Grid,
			const RenderMeshData& mesh, const std::vector<uint32_t>& tris, const double radius)
		{
			SurfaceStats out{};
			const Grid grid{ level_error::GridOf(mesh, tris) };
			std::vector<double> from{}, to{}, angles{};
			Sample(lod0Mesh, lod0, mesh, tris, grid, from, nullptr);
			Sample(mesh, tris, lod0Mesh, lod0, lod0Grid, to, &angles);
			const auto maxMean = [&](const std::vector<double>& v, double& mx, double& mean)
			{
				mx = 0.0; mean = 0.0;
				for (const double x : v) { mx = std::max(mx, x); mean += x; }
				mean = v.empty() ? 0.0 : mean / static_cast<double>(v.size());
				mx /= radius; mean /= radius;
			};
			maxMean(from, out.maxFrom, out.meanFrom);
			maxMean(to, out.maxTo, out.meanTo);
			if (!angles.empty())
			{
				double sum{ 0.0 };
				for (const double a : angles) sum += a;
				out.normalMeanDeg = sum / static_cast<double>(angles.size());
				std::sort(angles.begin(), angles.end());
				out.normalP95Deg = angles[std::min(angles.size() - 1, static_cast<size_t>(0.95 * static_cast<double>(angles.size())))];
			}
			return out;
		}
	}

	TEST(MeshletProxyMetric, DISABLED_SimplifyEfficiencyBreakdown)
	{
		using namespace efficiency;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletEfficiencyRequest.txt" };
		ASSERT_TRUE(request) << "MeshletEfficiencyRequest.txt が無い";
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::vector<std::pair<std::string, std::string>> assets{};
		std::string line{};
		while (std::getline(request, line))
		{
			line = line.substr(0, line.find('#'));
			std::istringstream in{ line };
			std::string kind{}, guid{}, name{};
			if (in >> kind >> guid >> name && kind == "asset")
			{
				assets.emplace_back(guid, name);
			}
		}
		ASSERT_FALSE(assets.empty());
		const std::filesystem::path outDir{ savedDir / "MeshletEfficiency" };
		std::filesystem::create_directories(outDir);
		std::ofstream json{ outDir / "efficiency.json" };
		json << "[";
		for (size_t ai = 0; ai < assets.size(); ++ai)
		{
			const auto found{ sources.find(assets[ai].first) };
			ASSERT_TRUE(found != sources.end()) << "元の資産が無い: " << assets[ai].first;
			RenderMeshData source{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(found->second, source)) << found->second.string();
			RenderMeshData mesh{ source };
			MeshletBuildDiagnostics diagnostics{};
			MeshletBuildOptions options{};
			options.diagnostics = &diagnostics;
			BuildMeshlets(mesh, options);
			const std::array<double, 3> extent{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX(), mesh.boundsMax.GetY() - mesh.boundsMin.GetY(),
				mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
			const double radius{ 0.5 * std::sqrt(Dot(extent, extent)) };
			uint32_t maxLevel{ 0 };
			for (uint32_t m = 0; m < static_cast<uint32_t>(mesh.meshlets.size()); ++m)
			{
				maxLevel = std::max(maxLevel, level_error::CreatedLevelOf(mesh, m));
			}
			const level_error::Cut lod0{ level_error::CutAtLevel(mesh, 0) };
			const Grid lod0Grid{ level_error::GridOf(mesh, lod0.triangles) };
			// 全体に一度にかける簡略化の入力 = cook の入力(LOD0)。属性の重みは cook と同じ(法線 3・UV0 2。追加の属性を持つメッシュは色 4・UV1 2 は使わない = 注記)。
			const float weights[5]{ options.normalAttributeWeight, options.normalAttributeWeight, options.normalAttributeWeight, options.uv0AttributeWeight,
				options.uv0AttributeWeight };
			const uint32_t flags{ static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive) };
			std::printf("[efficiency] %s R %.4f LOD0 %zu tris levels 0..%u vertexAttributes %d\n", assets[ai].second.c_str(), radius, lod0.triangles.size() / 3,
				maxLevel, source.vertexAttributes.empty() ? 0 : 1);
			json << (ai ? "," : "") << "{\"name\":\"" << assets[ai].second << "\",\"radius\":" << radius << ",\"levels\":[";
			size_t previousTris{ lod0.triangles.size() / 3 };
			for (uint32_t level = 1; level <= maxLevel; ++level)
			{
				const level_error::Cut cut{ level_error::CutAtLevel(mesh, level) };
				const size_t cutTris{ cut.triangles.size() / 3 };
				std::vector<uint32_t> whole(source.indices.size());
				float wholeError{ 0.0f };
				whole.resize(meshopt_simplifyWithAttributes(whole.data(), source.indices.data(), source.indices.size(), source.vertices[0].position,
					source.vertices.size(), sizeof(StaticMeshVertex), source.vertices[0].normal, sizeof(StaticMeshVertex), weights, 5, nullptr, cutTris * 3, FLT_MAX,
					flags, &wholeError));
				const SurfaceStats dag{ Compare(mesh, lod0.triangles, lod0Grid, mesh, cut.triangles, radius) };
				const SurfaceStats all{ Compare(mesh, lod0.triangles, lod0Grid, source, whole, radius) };
				const MeshletBuildLevelDiagnostics* diag{ level < diagnostics.levels.size() ? &diagnostics.levels[level] : nullptr };
				const double positions{ diag != nullptr ? static_cast<double>(std::max<uint64_t>(diag->uniquePositions, 1)) : 1.0 };
				const double groupLocked{ diag != nullptr ? diag->lockedGroupBorder / positions : 0.0 };
				const double submeshLocked{ diag != nullptr ? diag->lockedSubmeshBorder / positions : 0.0 };
				const double seams{ diag != nullptr ? diag->seamPositions / positions : 0.0 };
				std::printf("[efficiency] %s L%u tris %zu (x%.3f) locked group %.3f submesh %.3f seam %.3f | DAG max %.4f/%.4f mean %.5f/%.5f normal %.2f/%.2f deg | "
					"whole %zu tris max %.4f/%.4f mean %.5f/%.5f normal %.2f/%.2f deg\n",
					assets[ai].second.c_str(), level, cutTris, static_cast<double>(cutTris) / static_cast<double>(std::max<size_t>(previousTris, 1)),
					groupLocked, submeshLocked, seams, dag.maxFrom, dag.maxTo, dag.meanFrom, dag.meanTo, dag.normalMeanDeg, dag.normalP95Deg,
					whole.size() / 3, all.maxFrom, all.maxTo, all.meanFrom, all.meanTo, all.normalMeanDeg, all.normalP95Deg);
				json << (level > 1 ? "," : "") << "{\"level\":" << level << ",\"tris\":" << cutTris << ",\"ratio\":"
					<< static_cast<double>(cutTris) / static_cast<double>(std::max<size_t>(previousTris, 1))
					<< ",\"lockedGroup\":" << groupLocked << ",\"lockedSubmesh\":" << submeshLocked << ",\"seams\":" << seams
					<< ",\"dag\":{\"maxFrom\":" << dag.maxFrom << ",\"maxTo\":" << dag.maxTo << ",\"meanFrom\":" << dag.meanFrom << ",\"meanTo\":" << dag.meanTo
					<< ",\"normalMean\":" << dag.normalMeanDeg << ",\"normalP95\":" << dag.normalP95Deg << "}"
					<< ",\"whole\":{\"tris\":" << whole.size() / 3 << ",\"maxFrom\":" << all.maxFrom << ",\"maxTo\":" << all.maxTo << ",\"meanFrom\":" << all.meanFrom
					<< ",\"meanTo\":" << all.meanTo << ",\"normalMean\":" << all.normalMeanDeg << ",\"normalP95\":" << all.normalP95Deg << "}}";
				previousTris = cutTris;
				std::fflush(stdout);
			}
			json << "]}";
		}
		json << "]\n";
	}

	// ---------------------------------------------------------------------------------------------------------------------------------------
	// MeshletCookQuality.md §91 / §92 / §93 の診断(合否なし・opt-in)。資産ごとに cook し(依頼の variant を掛ける)、
	//  (1) §91: 誤差のしきい値 τ(半径 × 2^-k)ごとに、DAG の切り口(lodError ≤ τ < parentError)の三角形と、同じ τ まで LOD0 から直接簡略化した
	//      三角形(meshopt_simplifyWithAttributes・ErrorAbsolute | Permissive・法線 / UV0 の重みは cook と同じ・target_error = τ)の比。補助に、
	//      クラスタの誤差を「LOD0 からの本当のずれ」(クラスタ → LOD0 の片方向の標本距離の最大。位置だけ / 法線の項つき = max(距離, k × L × 角度))
	//      で積み直した(親 = 子の最大以上)切り口の三角形も出す。片方向なので本当のずれの下限(穴・消えた部品は入らない)。
	//  (2) §92: c01 の配置(資産の空間へ戻したカメラ位置と重み)ごとに、レンダラと同じ形の投影(誤差 × lodScale ÷ (距離 − 半径))で T の切り口を選び、
	//      選んだクラスタの「本当のずれ(投影 px)÷ T」の分布(重み × 三角形)と、本当のずれで積み直した誤差なら選ばれる切り口の三角形を出す。
	//  (3) §93: 段ごとのグループ境界の位置(= 簡約で Lock)を、UV の継ぎ目・法線の割れ・材質の境・開いた縁と重ねて数える。
	// 依頼: Samples/Sandbox/Saved/MeshletDag91Request.txt(行 `tag <名前>` / `variant <印+印>` / `fov <度>` / `height <px>` / `threshold <px>` /
	//   `normalscale <k>` / `asset <GUID> <任意> <名前>` / `place <GUID> <重み> x y z`)。出力: Saved/MeshletDag91/<tag>.json。
	//   動かす: --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.DISABLED_DagDiagnostics91
	namespace dag91
	{
		struct ClusterTrue final
		{
			float position{ 0.0f }; // LOD0 の面までの距離の最大(標本)
			float withNormal{ 0.0f }; // max(距離, k × L × 法線の角度[rad]) の最大(角度は 75° で頭打ち。L = クラスタの平均辺長)
			uint32_t triangles{ 0 };
		};

		// §114.7: 三角形の UV → 3D のヤコビアンの異方性 log2(σ1/σ2)(§98.6 と同じ式)。3D で退化・UV で退化なら負。
		[[nodiscard]] double UvAnisotropyLog2(const RenderMeshData& mesh, const uint32_t i0, const uint32_t i1, const uint32_t i2, double& outArea)
		{
			const StaticMeshVertex& a{ mesh.vertices[i0] };
			const StaticMeshVertex& b{ mesh.vertices[i1] };
			const StaticMeshVertex& c{ mesh.vertices[i2] };
			const double e1[3]{ static_cast<double>(b.position[0]) - a.position[0], static_cast<double>(b.position[1]) - a.position[1], static_cast<double>(b.position[2]) - a.position[2] };
			const double e2[3]{ static_cast<double>(c.position[0]) - a.position[0], static_cast<double>(c.position[1]) - a.position[1], static_cast<double>(c.position[2]) - a.position[2] };
			const double n[3]{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
			outArea = 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
			if (!(outArea > 1.0e-14)) { return -1.0; }
			const double du1{ static_cast<double>(b.uv[0]) - a.uv[0] }, dv1{ static_cast<double>(b.uv[1]) - a.uv[1] };
			const double du2{ static_cast<double>(c.uv[0]) - a.uv[0] }, dv2{ static_cast<double>(c.uv[1]) - a.uv[1] };
			const double det{ du1 * dv2 - du2 * dv1 };
			if (std::fabs(det) < 1.0e-12 * outArea) { return -1.0; }
			double su[3]{}, sv[3]{};
			for (uint32_t k = 0; k < 3; ++k)
			{
				su[k] = (e1[k] * dv2 - e2[k] * dv1) / det;
				sv[k] = (e2[k] * du1 - e1[k] * du2) / det;
			}
			const double g11{ su[0] * su[0] + su[1] * su[1] + su[2] * su[2] }, g22{ sv[0] * sv[0] + sv[1] * sv[1] + sv[2] * sv[2] }, g12{ su[0] * sv[0] + su[1] * sv[1] + su[2] * sv[2] };
			const double half{ 0.5 * (g11 + g22) };
			const double disc{ std::sqrt(std::max(0.25 * (g11 - g22) * (g11 - g22) + g12 * g12, 0.0)) };
			return 0.5 * std::log2((half + disc) / std::max(half - disc, 1.0e-300));
		}
		// クラスタ列の三角形の、面積で重み付けた異方性の中央値(log2)と、σ1/σ2 > 4 の面積の割合。
		void UvStretchOf(const RenderMeshData& mesh, const std::vector<uint32_t>& clusters, double& outMedianLog2, double& outFractionOver4)
		{
			std::vector<std::pair<double, double>> samples{};
			double total{ 0.0 }, over{ 0.0 };
			for (const uint32_t m : clusters)
			{
				std::vector<uint32_t> tris{}, slots{};
				cluster_audit::AppendCluster(mesh, m, tris, slots);
				for (size_t t = 0; t + 2 < tris.size(); t += 3)
				{
					double area{ 0.0 };
					const double a{ UvAnisotropyLog2(mesh, tris[t], tris[t + 1], tris[t + 2], area) };
					if (a < 0.0) { continue; }
					samples.emplace_back(a, area);
					total += area;
					over += a > 2.0 ? area : 0.0;
				}
			}
			std::sort(samples.begin(), samples.end());
			double acc{ 0.0 };
			outMedianLog2 = 0.0;
			for (const auto& [a, w] : samples) { acc += w; if (acc >= 0.5 * total) { outMedianLog2 = a; break; } }
			outFractionOver4 = total > 0.0 ? over / total : 0.0;
		}

		[[nodiscard]] ClusterTrue Measure(const RenderMeshData& mesh, const uint32_t m, const efficiency::Grid& lod0Grid,
			const std::vector<uint32_t>& lod0Triangles, const float normalScale)
		{
			std::vector<uint32_t> tris{};
			std::vector<uint32_t> slots{};
			cluster_audit::AppendCluster(mesh, m, tris, slots);
			ClusterTrue out{};
			out.triangles = static_cast<uint32_t>(tris.size() / 3);
			double edgeSum{ 0.0 };
			for (size_t t = 0; t + 2 < tris.size(); t += 3)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					const float* a{ mesh.vertices[tris[t + k]].position };
					const float* b{ mesh.vertices[tris[t + (k + 1) % 3]].position };
					edgeSum += std::sqrt(static_cast<double>((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])));
				}
			}
			const double meanEdge{ tris.empty() ? 0.0 : edgeSum / static_cast<double>(tris.size()) };
			constexpr double kThird{ 1.0 / 3.0 };
			constexpr double kWeights[7][3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0.5, 0.5, 0 }, { 0, 0.5, 0.5 }, { 0.5, 0, 0.5 }, { kThird, kThird, kThird } };
			const double maxAngle{ 75.0 * static_cast<double>(Math::Pi) / 180.0 };
			for (size_t t = 0; t + 2 < tris.size(); t += 3)
			{
				const float* a{ mesh.vertices[tris[t]].position };
				const float* b{ mesh.vertices[tris[t + 1]].position };
				const float* c{ mesh.vertices[tris[t + 2]].position };
				for (const auto& w : kWeights)
				{
					const float p[3]{ static_cast<float>(a[0] * w[0] + b[0] * w[1] + c[0] * w[2]), static_cast<float>(a[1] * w[0] + b[1] * w[1] + c[1] * w[2]),
						static_cast<float>(a[2] * w[0] + b[2] * w[1] + c[2] * w[2]) };
					const auto [d2, nearest] = lod0Grid.Nearest(p);
					const double d{ std::sqrt(static_cast<double>(d2)) };
					const std::array<double, 3> nFrom{ efficiency::NormalAt(mesh, tris, t / 3, { w[0], w[1], w[2] }) };
					const float* ta{ mesh.vertices[lod0Triangles[nearest * 3]].position };
					const float* tb{ mesh.vertices[lod0Triangles[nearest * 3 + 1]].position };
					const float* tc{ mesh.vertices[lod0Triangles[nearest * 3 + 2]].position };
					const std::array<double, 3> nTo{ efficiency::NormalAt(mesh, lod0Triangles, nearest, efficiency::ClosestBarycentric(p, ta, tb, tc)) };
					const double angle{ std::min(std::acos(std::clamp(Dot(nFrom, nTo), -1.0, 1.0)), maxAngle) };
					out.position = std::max(out.position, static_cast<float>(d));
					out.withNormal = std::max(out.withNormal, static_cast<float>(std::max(d, static_cast<double>(normalScale) * meanEdge * angle)));
				}
			}
			return out;
		}

		// レンダラと同じ形の投影(MeshletCullMath.slang の ProjectClusterErrorPx を、視線方向を持たない距離の形にしたもの = 光軸上の近似)。
		[[nodiscard]] double ProjectPx(const float* center, const float radius, const double error, const std::array<double, 3>& camera, const double lodScale)
		{
			if (error <= 0.0)
			{
				return 0.0;
			}
			if (!(error < 1.0e30))
			{
				return std::numeric_limits<double>::infinity();
			}
			const std::array<double, 3> d{ center[0] - camera[0], center[1] - camera[1], center[2] - camera[2] };
			const double minDepth{ std::sqrt(Dot(d, d)) - radius };
			return minDepth <= 1.0e-4 ? std::numeric_limits<double>::infinity() : error * lodScale / minDepth;
		}

		struct Place final
		{
			double weight{ 0.0 };
			std::array<double, 3> camera{};
		};
	}

	TEST(MeshletProxyMetric, DISABLED_DagDiagnostics91)
	{
		using namespace dag91;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletDag91Request.txt" };
		ASSERT_TRUE(request) << "MeshletDag91Request.txt が無い";
		std::string tag{ "dag91" };
		std::string variant{};
		double fovDegrees{ 58.7155 };
		double height{ 1080.0 };
		double threshold{ 1.0 };
		float traceBox[6]{ 0, 0, 0, 0, 0, 0 };
		bool traceBoxSet{ false };
		bool dumpGeometry{ false };
		float normalScale{ 0.5f };
		std::vector<std::pair<std::string, std::string>> assets{};
		std::map<std::string, std::vector<Place>> places{};
		std::string line{};
		while (std::getline(request, line))
		{
			line = line.substr(0, line.find('#'));
			std::istringstream in{ line };
			std::string kind{};
			if (!(in >> kind))
			{
				continue;
			}
			if (kind == "tag") { in >> tag; }
			else if (kind == "variant") { in >> variant; }
			else if (kind == "fov") { in >> fovDegrees; }
			else if (kind == "height") { in >> height; }
			else if (kind == "threshold") { in >> threshold; }
			else if (kind == "normalscale") { in >> normalScale; }
			else if (kind == "dumpgeom") { dumpGeometry = true; } // §117.4: 全クラスタの三角形(位置・法線・UV0・UV1・色)を <tag>_<資産>_geom.bin に書く
			else if (kind == "tracebox")
			{
				// §115.2: 追跡の箱(メッシュ空間・min x y z max x y z)。Hoppe の縮約のうち端点がこの箱に入るものを <tag>_<資産>_trace.json に書く。
				in >> traceBox[0] >> traceBox[1] >> traceBox[2] >> traceBox[3] >> traceBox[4] >> traceBox[5];
				traceBoxSet = true;
			}
			else if (kind == "asset")
			{
				std::string guid{}, ignored{}, name{};
				if (in >> guid >> ignored >> name) { assets.emplace_back(guid, name); }
			}
			else if (kind == "place")
			{
				std::string guid{};
				Place place{};
				if (in >> guid >> place.weight >> place.camera[0] >> place.camera[1] >> place.camera[2]) { places[guid].push_back(place); }
			}
		}
		ASSERT_FALSE(assets.empty());
		MeshletBuildOptions baseOptions{};
		if (!variant.empty() && variant != "-")
		{
			std::string_view rest{ variant };
			while (!rest.empty())
			{
				const size_t plus{ rest.find('+') };
				const std::string_view token{ rest.substr(0, plus) };
				ASSERT_TRUE(token.empty() || ApplyMeshletBuildVariantToken(baseOptions, token)) << "知らない印: " << std::string{ token };
				rest = plus == std::string_view::npos ? std::string_view{} : rest.substr(plus + 1);
			}
		}
		const double lodScale{ 0.5 * height / std::tan(0.5 * fovDegrees * static_cast<double>(Math::Pi) / 180.0) };
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		const std::filesystem::path outDir{ savedDir / "MeshletDag91" };
		std::filesystem::create_directories(outDir);
		std::ofstream json{ outDir / (tag + ".json") };
		json << "{\"variant\":\"" << variant << "\",\"threshold\":" << threshold << ",\"normalScale\":" << normalScale << ",\"assets\":[";
		for (size_t ai = 0; ai < assets.size(); ++ai)
		{
			const auto found{ sources.find(assets[ai].first) };
			ASSERT_TRUE(found != sources.end()) << "元の資産が無い: " << assets[ai].first;
			RenderMeshData source{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(found->second, source)) << found->second.string();
			RenderMeshData mesh{ source };
			MeshletBuildDiagnostics diagnostics{};
			MeshletBuildOptions options{ baseOptions };
			options.diagnostics = &diagnostics;
			std::vector<MeshletBuildOptions::HoppeTraceEntry> traceSink{};
			if (traceBoxSet)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					options.hoppe.traceBoxMin[k] = traceBox[k];
					options.hoppe.traceBoxMax[k] = traceBox[3 + k];
				}
				options.hoppeTraceSink = &traceSink;
			}
			const PlatformInstant cookStart{ PlatformInstant::Now() };
			BuildMeshlets(mesh, options);
			const double cookSeconds{ cookStart.ElapsedAsSeconds() };
			const std::array<double, 3> extent{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX(), mesh.boundsMax.GetY() - mesh.boundsMin.GetY(),
				mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
			const double radius{ 0.5 * std::sqrt(Dot(extent, extent)) };
			const uint32_t clusterCount{ static_cast<uint32_t>(mesh.meshlets.size()) };
			ASSERT_EQ(mesh.meshletCullInfo.size(), static_cast<size_t>(clusterCount));
			const level_error::Cut lod0{ level_error::CutAtLevel(mesh, 0) };
			const efficiency::Grid lod0Grid{ level_error::GridOf(mesh, lod0.triangles) };

			// §114.8: 外の Python で分類・配分を調べるための生の書き出し(Saved/MeshletDag91/<tag>_<資産>.bin)。
			// uint32 lod0TriCount; lod0 の三角形ごとに 3 頂点 × (x y z u v) float32; uint32 clusterCount; クラスタごとに
			// uint32 createdLevel, uint32 parentGroup(無ければ 0xFFFFFFFF), uint32 childGroup(同), float lodError, uint32 triCount, 三角形ごとに 3 頂点 × (x y z u v)。
			{
				const std::filesystem::path binPath{ outDir / (tag + "_" + assets[ai].second + ".bin") };
				std::ofstream bin{ binPath, std::ios::binary };
				auto putU32 = [&](const uint32_t v) { bin.write(reinterpret_cast<const char*>(&v), sizeof(v)); };
				auto putF32 = [&](const float v) { bin.write(reinterpret_cast<const char*>(&v), sizeof(v)); };
				auto putTris = [&](const std::vector<uint32_t>& tris) {
					for (const uint32_t v : tris)
					{
						const StaticMeshVertex& sv{ mesh.vertices[v] };
						putF32(sv.position[0]); putF32(sv.position[1]); putF32(sv.position[2]); putF32(sv.uv[0]); putF32(sv.uv[1]);
					}
				};
				putU32(static_cast<uint32_t>(lod0.triangles.size() / 3));
				putTris(lod0.triangles);
				putU32(clusterCount);
				for (uint32_t m = 0; m < clusterCount; ++m)
				{
					std::vector<uint32_t> tris{}, slots{};
					cluster_audit::AppendCluster(mesh, m, tris, slots);
					putU32(level_error::CreatedLevelOf(mesh, m));
					putU32(m < mesh.meshletGroup.size() ? mesh.meshletGroup[m] : kNoMeshletDagGroup);
					putU32(m < mesh.meshletChildGroup.size() ? mesh.meshletChildGroup[m] : kNoMeshletDagGroup);
					putF32(mesh.meshletCullInfo[m].lodError);
					putU32(static_cast<uint32_t>(tris.size() / 3));
					putTris(tris);
				}
			}

			// §114.8: LOD0 の三角形を「壁」(二面角 5° 未満でつながる平面領域のうち面積が全体の 2% 以上)と「軒・柱など」(それ以外 = 1)に分ける。
			// 粗い段の三角形は重心に最も近い LOD0 の三角形の印を継ぐ。グループの入力 / 出力の「軒・柱」の面積の割合を出す(配分の A/B の前提 = 混在の確認)。
			std::vector<uint8_t> lod0Feature(lod0.triangles.size() / 3, 1);
			double lod0FeatureArea{ 0.0 }, lod0TotalArea{ 0.0 };
			{
				const size_t triCount{ lod0.triangles.size() / 3 };
				std::unordered_map<uint64_t, uint32_t> fPosId{};
				auto fIdOf = [&](const float* q) {
					uint32_t bits[3]{};
					std::memcpy(bits, q, sizeof(bits));
					const uint64_t key{ (uint64_t{ bits[0] } * 0x9E3779B97F4A7C15ull) ^ (uint64_t{ bits[1] } << 21) ^ (uint64_t{ bits[2] } << 42) ^ bits[2] };
					return fPosId.emplace(key, static_cast<uint32_t>(fPosId.size())).first->second;
				};
				std::vector<std::array<double, 3>> normal(triCount);
				std::vector<double> area(triCount, 0.0);
				std::vector<std::pair<uint64_t, uint32_t>> edges{};
				edges.reserve(triCount * 3);
				for (size_t t = 0; t < triCount; ++t)
				{
					const float* v0{ mesh.vertices[lod0.triangles[t * 3]].position };
					const float* v1{ mesh.vertices[lod0.triangles[t * 3 + 1]].position };
					const float* v2{ mesh.vertices[lod0.triangles[t * 3 + 2]].position };
					const double e1[3]{ double{ v1[0] } - v0[0], double{ v1[1] } - v0[1], double{ v1[2] } - v0[2] };
					const double e2[3]{ double{ v2[0] } - v0[0], double{ v2[1] } - v0[1], double{ v2[2] } - v0[2] };
					const double n[3]{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
					const double len{ std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) };
					area[t] = 0.5 * len;
					lod0TotalArea += area[t];
					normal[t] = len > 0.0 ? std::array<double, 3>{ n[0] / len, n[1] / len, n[2] / len } : std::array<double, 3>{ 0.0, 0.0, 0.0 };
					const uint32_t id[3]{ fIdOf(v0), fIdOf(v1), fIdOf(v2) };
					for (uint32_t k = 0; k < 3; ++k)
					{
						const uint32_t a{ id[k] }, b{ id[(k + 1) % 3] };
						edges.emplace_back((uint64_t{ std::min(a, b) } << 32) | std::max(a, b), static_cast<uint32_t>(t));
					}
				}
				std::sort(edges.begin(), edges.end());
				std::vector<uint32_t> fParent(triCount);
				for (size_t t = 0; t < triCount; ++t) { fParent[t] = static_cast<uint32_t>(t); }
				auto fFind = [&](uint32_t x) { while (fParent[x] != x) { fParent[x] = fParent[fParent[x]]; x = fParent[x]; } return x; };
				const double cosFlat{ std::cos(5.0 * static_cast<double>(Math::Pi) / 180.0) };
				for (size_t i = 0; i + 1 < edges.size(); ++i)
				{
					for (size_t j = i + 1; j < edges.size() && edges[j].first == edges[i].first; ++j)
					{
						const uint32_t ta{ edges[i].second }, tb{ edges[j].second };
						const double c{ normal[ta][0] * normal[tb][0] + normal[ta][1] * normal[tb][1] + normal[ta][2] * normal[tb][2] };
						if (c >= cosFlat) { fParent[fFind(ta)] = fFind(tb); }
					}
				}
				std::vector<double> regionArea(triCount, 0.0);
				for (size_t t = 0; t < triCount; ++t) { regionArea[fFind(static_cast<uint32_t>(t))] += area[t]; }
				for (size_t t = 0; t < triCount; ++t)
				{
					lod0Feature[t] = regionArea[fFind(static_cast<uint32_t>(t))] >= 0.02 * lod0TotalArea ? 0u : 1u;
					lod0FeatureArea += lod0Feature[t] ? area[t] : 0.0;
				}
			}
			auto featureShareOf = [&](const std::vector<uint32_t>& clusters, double& outFeatureArea, double& outTotalArea) {
				outFeatureArea = 0.0;
				outTotalArea = 0.0;
				for (const uint32_t m : clusters)
				{
					std::vector<uint32_t> tris{}, slots{};
					cluster_audit::AppendCluster(mesh, m, tris, slots);
					for (size_t t = 0; t + 2 < tris.size(); t += 3)
					{
						const float* v0{ mesh.vertices[tris[t]].position };
						const float* v1{ mesh.vertices[tris[t + 1]].position };
						const float* v2{ mesh.vertices[tris[t + 2]].position };
						const float centroid[3]{ (v0[0] + v1[0] + v2[0]) / 3.0f, (v0[1] + v1[1] + v2[1]) / 3.0f, (v0[2] + v1[2] + v2[2]) / 3.0f };
						const double e1[3]{ double{ v1[0] } - v0[0], double{ v1[1] } - v0[1], double{ v1[2] } - v0[2] };
						const double e2[3]{ double{ v2[0] } - v0[0], double{ v2[1] } - v0[1], double{ v2[2] } - v0[2] };
						const double n[3]{ e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
						const double a{ 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]) };
						outTotalArea += a;
						outFeatureArea += lod0Feature[lod0Grid.Nearest(centroid).second] ? a : 0.0;
					}
				}
			};

			// LOD0 の場所の分類(小さな部品・開いた縁・材質の境・UV / 法線の継ぎ目・面)の三角形の割合。
			const std::vector<uint32_t> places0{ level_error::ClassifyLod0(mesh, lod0, radius) };
			double placeShare[level_error::kPlaceCount]{};
			for (const uint32_t p : places0)
			{
				placeShare[p] += 1.0 / static_cast<double>(std::max<size_t>(places0.size(), 1));
			}

			// (1) クラスタごとの本当のずれと、それを積み直したグループの誤差(親 = 子の最大以上)。
			std::vector<ClusterTrue> truth(clusterCount);
			for (uint32_t m = 0; m < clusterCount; ++m)
			{
				truth[m] = Measure(mesh, m, lod0Grid, lod0.triangles, normalScale);
			}
			std::vector<uint32_t> groupOrder(mesh.dagGroups.size());
			for (uint32_t g = 0; g < static_cast<uint32_t>(groupOrder.size()); ++g) { groupOrder[g] = g; }
			std::stable_sort(groupOrder.begin(), groupOrder.end(), [&](const uint32_t a, const uint32_t b) { return mesh.dagGroups[a].level < mesh.dagGroups[b].level; });
			std::vector<float> groupPosition(mesh.dagGroups.size(), 0.0f), groupNormal(mesh.dagGroups.size(), 0.0f);
			for (const uint32_t g : groupOrder)
			{
				float p{ 0.0f }, n{ 0.0f };
				for (const uint32_t m : mesh.dagGroups[g].members)
				{
					const uint32_t child{ mesh.meshletChildGroup[m] };
					if (child != kNoMeshletDagGroup) { p = std::max(p, groupPosition[child]); n = std::max(n, groupNormal[child]); }
				}
				for (const uint32_t c : mesh.dagGroups[g].generated) { p = std::max(p, truth[c].position); n = std::max(n, truth[c].withNormal); }
				groupPosition[g] = p;
				groupNormal[g] = n;
			}
			const auto selfError = [&](const std::vector<float>& groups, const uint32_t m) -> double
			{
				const uint32_t g{ mesh.meshletChildGroup[m] };
				return g == kNoMeshletDagGroup ? 0.0 : static_cast<double>(groups[g]);
			};
			const auto parentErrorOf = [&](const std::vector<float>& groups, const uint32_t m) -> double
			{
				const uint32_t g{ mesh.meshletGroup[m] };
				return g == kNoMeshletDagGroup ? std::numeric_limits<double>::infinity() : static_cast<double>(groups[g]);
			};

			const float weights[5]{ options.normalAttributeWeight, options.normalAttributeWeight, options.normalAttributeWeight, options.uv0AttributeWeight,
				options.uv0AttributeWeight };
			const uint32_t flags{ static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive) };
			// §114.6: LOD0 の位置(正確に同じ座標)でつないだ連結成分の数と大きい順の三角形数(建物の階が別の殻かを見る)。
			uint64_t componentCount{ 0 };
			std::vector<uint64_t> componentTop{};
			{
				std::unordered_map<uint64_t, uint32_t> posId{};
				std::vector<uint32_t> parent{};
				auto idOf = [&](const float* p) {
					uint32_t bits[3]{};
					std::memcpy(bits, p, sizeof(bits));
					const uint64_t key{ (uint64_t{ bits[0] } * 0x9E3779B97F4A7C15ull) ^ (uint64_t{ bits[1] } << 21) ^ (uint64_t{ bits[2] } << 42) ^ bits[2] };
					const auto it{ posId.find(key) };
					if (it != posId.end()) { return it->second; }
					const uint32_t id{ static_cast<uint32_t>(parent.size()) };
					posId.emplace(key, id);
					parent.push_back(id);
					return id;
				};
				auto find = [&](uint32_t x) { while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; };
				std::vector<uint32_t> triRoot(lod0.triangles.size() / 3);
				for (size_t t = 0; t + 2 < lod0.triangles.size(); t += 3)
				{
					const uint32_t a{ idOf(mesh.vertices[lod0.triangles[t]].position) }, b{ idOf(mesh.vertices[lod0.triangles[t + 1]].position) }, c{ idOf(mesh.vertices[lod0.triangles[t + 2]].position) };
					parent[find(a)] = find(b);
					parent[find(a)] = find(c);
				}
				std::unordered_map<uint32_t, uint64_t> sizes{};
				for (size_t t = 0; t + 2 < lod0.triangles.size(); t += 3) { ++sizes[find(idOf(mesh.vertices[lod0.triangles[t]].position))]; }
				componentCount = sizes.size();
				for (const auto& [root, n] : sizes) { componentTop.push_back(n); }
				std::sort(componentTop.begin(), componentTop.end(), std::greater<uint64_t>());
				if (componentTop.size() > 12) { componentTop.resize(12); }
			}
			json << (ai ? "," : "") << "{\"name\":\"" << assets[ai].second << "\",\"guid\":\"" << assets[ai].first << "\",\"radius\":" << radius
				<< ",\"lod0Triangles\":" << lod0.triangles.size() / 3 << ",\"clusters\":" << clusterCount << ",\"vertices\":" << mesh.vertices.size()
				<< ",\"cookSeconds\":" << cookSeconds << ",\"lod0FeatureShare\":" << (lod0TotalArea > 0.0 ? lod0FeatureArea / lod0TotalArea : 0.0) << ",\"components\":" << componentCount << ",\"componentTop\":[";
			for (size_t c = 0; c < componentTop.size(); ++c) { json << (c ? "," : "") << componentTop[c]; }
			json << "],\"places\":{";
			for (uint32_t p = 0; p < level_error::kPlaceCount; ++p)
			{
				json << (p ? "," : "") << "\"" << level_error::kPlaceNames[p] << "\":" << placeShare[p];
			}
			json << "},\"taus\":[";
			// §114.4: 粗い段(根の近く)も見るため k = 0(τ = 半径)から。
			for (int32_t k = 0; k <= 13; ++k)
			{
				const double tau{ radius * std::ldexp(1.0, -k) };
				uint64_t stored{ 0 }, truePosition{ 0 }, trueNormal{ 0 };
				float storedCutTrueMax{ 0.0f };
				for (uint32_t m = 0; m < clusterCount; ++m)
				{
					const MeshletCullInfo& info{ mesh.meshletCullInfo[m] };
					const double parent{ info.parentError > 1.0e30f ? std::numeric_limits<double>::infinity() : static_cast<double>(info.parentError) };
					if (static_cast<double>(info.lodError) <= tau && tau < parent)
					{
						stored += truth[m].triangles;
						storedCutTrueMax = std::max(storedCutTrueMax, truth[m].withNormal);
					}
					if (selfError(groupPosition, m) <= tau && tau < parentErrorOf(groupPosition, m)) { truePosition += truth[m].triangles; }
					if (selfError(groupNormal, m) <= tau && tau < parentErrorOf(groupNormal, m)) { trueNormal += truth[m].triangles; }
				}
				std::vector<uint32_t> direct(source.indices.size());
				float directError{ 0.0f };
				direct.resize(meshopt_simplifyWithAttributes(direct.data(), source.indices.data(), source.indices.size(), source.vertices[0].position,
					source.vertices.size(), sizeof(StaticMeshVertex), source.vertices[0].normal, sizeof(StaticMeshVertex), weights, 5, nullptr, 0,
					static_cast<float>(tau), flags, &directError));
				json << (k > 0 ? "," : "") << "{\"k\":" << k << ",\"tau\":" << tau << ",\"dag\":" << stored << ",\"truePosition\":" << truePosition
					<< ",\"trueNormal\":" << trueNormal << ",\"direct\":" << direct.size() / 3 << ",\"directError\":" << directError
					<< ",\"dagTrueMaxOverTau\":" << static_cast<double>(storedCutTrueMax) / tau << "}";
			}
			json << "]";

			// (2) 配置ごとの切り口と、選んだクラスタの本当のずれ ÷ T(重み × 三角形)。
			double placeWeight{ 0.0 }, storedTriangles{ 0.0 }, truePositionTriangles{ 0.0 }, trueNormalTriangles{ 0.0 };
			double histogramPosition[5]{}, histogramNormal[5]{}; // < 1/8, < 1/4, < 1/2, < 1, ≥ 1
			const auto bin = [](const double ratio) { return ratio < 0.125 ? 0 : ratio < 0.25 ? 1 : ratio < 0.5 ? 2 : ratio < 1.0 ? 3 : 4; };
			const auto placeIt{ places.find(assets[ai].first) };
			if (placeIt != places.end())
			{
				for (const Place& place : placeIt->second)
				{
					placeWeight += place.weight;
					for (uint32_t m = 0; m < clusterCount; ++m)
					{
						const MeshletCullInfo& info{ mesh.meshletCullInfo[m] };
						const double self{ ProjectPx(info.lodCenter, info.lodRadius, info.lodError, place.camera, lodScale) };
						const double parent{ ProjectPx(info.parentCenter, info.parentRadius, info.parentError > 1.0e30f ? 1.0e31 : info.parentError, place.camera, lodScale) };
						if (self <= threshold && parent > threshold)
						{
							const double w{ place.weight * truth[m].triangles };
							storedTriangles += w;
							histogramPosition[bin(ProjectPx(info.lodCenter, info.lodRadius, truth[m].position, place.camera, lodScale) / threshold)] += w;
							histogramNormal[bin(ProjectPx(info.lodCenter, info.lodRadius, truth[m].withNormal, place.camera, lodScale) / threshold)] += w;
						}
						const double parentInfinite{ mesh.meshletGroup[m] == kNoMeshletDagGroup ? 1.0e31 : 0.0 };
						const double selfP{ ProjectPx(info.lodCenter, info.lodRadius, selfError(groupPosition, m), place.camera, lodScale) };
						const double parentP{ ProjectPx(info.parentCenter, info.parentRadius, parentInfinite > 0.0 ? parentInfinite : parentErrorOf(groupPosition, m), place.camera, lodScale) };
						if (selfP <= threshold && parentP > threshold) { truePositionTriangles += place.weight * truth[m].triangles; }
						const double selfN{ ProjectPx(info.lodCenter, info.lodRadius, selfError(groupNormal, m), place.camera, lodScale) };
						const double parentN{ ProjectPx(info.parentCenter, info.parentRadius, parentInfinite > 0.0 ? parentInfinite : parentErrorOf(groupNormal, m), place.camera, lodScale) };
						if (selfN <= threshold && parentN > threshold) { trueNormalTriangles += place.weight * truth[m].triangles; }
					}
				}
			}
			json << ",\"placement\":{\"weight\":" << placeWeight << ",\"stored\":" << storedTriangles << ",\"truePosition\":" << truePositionTriangles
				<< ",\"trueNormal\":" << trueNormalTriangles << ",\"histPosition\":[";
			for (uint32_t b = 0; b < 5; ++b) { json << (b ? "," : "") << histogramPosition[b]; }
			json << "],\"histNormal\":[";
			for (uint32_t b = 0; b < 5; ++b) { json << (b ? "," : "") << histogramNormal[b]; }
			json << "]}";

			// (3) 段ごとのグループ境界(Lock)の位置と、継ぎ目・割れ・材質の境・開いた縁との重なり。
			std::vector<uint32_t> remap(mesh.vertices.size());
			meshopt_generatePositionRemap(remap.data(), &mesh.vertices[0].position[0], mesh.vertices.size(), sizeof(StaticMeshVertex));
			uint32_t maxGroupLevel{ 0 };
			for (const MeshletDagGroup& g : mesh.dagGroups) { maxGroupLevel = std::max(maxGroupLevel, g.level); }
			json << ",\"levels\":[";
			for (uint32_t level = 0; level <= maxGroupLevel && !mesh.dagGroups.empty(); ++level)
			{
				std::vector<uint32_t> owner(mesh.vertices.size(), UINT32_MAX), firstVertex(mesh.vertices.size(), UINT32_MAX), firstSlot(mesh.vertices.size(), UINT32_MAX);
				std::vector<uint8_t> border(mesh.vertices.size(), 0), uvSeam(mesh.vertices.size(), 0), normalSplit(mesh.vertices.size(), 0),
					material(mesh.vertices.size(), 0), used(mesh.vertices.size(), 0), open(mesh.vertices.size(), 0);
				std::map<uint64_t, uint32_t> edgeUse{};
				for (uint32_t g = 0; g < static_cast<uint32_t>(mesh.dagGroups.size()); ++g)
				{
					if (mesh.dagGroups[g].level != level) { continue; }
					for (const uint32_t m : mesh.dagGroups[g].members)
					{
						std::vector<uint32_t> tris{}, slots{};
						cluster_audit::AppendCluster(mesh, m, tris, slots);
						for (size_t t = 0; t + 2 < tris.size(); t += 3)
						{
							for (uint32_t k = 0; k < 3; ++k)
							{
								const uint32_t v{ tris[t + k] };
								const uint32_t p{ remap[v] };
								used[p] = 1;
								if (owner[p] == UINT32_MAX) { owner[p] = g; }
								else if (owner[p] != g) { border[p] = 1; }
								if (firstVertex[p] == UINT32_MAX) { firstVertex[p] = v; }
								else
								{
									const StaticMeshVertex& a{ mesh.vertices[firstVertex[p]] };
									const StaticMeshVertex& b{ mesh.vertices[v] };
									if (std::abs(a.uv[0] - b.uv[0]) > 1.0e-5f || std::abs(a.uv[1] - b.uv[1]) > 1.0e-5f) { uvSeam[p] = 1; }
									if (a.normal[0] * b.normal[0] + a.normal[1] * b.normal[1] + a.normal[2] * b.normal[2] < 0.9998f) { normalSplit[p] = 1; }
								}
								const uint32_t slot{ slots[t / 3] };
								if (firstSlot[p] == UINT32_MAX) { firstSlot[p] = slot; }
								else if (firstSlot[p] != slot) { material[p] = 1; }
								const uint32_t q{ remap[tris[t + (k + 1) % 3]] };
								++edgeUse[(uint64_t{ std::min(p, q) } << 32) | std::max(p, q)];
							}
						}
					}
				}
				for (const auto& [edge, count] : edgeUse)
				{
					if (count == 1) { open[static_cast<uint32_t>(edge >> 32)] = 1; open[static_cast<uint32_t>(edge & 0xFFFFFFFFu)] = 1; }
				}
				uint64_t positions{ 0 }, borders{ 0 }, borderUv{ 0 }, borderNormal{ 0 }, borderMaterial{ 0 }, borderOpen{ 0 }, uvs{ 0 }, normals{ 0 }, materials{ 0 };
				for (size_t p = 0; p < used.size(); ++p)
				{
					if (!used[p]) { continue; }
					++positions;
					uvs += uvSeam[p];
					normals += normalSplit[p];
					materials += material[p];
					if (border[p])
					{
						++borders;
						borderUv += uvSeam[p];
						borderNormal += normalSplit[p];
						borderMaterial += material[p];
						borderOpen += open[p];
					}
				}
				json << (level ? "," : "") << "{\"level\":" << level << ",\"positions\":" << positions << ",\"border\":" << borders << ",\"borderUv\":" << borderUv
					<< ",\"borderNormal\":" << borderNormal << ",\"borderMaterial\":" << borderMaterial << ",\"borderOpen\":" << borderOpen << ",\"uv\":" << uvs
					<< ",\"normal\":" << normals << ",\"material\":" << materials;
					// §114.4: この段のグループ(members = level)の誤差の分布と、段の誤差を決めた項の数(diagnostics.levels[level + 1] = この段の簡約)。
					{
						std::vector<float> errors{};
						uint64_t generatedTriangles{ 0 };
						for (const MeshletDagGroup& g : mesh.dagGroups)
						{
							if (g.level != level) { continue; }
							errors.push_back(g.error);
							for (const uint32_t m : g.generated) { generatedTriangles += (mesh.meshlets[m].counts >> 8) & 0xFFu; }
						}
						std::sort(errors.begin(), errors.end());
						json << ",\"groups\":" << errors.size() << ",\"generatedTriangles\":" << generatedTriangles;
						{
							std::vector<uint32_t> generatedAll{};
							for (const MeshletDagGroup& g : mesh.dagGroups) { if (g.level == level) { generatedAll.insert(generatedAll.end(), g.generated.begin(), g.generated.end()); } }
							double med{ 0.0 }, over{ 0.0 };
							UvStretchOf(mesh, generatedAll, med, over);
							json << ",\"uvMedianLog2\":" << med << ",\"uvOver4\":" << over;
							double fa{ 0.0 }, ta{ 0.0 };
							featureShareOf(generatedAll, fa, ta);
							json << ",\"featOut\":" << (ta > 0.0 ? fa / ta : 0.0) << ",\"featAreaRetained\":" << (lod0FeatureArea > 0.0 ? fa / lod0FeatureArea : 0.0);
						}
						if (!errors.empty())
						{
							json << ",\"errorMin\":" << errors.front() << ",\"errorMedian\":" << errors[errors.size() / 2] << ",\"errorMax\":" << errors.back();
						}
						if (level + 1 < diagnostics.levels.size())
						{
							const MeshletBuildLevelDiagnostics& d{ diagnostics.levels[level + 1] };
							json << ",\"stepSimplify\":" << d.stepErrorFromSimplify << ",\"stepSloppy\":" << d.stepErrorFromSloppy << ",\"stepEdgeCapped\":" << d.stepErrorEdgeCapped
								<< ",\"stepPrune\":" << d.stepErrorFromPrune << ",\"stepDiscontinuity\":" << d.stepErrorFromDiscontinuity << ",\"stepOther\":" << d.stepErrorOther
								<< ",\"stepErrorMax\":" << d.stepErrorMax << ",\"stepErrorMean\":" << (d.groupsProgressed ? d.stepErrorSum / static_cast<double>(d.groupsProgressed) : 0.0)
								<< ",\"groupsPruned\":" << d.groupsPruned << ",\"groupsProgressed\":" << d.groupsProgressed;
						}
					}
					json << "}";
			}
			json << "]";
			// §114.4: 段 2 以上のグループごとの詳細(誤差・子の最大 = 継承・球の半径・入力の箱の半対角)。
			json << ",\"groupDetail\":[";
			{
				bool first{ true };
				for (uint32_t g = 0; g < static_cast<uint32_t>(mesh.dagGroups.size()); ++g)
				{
					const MeshletDagGroup& group{ mesh.dagGroups[g] };
					if (group.level < 2) { continue; }
					float childMax{ 0.0f };
					uint64_t memberTriangles{ 0 }, generatedTriangles{ 0 };
					float lo[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
					for (const uint32_t m : group.members)
					{
						const uint32_t cg{ m < mesh.meshletChildGroup.size() ? mesh.meshletChildGroup[m] : kNoMeshletDagGroup };
						childMax = std::max(childMax, cg == kNoMeshletDagGroup ? 0.0f : mesh.dagGroups[cg].error);
						memberTriangles += (mesh.meshlets[m].counts >> 8) & 0xFFu;
						std::vector<uint32_t> tris{}, slots{};
						cluster_audit::AppendCluster(mesh, m, tris, slots);
						for (const uint32_t v : tris)
						{
							for (uint32_t k = 0; k < 3; ++k)
							{
								lo[k] = std::min(lo[k], mesh.vertices[v].position[k]);
								hi[k] = std::max(hi[k], mesh.vertices[v].position[k]);
							}
						}
					}
					for (const uint32_t m : group.generated) { generatedTriangles += (mesh.meshlets[m].counts >> 8) & 0xFFu; }
					const float halfDiag{ 0.5f * std::sqrt((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) + (hi[2] - lo[2]) * (hi[2] - lo[2])) };
					json << (first ? "" : ",") << "{\"group\":" << g << ",\"level\":" << group.level << ",\"members\":" << group.members.size()
						<< ",\"memberTriangles\":" << memberTriangles << ",\"generatedTriangles\":" << generatedTriangles << ",\"error\":" << group.error
						<< ",\"childMax\":" << childMax << ",\"radius\":" << group.radius << ",\"halfDiag\":" << halfDiag;
					{
						double medIn{ 0.0 }, overIn{ 0.0 }, medOut{ 0.0 }, overOut{ 0.0 };
						UvStretchOf(mesh, group.members, medIn, overIn);
						UvStretchOf(mesh, group.generated, medOut, overOut);
						json << ",\"uvOver4In\":" << overIn << ",\"uvOver4Out\":" << overOut << ",\"uvMedianOut\":" << medOut;
						double fIn{ 0.0 }, tIn{ 0.0 }, fOut{ 0.0 }, tOut{ 0.0 };
						featureShareOf(group.members, fIn, tIn);
						featureShareOf(group.generated, fOut, tOut);
						json << ",\"featIn\":" << (tIn > 0.0 ? fIn / tIn : 0.0) << ",\"featOut\":" << (tOut > 0.0 ? fOut / tOut : 0.0) << ",\"featAreaIn\":" << fIn << ",\"featAreaOut\":" << fOut;
					}
					json << "}";
					first = false;
				}
			}
			json << "]}";
			if (traceBoxSet)
			{
				std::ofstream tj{ outDir / (tag + "_" + assets[ai].second + "_trace.json") };
				tj << "[";
				for (size_t i = 0; i < traceSink.size(); ++i)
				{
					const MeshletBuildOptions::HoppeTraceEntry& e{ traceSink[i] };
					const HoppeCollapseTrace& t{ e.trace };
					tj << (i ? ",\n" : "\n") << "{\"level\":" << e.level << ",\"group\":" << e.group << ",\"inputTris\":" << e.inputTriangles << ",\"targetTris\":" << e.targetTriangles
						<< ",\"order\":" << t.order << ",\"a\":[" << t.a[0] << "," << t.a[1] << "," << t.a[2] << "],\"b\":[" << t.b[0] << "," << t.b[1] << "," << t.b[2]
						<< "],\"p\":[" << t.p[0] << "," << t.p[1] << "," << t.p[2] << "],\"cost\":" << t.cost << ",\"shape2\":" << t.shape2 << ",\"attribute2\":" << t.attribute2
						<< ",\"removed2\":" << t.removed2 << ",\"placement\":" << static_cast<uint32_t>(t.placement) << ",\"removal\":" << static_cast<uint32_t>(t.removal)
						<< ",\"wedgesA\":" << t.wedgesA << ",\"wedgesB\":" << t.wedgesB << ",\"gate\":" << t.optimalGate << ",\"optimalCost\":" << t.optimalCost << "}";
				}
				tj << "\n]\n";
			}
			if (dumpGeometry)
			{
				// 三角形 1 枚 = u32 × 4(作られた段・クラスタ・クラスタ内の三角形番号・材質の枠)+ 頂点 3 つ × float 14(位置 3・法線 3・UV0 2・UV1 2・色 4)。
				std::ofstream gb{ outDir / (tag + "_" + assets[ai].second + "_geom.bin"), std::ios::binary };
				const bool hasAttributes{ mesh.vertexAttributes.size() == mesh.vertices.size() };
				// クラスタごとの誤差球(MeshletCullInfo 48 B をそのまま。切り口の再現用)を <tag>_<資産>_cull.bin に。
				{
					std::ofstream cb{ outDir / (tag + "_" + assets[ai].second + "_cull.bin"), std::ios::binary };
					cb.write(reinterpret_cast<const char*>(mesh.meshletCullInfo.data()), static_cast<std::streamsize>(mesh.meshletCullInfo.size() * sizeof(MeshletCullInfo)));
				}
				for (uint32_t m = 0; m < clusterCount; ++m)
				{
					std::vector<uint32_t> triangles{};
					std::vector<uint32_t> slots{};
					cluster_audit::AppendCluster(mesh, m, triangles, slots);
					for (uint32_t t = 0; t < static_cast<uint32_t>(triangles.size() / 3); ++t)
					{
						const uint32_t header[4]{ level_error::CreatedLevelOf(mesh, m), m, t, t < slots.size() ? slots[t] : 0u };
						gb.write(reinterpret_cast<const char*>(header), sizeof(header));
						for (uint32_t k = 0; k < 3; ++k)
						{
							const uint32_t v{ triangles[t * 3 + k] };
							const StaticMeshVertex& vertex{ mesh.vertices[v] };
							float row[14]{ vertex.position[0], vertex.position[1], vertex.position[2], vertex.normal[0], vertex.normal[1], vertex.normal[2],
								vertex.uv[0], vertex.uv[1], 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f };
							if (hasAttributes)
							{
								const StaticMeshVertexAttributes& extra{ mesh.vertexAttributes[v] };
								row[8] = extra.uv1[0];
								row[9] = extra.uv1[1];
								for (uint32_t c = 0; c < 4; ++c)
								{
									row[10 + c] = static_cast<float>(extra.color0[c]) / 255.0f;
								}
							}
							gb.write(reinterpret_cast<const char*>(row), sizeof(row));
						}
					}
				}
			}
			std::printf("[dag91] %s R %.3f lod0 %zu clusters %u cook %.1fs placements %zu\n", assets[ai].second.c_str(), radius, lod0.triangles.size() / 3,
				clusterCount, cookSeconds, placeIt != places.end() ? placeIt->second.size() : size_t{ 0 });
			std::fflush(stdout);
		}
		json << "]}\n";
	}

	// §104: 返す誤差の値 対 画の差。VisBuffer の生ダンプ(r.VisBuffer.DumpRaw。payload / visibleList / instances.bin / meshRecords.bin / meshAssets.txt /
	// metadata.json の lod)を読み、可視スロットごとに「ランタイムが見た投影誤差 px」(自分の誤差球・親の誤差球。MeshletCull.slang の ProjectClusterErrorPx と
	// 同じ式)を出して slotError.bin に書く。画素ごとの結合(payload → スロット → この表、画の差は法線ビューの PNG)は外の Python(E:/Temp/tb/a104_err.py)。
	// 誤差球は元の資産を同じ印で cook し直して得る(cook は決定的。クラスタ数がメッシュ表と合わない資産は数えて除く)。
	// 依頼 Saved/MeshletErrorImageRequest.txt: `dump <ダンプのフォルダ>`(複数可)/ `variant <印>`(無し = 既定)/ `cooked <元の資産を引く Cooked>`(無し = Sandbox)/
	//   `keep <GUID> <r>`(その資産の LOD0 Keep Ratio。資産設定 StaticMeshAsset.Lod0KeepRatio の写し。§116.6)。
	//   動かす: --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.DISABLED_ErrorVsImage104
	namespace error_image
	{
		struct Lod final
		{
			std::array<double, 3> cameraPos{};
			std::array<double, 3> viewForward{};
			double lodScale{ 0.0 };
			double threshold{ 0.0 };
			bool ortho{ false };
		};

		// metadata.json の "lod" を素朴に読む(数値の並びは GBufferNode が書く順)。
		[[nodiscard]] bool ParseLod(const std::string& text, Lod& out)
		{
			const size_t at{ text.find("\"lod\":{") };
			if (at == std::string::npos) { return false; }
			const auto numbersAfter = [&](const char* key, double* values, const size_t count) -> bool
			{
				size_t pos{ text.find(key, at) };
				if (pos == std::string::npos) { return false; }
				pos += std::strlen(key);
				for (size_t i = 0; i < count; ++i)
				{
					while (pos < text.size() && (text[pos] == '[' || text[pos] == ',' || text[pos] == ':' || text[pos] == ' ')) { ++pos; }
					char* end{ nullptr };
					values[i] = std::strtod(text.c_str() + pos, &end);
					if (end == text.c_str() + pos) { return false; }
					pos = static_cast<size_t>(end - text.c_str());
				}
				return true;
			};
			if (!numbersAfter("\"cameraPos\"", out.cameraPos.data(), 3)) { return false; }
			if (!numbersAfter("\"viewForward\"", out.viewForward.data(), 3)) { return false; }
			if (!numbersAfter("\"lodScale\"", &out.lodScale, 1)) { return false; }
			if (!numbersAfter("\"lodPixelThreshold\"", &out.threshold, 1)) { return false; }
			out.ortho = text.find("\"orthoLod\":true", at) != std::string::npos;
			return true;
		}

		// MeshletCull.slang の ProjectClusterErrorPx の写し(double)。
		[[nodiscard]] double ProjectPx(const Lod& lod, const std::array<double, 3>& centerWorld, const double radiusWorld, const double errorWorld)
		{
			if (errorWorld <= 0.0 || lod.lodScale <= 0.0) { return 0.0; }
			if (!(errorWorld < 1.0e30)) { return std::numeric_limits<double>::infinity(); }
			if (lod.ortho) { return errorWorld * lod.lodScale; }
			const std::array<double, 3> offset{ centerWorld[0] - lod.cameraPos[0], centerWorld[1] - lod.cameraPos[1], centerWorld[2] - lod.cameraPos[2] };
			const double forwardLength{ std::sqrt(Dot(lod.viewForward, lod.viewForward)) };
			if (forwardLength <= 0.0) { return std::numeric_limits<double>::infinity(); }
			const std::array<double, 3> forward{ lod.viewForward[0] / forwardLength, lod.viewForward[1] / forwardLength, lod.viewForward[2] / forwardLength };
			const double roundingMargin{ 1.0 / 262144.0 };
			const double distanceScale{ std::max(std::max(std::abs(offset[0]), std::abs(offset[1])), std::abs(offset[2])) + radiusWorld };
			if (distanceScale <= 0.0) { return std::numeric_limits<double>::infinity(); }
			const double paddedRadius{ radiusWorld + distanceScale * roundingMargin };
			const double worldDepth{ Dot(offset, forward) };
			const double worldMinDepth{ worldDepth - paddedRadius };
			if (worldMinDepth <= 0.0) { return std::numeric_limits<double>::infinity(); }
			const std::array<double, 3> center{ offset[0] / distanceScale, offset[1] / distanceScale, offset[2] / distanceScale };
			const double radius{ paddedRadius / distanceScale };
			const double depth{ worldDepth / distanceScale };
			const double minDepth{ worldMinDepth / distanceScale };
			const std::array<double, 3> lateralVec{ center[0] - depth * forward[0], center[1] - depth * forward[1], center[2] - depth * forward[2] };
			const double lateral{ std::sqrt(Dot(lateralVec, lateralVec)) };
			const double depthProduct{ minDepth * (depth + radius) };
			const double tangentLength{ std::sqrt(depthProduct + lateral * lateral) };
			const double secMax{ (depth * tangentLength + lateral * radius) / depthProduct };
			return ((errorWorld / distanceScale) * lod.lodScale) * (secMax / minDepth) * (1.0 + roundingMargin);
		}

		struct InstanceGpu final // MeshletInstanceGpu(80B)と同じ並び
		{
			float model[16];
			uint32_t meshIndex, pickingId, flags, slotTableOffset;
		};
		static_assert(sizeof(InstanceGpu) == 80);

		struct SlotError final // slotError.bin の 1 行(32B)
		{
			float selfPx, parentPx;
			float level, triangles;
			uint32_t meshIndex, meshletIndex, instanceIndex, valid; // valid: 0 = 空 / 1 = 計算済み / 2 = 資産が無い・クラスタ数が合わない
		};
		static_assert(sizeof(SlotError) == 32);

		[[nodiscard]] std::vector<char> ReadAll(const std::filesystem::path& path)
		{
			std::ifstream in{ path, std::ios::binary };
			return std::vector<char>{ std::istreambuf_iterator<char>{ in }, std::istreambuf_iterator<char>{} };
		}
	}

	TEST(MeshletProxyMetric, DISABLED_ErrorVsImage104)
	{
		using namespace error_image;
		const std::filesystem::path cookedDirDefault{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDirDefault.empty());
		const std::filesystem::path savedDir{ cookedDirDefault.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletErrorImageRequest.txt" };
		ASSERT_TRUE(request) << "MeshletErrorImageRequest.txt が無い";
		std::vector<std::filesystem::path> dumps{};
		std::string variant{};
		std::filesystem::path cookedDir{ cookedDirDefault };
		std::map<std::string, float> keepOf{}; // §116.6: `keep <GUID> <r>` = その資産の LOD0 Keep Ratio(資産設定の写し。cook は C# の値を読めないので依頼で渡す)
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream in{ line };
			std::string kind{};
			if (!(in >> kind)) { continue; }
			std::string rest{};
			std::getline(in >> std::ws, rest);
			if (kind == "dump") { dumps.emplace_back(std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) }); }
			else if (kind == "variant") { variant = rest; }
			else if (kind == "keep")
			{
				std::istringstream fields{ rest };
				std::string guid{};
				float ratio{ 1.0f };
				if (fields >> guid >> ratio) { keepOf[guid] = ratio; }
			}
			else if (kind == "cooked") { cookedDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } }; }
		}
		ASSERT_FALSE(dumps.empty()) << "dump <フォルダ> の行が無い";
		MeshletBuildOptions options{};
		if (!variant.empty() && variant != "-")
		{
			std::string_view rest{ variant };
			while (!rest.empty())
			{
				const size_t plus{ rest.find('+') };
				const std::string_view token{ rest.substr(0, plus) };
				ASSERT_TRUE(token.empty() || ApplyMeshletBuildVariantToken(options, token)) << "知らない印: " << std::string{ token };
				rest = plus == std::string_view::npos ? std::string_view{} : rest.substr(plus + 1);
			}
		}
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		ASSERT_FALSE(sources.empty()) << "元の資産が無い: " << cookedDir.string();

		// 資産 GUID → cook し直した誤差球(ダンプをまたいで使い回す)。
		struct Cooked final
		{
			std::vector<MeshletCullInfo> cullInfo{};
			std::vector<float> level{};
			std::vector<float> triangles{};
		};
		std::map<std::string, Cooked> cooked{};
		uint32_t cookFailures{ 0 }, pagedAssets{ 0 };
		const auto cookOf = [&](const std::string& guid) -> const Cooked*
		{
			if (const auto it{ cooked.find(guid) }; it != cooked.end()) { return it->second.cullInfo.empty() ? nullptr : &it->second; }
			Cooked& out{ cooked[guid] };
			const auto found{ sources.find(guid) };
			RenderMeshData mesh{};
			if (found == sources.end() || !hoppe_audit::LoadCookInput(found->second, mesh))
			{
				++cookFailures;
				return nullptr;
			}
			MeshletBuildOptions local{ options };
			if (const auto keep{ keepOf.find(guid) }; keep != keepOf.end()) { local.lod0KeepRatio = keep->second; } // 資産設定 Lod0KeepRatio(§116.6)
			BuildMeshlets(mesh, local);
			// ページ化メッシュ(MeshStreaming.md §4.1。書き出しの既定 enableStreaming = true)はクラスタの並びが変わる(新番号 → 元番号 = sourceClusterOf)。
			// GPU の meshletIndex は新番号なので、同じ並びに直す。ページ化しないメッシュは恒等。
			MeshStreamingLayout layout{};
			std::string layoutError{};
			if (!BuildMeshStreamingLayout(mesh, MeshStreamingBuildOptions{}, layout, &layoutError))
			{
				std::printf("[err104] ページ化の計算に失敗 %s: %s\n", guid.c_str(), layoutError.c_str());
				++cookFailures;
				return nullptr;
			}
			std::vector<uint32_t> source(mesh.meshlets.size());
			for (uint32_t m = 0; m < source.size(); ++m) { source[m] = m; }
			if (layout.paged) { source = layout.sourceClusterOf; }
			out.cullInfo.resize(source.size());
			out.level.resize(source.size(), 0.0f);
			out.triangles.resize(source.size(), 0.0f);
			for (size_t n = 0; n < source.size(); ++n)
			{
				const size_t m{ source[n] };
				out.cullInfo[n] = mesh.meshletCullInfo[m];
				out.triangles[n] = static_cast<float>((mesh.meshlets[m].counts >> 8) & 0xFFu);
				const uint32_t child{ m < mesh.meshletChildGroup.size() ? mesh.meshletChildGroup[m] : kNoMeshletDagGroup };
				out.level[n] = child == kNoMeshletDagGroup ? 0.0f : static_cast<float>(mesh.dagGroups[child].level + 1);
			}
			if (layout.paged) { ++pagedAssets; }
			return out.cullInfo.empty() ? nullptr : &out;
		};

		for (const std::filesystem::path& dump : dumps)
		{
			const std::vector<char> meta{ ReadAll(dump / "metadata.json") };
			ASSERT_FALSE(meta.empty()) << dump.string();
			Lod lod{};
			ASSERT_TRUE(ParseLod(std::string{ meta.begin(), meta.end() }, lod)) << "metadata.json に lod が無い: " << dump.string();
			const std::vector<char> instanceBytes{ ReadAll(dump / "instances.bin") };
			const std::vector<char> visibleBytes{ ReadAll(dump / "visibleList.bin") };
			ASSERT_FALSE(instanceBytes.empty() && visibleBytes.empty()) << dump.string();
			const size_t instanceCount{ instanceBytes.size() / sizeof(InstanceGpu) };
			const size_t slotCount{ visibleBytes.size() / 8 };
			// メッシュ表の番号 → 資産 GUID・クラスタ数。
			struct MeshRow final { std::string guid{}; uint32_t total{ 0 }; };
			std::vector<MeshRow> meshRows{};
			{
				std::ifstream assets{ dump / "meshAssets.txt" };
				ASSERT_TRUE(assets) << dump.string();
				std::string row{};
				while (std::getline(assets, row))
				{
					std::istringstream in{ row };
					uint32_t index{ 0 }, generation{ 0 }, total{ 0 };
					std::string guid{};
					if (!(in >> index >> guid >> generation >> total)) { continue; }
					if (meshRows.size() <= index) { meshRows.resize(size_t{ index } + 1); }
					meshRows[index] = MeshRow{ guid, total };
				}
			}
			std::vector<SlotError> rows(slotCount);
			uint32_t computed{ 0 }, unknownAsset{ 0 }, countMismatch{ 0 };
			std::map<std::string, uint32_t> mismatched{};
			for (size_t slot = 0; slot < slotCount; ++slot)
			{
				uint32_t pair[2]{};
				std::memcpy(pair, visibleBytes.data() + slot * 8, 8);
				SlotError& row{ rows[slot] };
				row.instanceIndex = pair[0];
				row.meshletIndex = pair[1];
				if (pair[0] >= instanceCount) { continue; }
				InstanceGpu instance{};
				std::memcpy(&instance, instanceBytes.data() + size_t{ pair[0] } * sizeof(InstanceGpu), sizeof(InstanceGpu));
				row.meshIndex = instance.meshIndex;
				if (instance.meshIndex == 0 || instance.meshIndex >= meshRows.size()) { continue; }
				const MeshRow& meshRow{ meshRows[instance.meshIndex] };
				if (pair[1] >= meshRow.total) { continue; }
				const Cooked* const cook{ meshRow.guid == "-" ? nullptr : cookOf(meshRow.guid) };
				if (cook == nullptr) { row.valid = 2; ++unknownAsset; continue; }
				if (cook->cullInfo.size() != meshRow.total)
				{
					row.valid = 2;
					++countMismatch;
					++mismatched[meshRow.guid];
					continue;
				}
				const MeshletCullInfo& info{ cook->cullInfo[pair[1]] };
				// maxScale = 列の最大長(MeshletGpuScene.slang のローダと同じ)。TransformPoint = model × [p, 1]。
				const float* const m{ instance.model };
				double maxScale{ 0.0 };
				for (uint32_t c = 0; c < 3; ++c)
				{
					maxScale = std::max(maxScale, std::sqrt(double{ m[c * 4] } * m[c * 4] + double{ m[c * 4 + 1] } * m[c * 4 + 1] + double{ m[c * 4 + 2] } * m[c * 4 + 2]));
				}
				const auto transform = [&](const float* p) -> std::array<double, 3>
				{
					return { m[0] * double{ p[0] } + m[4] * double{ p[1] } + m[8] * double{ p[2] } + m[12],
						m[1] * double{ p[0] } + m[5] * double{ p[1] } + m[9] * double{ p[2] } + m[13],
						m[2] * double{ p[0] } + m[6] * double{ p[1] } + m[10] * double{ p[2] } + m[14] };
				};
				row.selfPx = static_cast<float>(ProjectPx(lod, transform(info.lodCenter), info.lodRadius * maxScale, info.lodError * maxScale));
				row.parentPx = info.parentError > 1.0e30f ? std::numeric_limits<float>::infinity()
					: static_cast<float>(ProjectPx(lod, transform(info.parentCenter), info.parentRadius * maxScale, info.parentError * maxScale));
				row.level = cook->level[pair[1]];
				row.triangles = cook->triangles[pair[1]];
				row.valid = 1;
				++computed;
			}
			std::ofstream out{ dump / "slotError.bin", std::ios::binary };
			ASSERT_TRUE(out) << dump.string();
			out.write(reinterpret_cast<const char*>(rows.data()), static_cast<std::streamsize>(rows.size() * sizeof(SlotError)));
			std::printf("[err104] %s: slots %zu computed %u unknownAsset %u countMismatch %u (meshes %zu) cookFailures %u paged %u T %.3f lodScale %.1f\n",
				dump.filename().string().c_str(), slotCount, computed, unknownAsset, countMismatch, mismatched.size(), cookFailures, pagedAssets, lod.threshold, lod.lodScale);
			for (const auto& [guid, count] : mismatched) { std::printf("[err104]   mismatch %s slots %u\n", guid.c_str(), count); }
			std::fflush(stdout);
		}
	}

	// §107: 1 資産で「同等の品質で UE が省き Zen が残している三角形がどこか」を直接比べる(UE は書き出しの観察だけ)。
	// 入力: Zen = 元の資産を既定の印で cook した DAG の切り口(資産ローカルの τ: lodError ≤ τ < parentError。LOD0 = τ 0)、UE = 段の書き出し(whole_lod の外のメッシュ)。
	// 物差し: 14 方向(6 軸 + 8 対角)の正射影を CPU でラスタし(深度つき・頂点法線を補間)、参照 = Zen の LOD0 と比べる。画素の差 = 失った(参照にあって出力に無い)+ 増えた +
	//   両方にあって法線の角度が閾値(5° / 15°)を超える。差の画素は参照の LOD0 三角形の部位(level_error::ClassifyLod0: 小さな部品 / 開いた縁 / 材質の境 / UV / 法線の継ぎ目 / 面)と、
	//   参照の被覆の縁(2 px 以内)か内側か、で分ける。三角形は重心に最も近い LOD0 三角形の部位へ振る。
	// 依頼 Saved/MeshletUeRegionRequest.txt: `asset <名前> <GUID> <UE の bin の dir> <UE の名前>` × n・`resolution <n>`(既定 1024)・`variant <印>`。出力 Saved/MeshletUeRegion.json。
	//   動かす: --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.DISABLED_UeZenRegionCompare107
	namespace ue_region
	{
		using level_error::kPlaceCount;

		struct Raster final
		{
			uint32_t width{ 0 }, height{ 0 };
			std::vector<float> depth{};      // 視線方向の値(小さい = 手前)
			std::vector<uint32_t> triangle{}; // 0xFFFFFFFF = 無し
			std::vector<float> normal{};     // 3 / 画素
			[[nodiscard]] bool Covered(const size_t i) const { return triangle[i] != 0xFFFFFFFFu; }
		};

		struct View final
		{
			std::array<double, 3> dir{}, u{}, v{};
			double originU{ 0.0 }, originV{ 0.0 }, pixel{ 1.0 };
			uint32_t width{ 0 }, height{ 0 };
		};

		[[nodiscard]] std::array<double, 3> Normalize3(std::array<double, 3> a)
		{
			const double l{ std::sqrt(Dot(a, a)) };
			if (l > 0.0) { a[0] /= l; a[1] /= l; a[2] /= l; }
			return a;
		}
		[[nodiscard]] std::array<double, 3> Cross3(const std::array<double, 3>& a, const std::array<double, 3>& b)
		{
			return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
		}

		// 参照の頂点の箱から視点の枠を決める(全候補で同じ枠)。
		[[nodiscard]] View ViewOf(const std::array<double, 3>& dirIn, const RenderMeshData& mesh, const std::vector<uint32_t>& reference, const uint32_t resolution)
		{
			View view{};
			view.dir = Normalize3(dirIn);
			const std::array<double, 3> helper{ std::abs(view.dir[1]) < 0.9 ? std::array<double, 3>{ 0.0, 1.0, 0.0 } : std::array<double, 3>{ 1.0, 0.0, 0.0 } };
			view.u = Normalize3(Cross3(helper, view.dir));
			view.v = Cross3(view.dir, view.u);
			double minU{ DBL_MAX }, maxU{ -DBL_MAX }, minV{ DBL_MAX }, maxV{ -DBL_MAX };
			for (const uint32_t vertex : reference)
			{
				const float* const p{ mesh.vertices[vertex].position };
				const std::array<double, 3> q{ p[0], p[1], p[2] };
				minU = std::min(minU, Dot(q, view.u)); maxU = std::max(maxU, Dot(q, view.u));
				minV = std::min(minV, Dot(q, view.v)); maxV = std::max(maxV, Dot(q, view.v));
			}
			const double extent{ std::max(std::max(maxU - minU, maxV - minV), 1.0e-6) };
			view.pixel = extent / static_cast<double>(resolution - 4);
			view.originU = minU - 2.0 * view.pixel;
			view.originV = minV - 2.0 * view.pixel;
			view.width = view.height = resolution;
			return view;
		}

		void Rasterize(const RenderMeshData& mesh, const std::vector<uint32_t>& indices, const View& view, Raster& out)
		{
			out.width = view.width; out.height = view.height;
			const size_t count{ static_cast<size_t>(view.width) * view.height };
			out.depth.assign(count, FLT_MAX);
			out.triangle.assign(count, 0xFFFFFFFFu);
			out.normal.assign(count * 3, 0.0f);
			for (size_t t = 0; t + 2 < indices.size(); t += 3)
			{
				double sx[3], sy[3], sz[3]; float nrm[3][3];
				std::array<double, 3> pos[3]{};
				for (uint32_t k = 0; k < 3; ++k)
				{
					const StaticMeshVertex& vert{ mesh.vertices[indices[t + k]] };
					const std::array<double, 3> q{ vert.position[0], vert.position[1], vert.position[2] };
					pos[k] = q;
					sx[k] = (Dot(q, view.u) - view.originU) / view.pixel;
					sy[k] = (Dot(q, view.v) - view.originV) / view.pixel;
					sz[k] = Dot(q, view.dir);
				}
				// 法線は面の法線(幾何)。頂点法線は UE の書き出しと Zen で作り方(スムージング)が違い、最細の段でも 26% の画素が 5° を超えて比べられない。
				{
					const std::array<double, 3> e1{ pos[1][0] - pos[0][0], pos[1][1] - pos[0][1], pos[1][2] - pos[0][2] };
					const std::array<double, 3> e2{ pos[2][0] - pos[0][0], pos[2][1] - pos[0][1], pos[2][2] - pos[0][2] };
					const std::array<double, 3> n{ Normalize3(Cross3(e1, e2)) };
					for (uint32_t k = 0; k < 3; ++k) { for (uint32_t c = 0; c < 3; ++c) { nrm[k][c] = static_cast<float>(n[c]); } }
				}
				const double area{ (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]) };
				if (std::abs(area) < 1.0e-12) { continue; }
				const int32_t x0{ std::max(0, static_cast<int32_t>(std::floor(std::min({ sx[0], sx[1], sx[2] })))) };
				const int32_t x1{ std::min(static_cast<int32_t>(view.width) - 1, static_cast<int32_t>(std::ceil(std::max({ sx[0], sx[1], sx[2] })))) };
				const int32_t y0{ std::max(0, static_cast<int32_t>(std::floor(std::min({ sy[0], sy[1], sy[2] })))) };
				const int32_t y1{ std::min(static_cast<int32_t>(view.height) - 1, static_cast<int32_t>(std::ceil(std::max({ sy[0], sy[1], sy[2] })))) };
				for (int32_t y = y0; y <= y1; ++y)
				{
					for (int32_t x = x0; x <= x1; ++x)
					{
						const double px{ x + 0.5 }, py{ y + 0.5 };
						double w0{ ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) / area };
						double w1{ ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) / area };
						double w2{ 1.0 - w0 - w1 };
						if (w0 < -1.0e-9 || w1 < -1.0e-9 || w2 < -1.0e-9) { continue; }
						const float z{ static_cast<float>(w0 * sz[0] + w1 * sz[1] + w2 * sz[2]) };
						const size_t i{ static_cast<size_t>(y) * view.width + x };
						if (z < out.depth[i])
						{
							out.depth[i] = z;
							out.triangle[i] = static_cast<uint32_t>(t / 3);
							for (uint32_t c = 0; c < 3; ++c)
							{
								out.normal[i * 3 + c] = static_cast<float>(w0 * nrm[0][c] + w1 * nrm[1][c] + w2 * nrm[2][c]);
							}
						}
					}
				}
			}
		}

		// 参照の被覆の縁(2 px 以内に被覆の無い画素がある)。
		[[nodiscard]] std::vector<uint8_t> EdgeMaskOf(const Raster& reference)
		{
			std::vector<uint8_t> edge(reference.triangle.size(), 0);
			const int32_t w{ static_cast<int32_t>(reference.width) }, h{ static_cast<int32_t>(reference.height) };
			for (int32_t y = 0; y < h; ++y)
			{
				for (int32_t x = 0; x < w; ++x)
				{
					const size_t i{ static_cast<size_t>(y) * w + x };
					if (!reference.Covered(i)) { continue; }
					bool gapNearby{ false }; // near は Windows のマクロ
					for (int32_t dy = -2; dy <= 2 && !gapNearby; ++dy)
					{
						for (int32_t dx = -2; dx <= 2 && !gapNearby; ++dx)
						{
							const int32_t nx{ x + dx }, ny{ y + dy };
							gapNearby = nx < 0 || ny < 0 || nx >= w || ny >= h || !reference.Covered(static_cast<size_t>(ny) * w + nx);
						}
					}
					edge[i] = gapNearby ? 1 : 0;
				}
			}
			return edge;
		}

		struct Tally final
		{
			uint64_t refPx{ 0 }, lost{ 0 }, gained{ 0 }, both{ 0 }, angle5{ 0 }, angle15{ 0 }, triangles{ 0 };
		};
		struct Result final
		{
			Tally total{};
			std::array<Tally, kPlaceCount> byPlace{};
			std::array<Tally, 2> byEdge{}; // 0 = 内側・1 = 縁
		};

		void Compare(const Raster& reference, const Raster& output, const std::vector<uint32_t>& refPlace, const std::vector<uint32_t>& outPlace,
			const std::vector<uint8_t>& edge, Result& result)
		{
			for (size_t i = 0; i < reference.triangle.size(); ++i)
			{
				const bool r{ reference.Covered(i) }, o{ output.Covered(i) };
				if (!r && !o) { continue; }
				const uint32_t place{ r ? refPlace[reference.triangle[i]] : outPlace[output.triangle[i]] };
				const uint32_t edgeIndex{ r ? edge[i] : 1u }; // 増えた画素は縁の扱い
				Tally* const tallies[3]{ &result.total, &result.byPlace[place], &result.byEdge[edgeIndex] };
				for (Tally* const t : tallies)
				{
					if (r) { ++t->refPx; }
					if (r && !o) { ++t->lost; }
					else if (!r && o) { ++t->gained; }
					else
					{
						++t->both;
						double d{ 0.0 };
						for (uint32_t c = 0; c < 3; ++c) { d += static_cast<double>(reference.normal[i * 3 + c]) * output.normal[i * 3 + c]; }
						d = std::clamp(std::abs(d), 0.0, 1.0); // 面の向き(表裏)は問わない
						const double degrees{ std::acos(d) * 180.0 / static_cast<double>(Math::Pi) };
						if (degrees > 10.0) { ++t->angle5; }  // 欄の名前は angle5 / angle15 のまま(= 10° / 25°)
						if (degrees > 25.0) { ++t->angle15; }
					}
				}
			}
		}

		void WriteTally(std::ostream& json, const Tally& t)
		{
			json << "{\"refPx\":" << t.refPx << ",\"lost\":" << t.lost << ",\"gained\":" << t.gained << ",\"both\":" << t.both << ",\"angle5\":" << t.angle5
				<< ",\"angle15\":" << t.angle15 << ",\"tris\":" << t.triangles << '}';
		}
	}

	// §108: 輪が残る原因に DAG の境界固定がどれだけ寄与するか(街灯 1 本・局所診断)。
	// 依頼 Saved/MeshletRingLockRequest.txt: `asset <名前> <GUID>`・`region <軸 0/1/2> <lo> <hi>`(箱に対する割合。籠 = Y の上側)・`outdir <dir>`・`variant <印>`・
	//   `levels <L>[,<L>...]`(X/Y を試す段 = グループの段 L の簡約。省略 = 1,2,3)・`resolution <n>`。
	// 1. 段ごとに、領域に触れるグループの「簡約前の入力(members の三角形)・固定(cook と同じ LockGroupBorders の再計算 = グループ間で位置を共有する頂点)」を書き出す。
	// 2. 段の出力(generated)の領域内の辺を、法線の継ぎ目 / UV の継ぎ目 / 材質の境 / 開いた縁 / DAG 境界(両端が固定)で分けて数える。
	// 3. 領域に触れる隣接グループをまとめ、同じ入力から X(元のグループ間境界の固定を残す)/ Y(まとめた内側の DAG 境界の固定だけ外す。外周は固定)を同じ API・重み・
	//    フラグ・目標(各グループの目標の和)で 1 回簡約する。4. 段 L+1 の全体の出力の該当クラスタを X / Y で置き換え、14 方向のラスタで比べる。
	//   動かす: --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.DISABLED_RingLockDiagnosis108
	TEST(MeshletProxyMetric, DISABLED_RingLockDiagnosis108)
	{
		using namespace ue_region;
		using level_error::Cut;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletRingLockRequest.txt" };
		ASSERT_TRUE(request) << "MeshletRingLockRequest.txt が無い";
		std::string name{}, guid{}, variant{}, line{};
		uint32_t axis{ 1 };
		double regionLo{ 0.82 }, regionHi{ 1.01 };
		uint32_t resolution{ 1024 };
		std::vector<uint32_t> levels{ 1, 2, 3 };
		std::filesystem::path outDir{};
		while (std::getline(request, line))
		{
			std::istringstream in{ line.substr(0, line.find('#')) };
			std::string kind{};
			if (!(in >> kind)) { continue; }
			if (kind == "asset") { ASSERT_TRUE(in >> name >> guid) << line; }
			else if (kind == "region") { ASSERT_TRUE(in >> axis >> regionLo >> regionHi) << line; }
			else if (kind == "outdir") { std::string rest{}; std::getline(in >> std::ws, rest); outDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } }; }
			else if (kind == "variant") { in >> variant; }
			else if (kind == "resolution") { ASSERT_TRUE(in >> resolution); }
			else if (kind == "levels")
			{
				std::string list{}; ASSERT_TRUE(in >> list); levels.clear();
				std::istringstream items{ list }; std::string item{};
				while (std::getline(items, item, ',')) { if (!item.empty()) { levels.push_back(static_cast<uint32_t>(std::strtoul(item.c_str(), nullptr, 10))); } }
			}
			else { FAIL() << "知らない行: " << line; }
		}
		ASSERT_FALSE(guid.empty());
		ASSERT_FALSE(outDir.empty());
		std::filesystem::create_directories(outDir);
		MeshletBuildOptions options{};
		if (!variant.empty() && variant != "-")
		{
			std::string_view rest{ variant };
			while (!rest.empty())
			{
				const size_t plus{ rest.find('+') };
				const std::string_view token{ rest.substr(0, plus) };
				ASSERT_TRUE(token.empty() || ApplyMeshletBuildVariantToken(options, token)) << "知らない印: " << std::string{ token };
				rest = plus == std::string_view::npos ? std::string_view{} : rest.substr(plus + 1);
			}
		}
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		const auto found{ sources.find(guid) };
		ASSERT_TRUE(found != sources.end()) << guid;
		RenderMeshData mesh{};
		ASSERT_TRUE(hoppe_audit::LoadCookInput(found->second, mesh)) << found->second.string();
		MeshletBuildDiagnostics diagnostics{};
		options.diagnostics = &diagnostics;
		BuildMeshlets(mesh, options);
		const size_t vertexCount{ mesh.vertices.size() };
		std::ofstream log{ outDir / "diagnosis.log" };
		ASSERT_TRUE(log);
		const auto out = [&](const std::string& text) { std::printf("%s", text.c_str()); log << text; std::fflush(stdout); };
		out("[ring108] asset " + name + " guid " + guid + " variant " + (variant.empty() ? "-" : variant) + " lod0Tris " + std::to_string(mesh.indices.size() / 3)
			+ " vertices " + std::to_string(vertexCount) + "\n");
		for (size_t L = 0; L < diagnostics.levels.size(); ++L)
		{
			const MeshletBuildLevelDiagnostics& d{ diagnostics.levels[L] };
			out("[ring108] level " + std::to_string(L) + " groups " + std::to_string(d.groups) + " progressed " + std::to_string(d.groupsProgressed) + " carried(noProgress/tooSmall/empty) "
				+ std::to_string(d.groupsCarriedNoProgress) + "/" + std::to_string(d.groupsCarriedTooSmall) + "/" + std::to_string(d.groupsCarriedEmptyEmit)
				+ " sloppyAdopted " + std::to_string(d.groupsSloppyAdopted) + " pruned " + std::to_string(d.groupsPruned) + " inputTris " + std::to_string(d.inputTriangles)
				+ " target " + std::to_string(d.targetTriangles) + " simplified " + std::to_string(d.simplifiedTriangles) + " final " + std::to_string(d.finalTriangles) + "\n");
		}
		// 位置の代表(cook と同じ)。
		std::vector<uint32_t> positionRemap(vertexCount);
		meshopt_generatePositionRemap(positionRemap.data(), &mesh.vertices[0].position[0], vertexCount, sizeof(StaticMeshVertex));
		// 継ぎ目の種類(位置ごと。LOD0 から)。
		const Cut lod0{ level_error::CutAtLevel(mesh, 0) };
		std::vector<uint8_t> uvSeam(vertexCount, 0), normalSeam(vertexCount, 0), materialSeam(vertexCount, 0), openBorder(vertexCount, 0);
		{
			std::map<uint32_t, std::vector<uint32_t>> wedges{};
			std::map<uint32_t, uint32_t> firstSlot{};
			std::map<uint64_t, uint32_t> edgeUse{};
			for (size_t t = 0; t < lod0.triangles.size() / 3; ++t)
			{
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t v{ lod0.triangles[t * 3 + k] };
					const uint32_t p{ positionRemap[v] };
					wedges[p].push_back(v);
					auto it{ firstSlot.find(p) };
					if (it == firstSlot.end()) { firstSlot[p] = lod0.slots[t]; }
					else if (it->second != lod0.slots[t]) { materialSeam[p] = 1; }
					const uint32_t a{ p }, b{ positionRemap[lod0.triangles[t * 3 + (k + 1) % 3]] };
					++edgeUse[(uint64_t{ std::min(a, b) } << 32) | std::max(a, b)];
				}
			}
			for (const auto& [p, list] : wedges)
			{
				const StaticMeshVertex& a{ mesh.vertices[list.front()] };
				for (const uint32_t v : list)
				{
					const StaticMeshVertex& b{ mesh.vertices[v] };
					if (std::abs(a.uv[0] - b.uv[0]) > 1.0e-5f || std::abs(a.uv[1] - b.uv[1]) > 1.0e-5f) { uvSeam[p] = 1; }
					if (a.normal[0] * b.normal[0] + a.normal[1] * b.normal[1] + a.normal[2] * b.normal[2] < 0.9998f) { normalSeam[p] = 1; }
				}
			}
			for (const auto& [edge, count] : edgeUse)
			{
				if (count == 1) { openBorder[static_cast<uint32_t>(edge >> 32)] = 1; openBorder[static_cast<uint32_t>(edge & 0xFFFFFFFFu)] = 1; }
			}
		}
		// 領域(箱の割合)。
		float lo[3]{ FLT_MAX, FLT_MAX, FLT_MAX }, hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
		for (const StaticMeshVertex& v : mesh.vertices) { for (uint32_t k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], v.position[k]); hi[k] = std::max(hi[k], v.position[k]); } }
		const auto inRegion = [&](const uint32_t* tri)
		{
			double c{ 0.0 };
			for (uint32_t k = 0; k < 3; ++k) { c += mesh.vertices[tri[k]].position[axis] / 3.0; }
			const double f{ (c - lo[axis]) / std::max(1.0e-9, static_cast<double>(hi[axis] - lo[axis])) };
			return f >= regionLo && f <= regionHi;
		};
		// 段 L のグループ一覧(members の段 = L)。cook の LockGroupBorders の再計算: 段 L の入力クラスタ(全グループの members)で位置を複数グループが共有 = 境界。
		// 持ち越しでグループに属さないクラスタは数えられない(dagGroups に無い)ので、その境界は見逃す(保守側 = 固定を少なく見積もる)。
		struct LevelInfo final
		{
			std::vector<uint32_t> groups{};            // dagGroups の番号
			std::vector<uint8_t> border{};             // 位置ごと: DAG 境界(複数グループで共有)
			std::vector<uint32_t> groupOfPosition{};   // 位置 → 最初に見たグループ(境界でない位置の所属)
		};
		const auto levelInfoOf = [&](const uint32_t L)
		{
			LevelInfo info{};
			info.border.assign(vertexCount, 0);
			info.groupOfPosition.assign(vertexCount, 0xFFFFFFFFu);
			for (uint32_t g = 0; g < mesh.dagGroups.size(); ++g)
			{
				if (mesh.dagGroups[g].level != L) { continue; }
				info.groups.push_back(g);
				for (const uint32_t m : mesh.dagGroups[g].members)
				{
					std::vector<uint32_t> tris{}, slots{};
					cluster_audit::AppendCluster(mesh, m, tris, slots);
					for (const uint32_t v : tris)
					{
						const uint32_t p{ positionRemap[v] };
						if (info.groupOfPosition[p] == 0xFFFFFFFFu) { info.groupOfPosition[p] = g; }
						else if (info.groupOfPosition[p] != g) { info.border[p] = 1; }
					}
				}
			}
			return info;
		};
		const auto groupTriangles = [&](const uint32_t g, const bool generated)
		{
			std::vector<uint32_t> tris{}, slots{};
			for (const uint32_t m : (generated ? mesh.dagGroups[g].generated : mesh.dagGroups[g].members)) { cluster_audit::AppendCluster(mesh, m, tris, slots); }
			return tris;
		};
		// 辺の分類(段の出力の領域内)。
		struct EdgeTally final { uint64_t edges{ 0 }, dagLocked{ 0 }, normal{ 0 }, uv{ 0 }, material{ 0 }, open{ 0 }, seamAndLocked{ 0 }, seamFree{ 0 }, plain{ 0 }; };
		const auto tallyEdges = [&](const std::vector<uint32_t>& tris, const std::vector<uint8_t>& border)
		{
			EdgeTally t{};
			std::set<uint64_t> seen{};
			for (size_t i = 0; i + 2 < tris.size(); i += 3)
			{
				if (!inRegion(&tris[i])) { continue; }
				for (uint32_t k = 0; k < 3; ++k)
				{
					const uint32_t a{ positionRemap[tris[i + k]] }, b{ positionRemap[tris[i + (k + 1) % 3]] };
					const uint64_t key{ (uint64_t{ std::min(a, b) } << 32) | std::max(a, b) };
					if (!seen.insert(key).second) { continue; }
					++t.edges;
					const bool locked{ border[a] != 0 && border[b] != 0 };
					const bool seam{ (normalSeam[a] != 0 && normalSeam[b] != 0) || (uvSeam[a] != 0 && uvSeam[b] != 0) };
					t.dagLocked += locked ? 1u : 0u;
					t.normal += (normalSeam[a] != 0 && normalSeam[b] != 0) ? 1u : 0u;
					t.uv += (uvSeam[a] != 0 && uvSeam[b] != 0) ? 1u : 0u;
					t.material += (materialSeam[a] != 0 && materialSeam[b] != 0) ? 1u : 0u;
					t.open += (openBorder[a] != 0 && openBorder[b] != 0) ? 1u : 0u;
					if (seam && locked) { ++t.seamAndLocked; }
					else if (seam) { ++t.seamFree; }
					else if (!locked) { ++t.plain; }
				}
			}
			return t;
		};
		const auto writeIndices = [&](const std::filesystem::path& path, const std::vector<uint32_t>& tris)
		{
			std::ofstream f{ path, std::ios::binary };
			f.write(reinterpret_cast<const char*>(tris.data()), static_cast<std::streamsize>(tris.size() * sizeof(uint32_t)));
		};
		const auto writeBytes = [&](const std::filesystem::path& path, const std::vector<unsigned char>& bytes)
		{
			std::ofstream f{ path, std::ios::binary };
			f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		};
		// 頂点(位置・法線)も残す(再現用)。
		{
			std::ofstream f{ outDir / "vertices.bin", std::ios::binary };
			for (const StaticMeshVertex& v : mesh.vertices) { f.write(reinterpret_cast<const char*>(v.position), 12); f.write(reinterpret_cast<const char*>(v.normal), 12); }
			writeIndices(outDir / "lod0.idx.bin", lod0.triangles);
		}
		// 14 方向の参照ラスタ。
		const std::array<std::array<double, 3>, 14> directions{ {
			{ 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 },
			{ 1, 1, 1 }, { 1, 1, -1 }, { 1, -1, 1 }, { 1, -1, -1 }, { -1, 1, 1 }, { -1, 1, -1 }, { -1, -1, 1 }, { -1, -1, -1 } } };
		const double radius{ 0.5 * std::sqrt(double(hi[0] - lo[0]) * (hi[0] - lo[0]) + double(hi[1] - lo[1]) * (hi[1] - lo[1]) + double(hi[2] - lo[2]) * (hi[2] - lo[2])) };
		const std::vector<uint32_t> lod0Place{ level_error::ClassifyLod0(mesh, lod0, radius) };
		std::vector<View> views{};
		std::vector<Raster> references{};
		std::vector<std::vector<uint8_t>> edges{};
		for (const std::array<double, 3>& dir : directions)
		{
			views.push_back(ViewOf(dir, mesh, lod0.triangles, resolution));
			Raster raster{};
			Rasterize(mesh, lod0.triangles, views.back(), raster);
			edges.push_back(EdgeMaskOf(raster));
			references.push_back(std::move(raster));
		}
		const auto rasterMetrics = [&](const std::string& tag, const std::vector<uint32_t>& tris)
		{
			std::vector<uint32_t> outPlace(tris.size() / 3, level_error::kSurface); // 部位は使わない(領域の縁 / 内側だけ)
			Result result{};
			result.total.triangles = tris.size() / 3;
			for (size_t d = 0; d < directions.size(); ++d)
			{
				Raster raster{};
				Rasterize(mesh, tris, views[d], raster);
				Compare(references[d], raster, lod0Place, outPlace, edges[d], result);
				if (d == 0)
				{
					std::ofstream f{ outDir / (tag + "_d0.tri.bin"), std::ios::binary };
					f.write(reinterpret_cast<const char*>(raster.triangle.data()), static_cast<std::streamsize>(raster.triangle.size() * sizeof(uint32_t)));
				}
			}
			const Tally& t{ result.total };
			const double ref{ static_cast<double>(std::max<uint64_t>(t.refPx, 1)) };
			out("[ring108] raster " + tag + " tris " + std::to_string(tris.size() / 3) + " lost " + std::to_string(100.0 * t.lost / ref) + "% (edge " + std::to_string(100.0 * result.byEdge[1].lost / ref)
				+ " interior " + std::to_string(100.0 * result.byEdge[0].lost / ref) + ") gained " + std::to_string(100.0 * t.gained / ref) + "% face>10 " + std::to_string(100.0 * t.angle5 / ref)
				+ "% face>25 " + std::to_string(100.0 * t.angle15 / ref) + "% diff " + std::to_string(100.0 * (t.lost + t.gained + t.angle5) / ref) + "%\n");
		};
		if (references.empty()) { return; }
		{
			std::ofstream f{ outDir / "ref_d0.tri.bin", std::ios::binary };
			f.write(reinterpret_cast<const char*>(references[0].triangle.data()), static_cast<std::streamsize>(references[0].triangle.size() * sizeof(uint32_t)));
		}
		// 簡約の引数(cook の GM のグループの呼び出しと同じ)。
		const bool hasColor{ (mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0 };
		const bool hasUv1{ (mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0 };
		std::vector<float> weights{ 0.5f, 0.5f, 0.5f, 0.25f, 0.25f };
		if (hasColor) { weights.insert(weights.end(), 4, 0.5f); }
		if (hasUv1) { weights.insert(weights.end(), 2, 0.25f); }
		const size_t attributeCount{ weights.size() };
		std::vector<float> values{};
		for (size_t v = 0; v < vertexCount; ++v)
		{
			const StaticMeshVertex& vertex{ mesh.vertices[v] };
			values.insert(values.end(), { vertex.normal[0], vertex.normal[1], vertex.normal[2], vertex.uv[0], vertex.uv[1] });
			if (hasColor) { for (uint32_t c = 0; c < 4; ++c) { values.push_back(v < mesh.vertexAttributes.size() ? static_cast<float>(mesh.vertexAttributes[v].color0[c]) / 255.0f : 1.0f); } }
			if (hasUv1) { values.push_back(v < mesh.vertexAttributes.size() ? mesh.vertexAttributes[v].uv1[0] : 0.0f); values.push_back(v < mesh.vertexAttributes.size() ? mesh.vertexAttributes[v].uv1[1] : 0.0f); }
		}
		const uint32_t flags{ static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive | meshopt_SimplifySparse) };
		const auto simplify = [&](const std::vector<uint32_t>& input, const std::vector<unsigned char>& lock, const size_t targetIndexCount, float& error)
		{
			std::vector<uint32_t> result(input.size());
			result.resize(meshopt_simplifyWithAttributes(result.data(), input.data(), input.size(), mesh.vertices[0].position, vertexCount, sizeof(StaticMeshVertex),
				values.data(), attributeCount * sizeof(float), weights.data(), attributeCount, lock.data(), targetIndexCount, FLT_MAX, flags, &error));
			return result;
		};

		for (const uint32_t L : levels)
		{
			const LevelInfo info{ levelInfoOf(L) };
			if (info.groups.empty()) { out("[ring108] level " + std::to_string(L) + ": グループが無い\n"); continue; }
			// 1. 領域に触れるグループ。
			std::vector<uint32_t> touching{};
			for (const uint32_t g : info.groups)
			{
				const std::vector<uint32_t> tris{ groupTriangles(g, false) };
				bool touch{ false };
				for (size_t i = 0; i + 2 < tris.size() && !touch; i += 3) { touch = inRegion(&tris[i]); }
				if (touch) { touching.push_back(g); }
			}
			// 段全体の入力 / 出力の領域内の辺の分類(2)。
			std::vector<uint32_t> levelInput{}, levelOutput{};
			for (const uint32_t g : info.groups)
			{
				const std::vector<uint32_t> in{ groupTriangles(g, false) }, gen{ groupTriangles(g, true) };
				levelInput.insert(levelInput.end(), in.begin(), in.end());
				levelOutput.insert(levelOutput.end(), gen.begin(), gen.end());
			}
			const EdgeTally tIn{ tallyEdges(levelInput, info.border) }, tOut{ tallyEdges(levelOutput, info.border) };
			const auto tallyText = [](const EdgeTally& t)
			{
				return "edges " + std::to_string(t.edges) + " dagLocked " + std::to_string(t.dagLocked) + " normalSeam " + std::to_string(t.normal) + " uvSeam " + std::to_string(t.uv)
					+ " material " + std::to_string(t.material) + " open " + std::to_string(t.open) + " seam&locked " + std::to_string(t.seamAndLocked) + " seam&free " + std::to_string(t.seamFree)
					+ " plain&free " + std::to_string(t.plain);
			};
			out("[ring108] level " + std::to_string(L) + " groups " + std::to_string(info.groups.size()) + " touching region " + std::to_string(touching.size()) + "\n");
			out("[ring108]   region edges input : " + tallyText(tIn) + "\n");
			out("[ring108]   region edges output: " + tallyText(tOut) + "\n");
			if (touching.empty()) { continue; }
			// 3. 領域に触れるグループをまとめる(入力 = members の三角形の和。目標 = 各グループの目標の和)。
			std::vector<uint32_t> merged{};
			size_t targetIndexCount{ 0 };
			std::set<uint32_t> mergedSet(touching.begin(), touching.end());
			for (const uint32_t g : touching)
			{
				const std::vector<uint32_t> tris{ groupTriangles(g, false) };
				targetIndexCount += std::max<size_t>(3, static_cast<size_t>(static_cast<float>(tris.size()) * 0.5f) / 3 * 3);
				merged.insert(merged.end(), tris.begin(), tris.end());
			}
			// 固定 X: cook と同じ(段 L の DAG 境界の位置を全部)。固定 Y: まとめた領域の外周(まとめたグループ以外のグループと共有する位置)だけ。
			std::vector<uint8_t> outsideBorder(vertexCount, 0);
			{
				std::vector<uint32_t> firstGroup(vertexCount, 0xFFFFFFFFu);
				for (const uint32_t g : info.groups)
				{
					const std::vector<uint32_t> tris{ groupTriangles(g, false) };
					const uint32_t tag{ mergedSet.count(g) ? 0xFFFFFFFEu : g }; // まとめたグループは 1 つとして数える
					for (const uint32_t v : tris)
					{
						const uint32_t p{ positionRemap[v] };
						if (firstGroup[p] == 0xFFFFFFFFu) { firstGroup[p] = tag; }
						else if (firstGroup[p] != tag) { outsideBorder[p] = 1; }
					}
				}
			}
			std::vector<unsigned char> lockX(vertexCount, 0), lockY(vertexCount, 0);
			uint64_t lockedX{ 0 }, lockedY{ 0 }, mergedVertices{ 0 };
			{
				std::vector<uint8_t> seenVertex(vertexCount, 0);
				for (const uint32_t v : merged)
				{
					if (seenVertex[v]) { continue; }
					seenVertex[v] = 1; ++mergedVertices;
					if (info.border[positionRemap[v]]) { lockX[v] = meshopt_SimplifyVertex_Lock; ++lockedX; }
					if (outsideBorder[positionRemap[v]]) { lockY[v] = meshopt_SimplifyVertex_Lock; ++lockedY; }
				}
			}
			const EdgeTally tMergedIn{ tallyEdges(merged, info.border) };
			out("[ring108]   merged groups " + std::to_string(touching.size()) + " inputTris " + std::to_string(merged.size() / 3) + " target " + std::to_string(targetIndexCount / 3)
				+ " vertices " + std::to_string(mergedVertices) + " lockedX(all DAG borders) " + std::to_string(lockedX) + " lockedY(outer perimeter only) " + std::to_string(lockedY) + "\n");
			out("[ring108]   merged input region edges: " + tallyText(tMergedIn) + "\n");
			const std::string prefix{ "L" + std::to_string(L) };
			writeIndices(outDir / (prefix + "_merged_input.idx.bin"), merged);
			writeBytes(outDir / (prefix + "_lockX.bin"), lockX);
			writeBytes(outDir / (prefix + "_lockY.bin"), lockY);
			float errorX{ 0.0f }, errorY{ 0.0f };
			const std::vector<uint32_t> outX{ simplify(merged, lockX, targetIndexCount, errorX) };
			const std::vector<uint32_t> outY{ simplify(merged, lockY, targetIndexCount, errorY) };
			// X2: まとめずにグループごとに(cook と同じ固定・同じ目標)簡約して並べる = cook の再現(sloppy 退避を使わない)。cook の generated との差 = sloppy 退避 / 再クラスタ化の分。
			// X との差 = グループをまとめた(削減の配分を広げた)分。
			std::vector<uint32_t> outX2{};
			for (const uint32_t g : touching)
			{
				const std::vector<uint32_t> tris{ groupTriangles(g, false) };
				const size_t target{ std::max<size_t>(3, static_cast<size_t>(static_cast<float>(tris.size()) * 0.5f) / 3 * 3) };
				float error{ 0.0f };
				const std::vector<uint32_t> result{ simplify(tris, lockX, target, error) };
				const EdgeTally tg{ tallyEdges(tris, info.border) };
				uint64_t locked{ 0 };
				{
					std::vector<uint8_t> seen(vertexCount, 0);
					for (const uint32_t v : tris) { if (!seen[v]) { seen[v] = 1; locked += lockX[v] != 0 ? 1u : 0u; } }
				}
				out("[ring108]     group " + std::to_string(g) + " inputTris " + std::to_string(tris.size() / 3) + " target " + std::to_string(target / 3) + " ownSimplify " + std::to_string(result.size() / 3)
					+ (result.size() > target ? " (未達 → cook は sloppy 退避)" : "") + " cookGenerated " + std::to_string(groupTriangles(g, true).size() / 3) + " meshoptError " + std::to_string(error)
					+ " lockedVertices " + std::to_string(locked) + " regionEdges " + std::to_string(tg.edges) + " ofWhichDagLocked " + std::to_string(tg.dagLocked) + "\n");
				outX2.insert(outX2.end(), result.begin(), result.end());
			}
			writeIndices(outDir / (prefix + "_X.idx.bin"), outX);
			writeIndices(outDir / (prefix + "_Y.idx.bin"), outY);
			std::vector<uint32_t> cookOut{};
			for (const uint32_t g : touching) { const std::vector<uint32_t> gen{ groupTriangles(g, true) }; cookOut.insert(cookOut.end(), gen.begin(), gen.end()); }
			const EdgeTally tX{ tallyEdges(outX, info.border) }, tY{ tallyEdges(outY, info.border) }, tCook{ tallyEdges(cookOut, info.border) };
			out("[ring108]   cook output (generated) tris " + std::to_string(cookOut.size() / 3) + " region edges: " + tallyText(tCook) + "\n");
			out("[ring108]   X tris " + std::to_string(outX.size() / 3) + " (target " + std::to_string(targetIndexCount / 3) + ") meshoptError " + std::to_string(errorX) + " region edges: " + tallyText(tX) + "\n");
			out("[ring108]   Y tris " + std::to_string(outY.size() / 3) + " (target " + std::to_string(targetIndexCount / 3) + ") meshoptError " + std::to_string(errorY) + " region edges: " + tallyText(tY) + "\n");
			// 4. 段 L+1 の全体の出力で、該当グループの generated を X / Y に置き換えて 14 方向で比べる。
			const Cut next{ level_error::CutAtLevel(mesh, L + 1) };
			std::set<uint32_t> replacedClusters{};
			for (const uint32_t g : touching) { for (const uint32_t m : mesh.dagGroups[g].generated) { replacedClusters.insert(m); } }
			std::vector<uint32_t> rest{}, restSlots{};
			for (const uint32_t m : next.clusters) { if (!replacedClusters.count(m)) { cluster_audit::AppendCluster(mesh, m, rest, restSlots); } }
			std::vector<uint32_t> fullCook{ rest }, fullX{ rest }, fullY{ rest }, fullX2{ rest };
			fullCook.insert(fullCook.end(), cookOut.begin(), cookOut.end());
			fullX.insert(fullX.end(), outX.begin(), outX.end());
			fullY.insert(fullY.end(), outY.begin(), outY.end());
			fullX2.insert(fullX2.end(), outX2.begin(), outX2.end());
			out("[ring108]   level " + std::to_string(L + 1) + " cut: clusters " + std::to_string(next.clusters.size()) + " replaced " + std::to_string(replacedClusters.size()) + "\n");
			rasterMetrics(prefix + "_cook", fullCook);
			rasterMetrics(prefix + "_X2", fullX2);
			rasterMetrics(prefix + "_X", fullX);
			rasterMetrics(prefix + "_Y", fullY);
		}
	}

	// §113.3: データの増分の内訳。ダンプの meshAssets.txt(場面のメッシュ)を同じ印で cook し直し、LOD0 の三角形・DAG 全段の三角形・頂点(元 + 足した分)・クラスタ数を印ごとに合計する。
	// 依頼 Saved/MeshletVertexAuditRequest.txt: `dump <フォルダ>`・`variant <印>` × n。動かす: --gtest_also_run_disabled_tests --gtest_filter=MeshletProxyMetric.DISABLED_VertexAudit113
	TEST(MeshletProxyMetric, DISABLED_VertexAudit113)
	{
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletVertexAuditRequest.txt" };
		ASSERT_TRUE(request) << "MeshletVertexAuditRequest.txt が無い";
		std::filesystem::path dump{};
		std::vector<std::string> variants{};
		std::string line{};
		while (std::getline(request, line))
		{
			std::istringstream in{ line };
			std::string kind{};
			if (!(in >> kind)) { continue; }
			std::string rest{};
			std::getline(in >> std::ws, rest);
			if (kind == "dump") { dump = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } }; }
			else if (kind == "variant") { variants.push_back(rest); }
		}
		ASSERT_FALSE(dump.empty());
		ASSERT_FALSE(variants.empty());
		std::set<std::string> guids{};
		{
			std::ifstream assets{ dump / "meshAssets.txt" };
			ASSERT_TRUE(assets);
			std::string row{};
			while (std::getline(assets, row))
			{
				std::istringstream in{ row };
				uint32_t index{ 0 }, generation{ 0 }, total{ 0 };
				std::string guid{};
				if (in >> index >> guid >> generation >> total && guid != "-" && total > 0) { guids.insert(guid); }
			}
		}
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		for (const std::string& variant : variants)
		{
			MeshletBuildOptions options{};
			if (!variant.empty() && variant != "-")
			{
				std::string_view rest{ variant };
				while (!rest.empty())
				{
					const size_t plus{ rest.find('+') };
					const std::string_view token{ rest.substr(0, plus) };
					ASSERT_TRUE(token.empty() || ApplyMeshletBuildVariantToken(options, token)) << "知らない印: " << std::string{ token };
					rest = plus == std::string_view::npos ? std::string_view{} : rest.substr(plus + 1);
				}
			}
			uint64_t assets{ 0 }, lod0Tris{ 0 }, dagTris{ 0 }, lod0Verts{ 0 }, finalVerts{ 0 }, meshlets{ 0 }, meshletVertexRefs{ 0 };
			const PlatformInstant start{ PlatformInstant::Now() };
			for (const std::string& guid : guids)
			{
				const auto found{ sources.find(guid) };
				if (found == sources.end()) { continue; }
				RenderMeshData mesh{};
				if (!hoppe_audit::LoadCookInput(found->second, mesh)) { continue; }
				const uint64_t sourceVerts{ mesh.vertices.size() };
				MeshletBuildOptions local{ options };
				BuildMeshlets(mesh, local);
				++assets;
				lod0Tris += mesh.indices.size() / 3;
				dagTris += mesh.meshletTriangles.size() / 3;
				lod0Verts += sourceVerts;
				finalVerts += mesh.vertices.size();
				meshlets += mesh.meshlets.size();
				meshletVertexRefs += mesh.meshletVertices.size();
			}
			std::printf("[vaudit113] variant %s: assets %llu lod0Tris %llu dagTris %llu (x%.2f) lod0Verts %llu finalVerts %llu (+%.0f%%) meshlets %llu meshletVertexRefs %llu cook %.1f s\n",
				variant.c_str(), static_cast<uint64_t>(assets), static_cast<uint64_t>(lod0Tris), static_cast<uint64_t>(dagTris),
				lod0Tris ? static_cast<double>(dagTris) / static_cast<double>(lod0Tris) : 0.0, static_cast<uint64_t>(lod0Verts), static_cast<uint64_t>(finalVerts),
				lod0Verts ? 100.0 * (static_cast<double>(finalVerts) / static_cast<double>(lod0Verts) - 1.0) : 0.0, static_cast<uint64_t>(meshlets),
				static_cast<uint64_t>(meshletVertexRefs), start.ElapsedAsSeconds());
			std::fflush(stdout);
		}
	}

	TEST(MeshletProxyMetric, DISABLED_UeZenRegionCompare107)
	{
		using namespace ue_region;
		using level_error::Cut;
		const std::filesystem::path cookedDir{ FindSandboxCookedDir() };
		ASSERT_FALSE(cookedDir.empty());
		const std::filesystem::path savedDir{ cookedDir.parent_path().parent_path() / "Saved" };
		std::ifstream request{ savedDir / "MeshletUeRegionRequest.txt" };
		ASSERT_TRUE(request) << "MeshletUeRegionRequest.txt が無い";
		struct Asset final { std::string name{}, guid{}, ueShort{}; std::filesystem::path ueDir{}; };
		struct External final { std::string kind{}, prefix{}; std::filesystem::path dir{}; };
		std::vector<Asset> assets{};
		std::vector<External> externals{};
		std::vector<size_t> wholeTargets{};
		std::vector<size_t> wholeHoppeTargets{};
		uint32_t resolution{ 1024 };
		std::string variant{}, line{};
		std::filesystem::path rasterDir{};
		while (std::getline(request, line))
		{
			std::istringstream in{ line.substr(0, line.find('#')) };
			std::string kind{};
			if (!(in >> kind)) { continue; }
			if (kind == "asset")
			{
				Asset asset{};
				std::string dir{};
				ASSERT_TRUE(in >> asset.name >> asset.guid >> dir >> asset.ueShort) << line;
				asset.ueDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(dir.c_str()) } };
				assets.push_back(asset);
			}
			else if (kind == "resolution") { ASSERT_TRUE(in >> resolution); }
			else if (kind == "variant") { in >> variant; }
			else if (kind == "rasterdir")
			{
				std::string rest{};
				std::getline(in >> std::ws, rest);
				rasterDir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(rest.c_str()) } };
			}
			else if (kind == "whole")
			{
				// whole <三角形数>[,<三角形数>...]: B = cook の GM と同じ簡約(meshopt_simplifyWithAttributes・ErrorAbsolute | Permissive・法線 0.5 / UV0 0.25 [/ 色 0.5 / UV1 0.25]・
				// 固定なし・誤差上限なし)を LOD0 全体に 1 回掛けて目標の三角形数へ(目標ごとに LOD0 から独立に)。DAG のグループ分割・境界固定・段の履歴だけを外す。
				std::string list{};
				ASSERT_TRUE(in >> list) << line;
				std::istringstream items{ list };
				std::string item{};
				while (std::getline(items, item, ',')) { if (!item.empty()) { wholeTargets.push_back(static_cast<size_t>(std::strtoull(item.c_str(), nullptr, 10))); } }
			}
			else if (kind == "wholehoppe")
			{
				std::string list{};
				ASSERT_TRUE(in >> list) << line;
				std::istringstream items{ list };
				std::string item{};
				while (std::getline(items, item, ',')) { if (!item.empty()) { wholeHoppeTargets.push_back(static_cast<size_t>(std::strtoull(item.c_str(), nullptr, 10))); } }
			}
			else if (kind == "external")
			{
				// external <kind 名> <dir> <ファイル名の接頭辞>: 外のメッシュの段(§68 の全体 1 回の簡約の書き出しなど)を UE と同じ形式で読んで同じ物差しに通す。
				External external{};
				std::string dir{};
				ASSERT_TRUE(in >> external.kind >> dir >> external.prefix) << line;
				external.dir = std::filesystem::path{ std::u8string{ reinterpret_cast<const char8_t*>(dir.c_str()) } };
				externals.push_back(external);
			}
			else { FAIL() << "知らない行: " << line; }
		}
		ASSERT_FALSE(assets.empty());
		// 実画像の確認用(任意): 方向 0(+X)と 2(+Y)のラスタの三角形番号(u32 × W × H)を <資産>_<kind>_<三角形数>_d<方向>.tri.bin に書く(参照は kind = ref)。
		if (!rasterDir.empty()) { std::filesystem::create_directories(rasterDir); }
		const auto writeRaster = [&](const std::string& assetName, const char* const kind, const size_t tris, const size_t direction, const Raster& raster)
		{
			if (rasterDir.empty() || (direction != 0 && direction != 2)) { return; }
			std::ofstream out{ rasterDir / (assetName + "_" + kind + "_" + std::to_string(tris) + "_d" + std::to_string(direction) + ".tri.bin"), std::ios::binary };
			out.write(reinterpret_cast<const char*>(raster.triangle.data()), static_cast<std::streamsize>(raster.triangle.size() * sizeof(uint32_t)));
		};
		MeshletBuildOptions options{};
		if (!variant.empty() && variant != "-")
		{
			std::string_view rest{ variant };
			while (!rest.empty())
			{
				const size_t plus{ rest.find('+') };
				const std::string_view token{ rest.substr(0, plus) };
				ASSERT_TRUE(token.empty() || ApplyMeshletBuildVariantToken(options, token)) << "知らない印: " << std::string{ token };
				rest = plus == std::string_view::npos ? std::string_view{} : rest.substr(plus + 1);
			}
		}
		const std::array<std::array<double, 3>, 14> directions{ {
			{ 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 },
			{ 1, 1, 1 }, { 1, 1, -1 }, { 1, -1, 1 }, { 1, -1, -1 }, { -1, 1, 1 }, { -1, 1, -1 }, { -1, -1, 1 }, { -1, -1, -1 } } };
		const std::map<std::string, std::filesystem::path> sources{ hoppe_audit::SourceAssets(cookedDir) };
		std::ofstream json{ savedDir / "MeshletUeRegion.json" };
		ASSERT_TRUE(json);
		json << "{\"resolution\":" << resolution << ",\"places\":[";
		for (uint32_t p = 0; p < kPlaceCount; ++p) { json << (p ? "," : "") << '"' << level_error::kPlaceNames[p] << '"'; }
		json << "],\"assets\":{";
		bool firstAsset{ true };
		for (const Asset& asset : assets)
		{
			const auto found{ sources.find(asset.guid) };
			ASSERT_TRUE(found != sources.end()) << "元の資産が無い: " << asset.guid;
			RenderMeshData mesh{};
			ASSERT_TRUE(hoppe_audit::LoadCookInput(found->second, mesh)) << found->second.string();
			MeshletBuildOptions local{ options };
			BuildMeshlets(mesh, local);
			const Cut lod0{ level_error::CutAtLevel(mesh, 0) };
			ASSERT_FALSE(lod0.triangles.empty());
			const std::array<double, 3> extent{ mesh.boundsMax.GetX() - mesh.boundsMin.GetX(), mesh.boundsMax.GetY() - mesh.boundsMin.GetY(),
				mesh.boundsMax.GetZ() - mesh.boundsMin.GetZ() };
			const double radius{ 0.5 * std::sqrt(Dot(extent, extent)) };
			const std::vector<uint32_t> lod0Place{ level_error::ClassifyLod0(mesh, lod0, radius) };
			const error_scale_estimate::Grid lod0Grid{ level_error::GridOf(mesh, lod0.triangles) };
			// 候補ごとの三角形の部位(重心に最も近い LOD0 三角形)。
			const auto placesOf = [&](const RenderMeshData& m, const std::vector<uint32_t>& indices)
			{
				std::vector<uint32_t> out(indices.size() / 3, level_error::kSurface);
				for (size_t t = 0; t + 2 < indices.size(); t += 3)
				{
					float c[3]{};
					for (uint32_t k = 0; k < 3; ++k)
					{
						for (uint32_t a = 0; a < 3; ++a) { c[a] += m.vertices[indices[t + k]].position[a] / 3.0f; }
					}
					const auto [distance, tri] = lod0Grid.Nearest(c);
					out[t / 3] = tri < lod0Place.size() ? lod0Place[tri] : level_error::kSurface;
				}
				return out;
			};
			// 参照の 14 方向のラスタ(全候補で共有)。
			std::vector<View> views{};
			std::vector<Raster> references{};
			std::vector<std::vector<uint8_t>> edges{};
			for (const std::array<double, 3>& dir : directions)
			{
				views.push_back(ViewOf(dir, mesh, lod0.triangles, resolution));
				Raster raster{};
				Rasterize(mesh, lod0.triangles, views.back(), raster);
				edges.push_back(EdgeMaskOf(raster));
				writeRaster(asset.name, "ref", lod0.triangles.size() / 3, views.size() - 1, raster);
				references.push_back(std::move(raster));
			}
			std::array<Tally, kPlaceCount> lod0TrianglesByPlace{};
			for (const uint32_t p : lod0Place) { ++lod0TrianglesByPlace[p].triangles; }
			json << (firstAsset ? "" : ",") << '"' << asset.name << "\":{\"lod0Tris\":" << lod0.triangles.size() / 3 << ",\"lod0TrisByPlace\":[";
			for (uint32_t p = 0; p < kPlaceCount; ++p) { json << (p ? "," : "") << lod0TrianglesByPlace[p].triangles; }
			json << "],\"levels\":[";
			firstAsset = false;
			bool firstLevel{ true };
			const auto evaluate = [&](const char* const kind, const double label, const RenderMeshData& m, const std::vector<uint32_t>& indices)
			{
				const std::vector<uint32_t> outPlace{ placesOf(m, indices) };
				Result result{};
				for (const uint32_t p : outPlace) { ++result.byPlace[p].triangles; }
				result.total.triangles = indices.size() / 3;
				for (size_t d = 0; d < directions.size(); ++d)
				{
					Raster raster{};
					Rasterize(m, indices, views[d], raster);
					Compare(references[d], raster, lod0Place, outPlace, edges[d], result);
					if (indices.size() / 3 < 7000) { writeRaster(asset.name, kind, indices.size() / 3, d, raster); }
				}
				json << (firstLevel ? "" : ",") << "{\"kind\":\"" << kind << "\",\"label\":" << label << ",\"total\":";
				WriteTally(json, result.total);
				json << ",\"byPlace\":[";
				for (uint32_t p = 0; p < kPlaceCount; ++p) { json << (p ? "," : ""); WriteTally(json, result.byPlace[p]); }
				json << "],\"byEdge\":[";
				WriteTally(json, result.byEdge[0]); json << ','; WriteTally(json, result.byEdge[1]);
				json << "]}";
				firstLevel = false;
				const Tally& t{ result.total };
				std::printf("[ue107] %s %s %.4g tris %zu refPx %llu lost %.3f%% gained %.3f%% angle5 %.3f%% angle15 %.3f%%\n", asset.name.c_str(), kind, label,
					indices.size() / 3, static_cast<uint64_t>(t.refPx), 100.0 * t.lost / std::max<uint64_t>(t.refPx, 1), 100.0 * t.gained / std::max<uint64_t>(t.refPx, 1),
					100.0 * t.angle5 / std::max<uint64_t>(t.refPx, 1), 100.0 * t.angle15 / std::max<uint64_t>(t.refPx, 1));
				std::fflush(stdout);
			};
			// Zen: 資産ローカルの τ の切り口(LOD0 と、誤差の値の範囲を対数で 16 分割)。
			evaluate("zen", 0.0, mesh, lod0.triangles);
			float minError{ FLT_MAX }, maxError{ 0.0f };
			for (const MeshletCullInfo& info : mesh.meshletCullInfo)
			{
				if (info.lodError > 0.0f) { minError = std::min(minError, info.lodError); maxError = std::max(maxError, info.lodError); }
			}
			if (maxError > 0.0f)
			{
				for (uint32_t s = 0; s <= 16; ++s)
				{
					const double tau{ std::exp(std::log(static_cast<double>(minError)) + (std::log(static_cast<double>(maxError) * 1.001) - std::log(static_cast<double>(minError))) * s / 16.0) };
					std::vector<uint32_t> triangles{}, slots{};
					for (uint32_t m = 0; m < static_cast<uint32_t>(mesh.meshlets.size()); ++m)
					{
						const MeshletCullInfo& info{ mesh.meshletCullInfo[m] };
						if (static_cast<double>(info.lodError) <= tau && tau < static_cast<double>(info.parentError)) { cluster_audit::AppendCluster(mesh, m, triangles, slots); }
					}
					if (!triangles.empty()) { evaluate("zen", tau, mesh, triangles); }
				}
			}
			// B: LOD0 全体に 1 回の簡約(cook の GM の呼び出しと同じ引数。§107.8)。
			if (!wholeTargets.empty())
			{
				const bool hasColor{ (mesh.vertexAttributeFlags & kMeshVertexAttributeColor0) != 0 };
				const bool hasUv1{ (mesh.vertexAttributeFlags & kMeshVertexAttributeUv1) != 0 };
				std::vector<float> weights{ 0.5f, 0.5f, 0.5f, 0.25f, 0.25f };
				if (hasColor) { weights.insert(weights.end(), 4, 0.5f); }
				if (hasUv1) { weights.insert(weights.end(), 2, 0.25f); }
				const size_t attributeCount{ weights.size() };
				std::vector<float> values{};
				values.reserve(mesh.vertices.size() * attributeCount);
				for (size_t v = 0; v < mesh.vertices.size(); ++v)
				{
					const StaticMeshVertex& vertex{ mesh.vertices[v] };
					values.insert(values.end(), { vertex.normal[0], vertex.normal[1], vertex.normal[2], vertex.uv[0], vertex.uv[1] });
					if (hasColor)
					{
						for (uint32_t c = 0; c < 4; ++c) { values.push_back(v < mesh.vertexAttributes.size() ? static_cast<float>(mesh.vertexAttributes[v].color0[c]) / 255.0f : 1.0f); }
					}
					if (hasUv1)
					{
						values.push_back(v < mesh.vertexAttributes.size() ? mesh.vertexAttributes[v].uv1[0] : 0.0f);
						values.push_back(v < mesh.vertexAttributes.size() ? mesh.vertexAttributes[v].uv1[1] : 0.0f);
					}
				}
				const uint32_t flags{ static_cast<uint32_t>(meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPermissive) };
				for (const size_t target : wholeTargets)
				{
					std::vector<uint32_t> out(lod0.triangles.size());
					float error{ 0.0f };
					const PlatformInstant meshoptStart{ PlatformInstant::Now() };
					out.resize(meshopt_simplifyWithAttributes(out.data(), lod0.triangles.data(), lod0.triangles.size(), mesh.vertices[0].position, mesh.vertices.size(),
						sizeof(StaticMeshVertex), values.data(), attributeCount * sizeof(float), weights.data(), attributeCount, nullptr, target * 3, FLT_MAX, flags, &error));
					const double meshoptSeconds{ meshoptStart.ElapsedAsSeconds() };
					std::printf("[ue107] %s zenwhole target %zu result %zu meshoptError %.6g attributes %zu(normal 0.5 uv0 0.25%s%s) flags ErrorAbsolute|Permissive lock none maxError FLT_MAX seconds %.3f\n",
						asset.name.c_str(), target, out.size() / 3, static_cast<double>(error), attributeCount, hasColor ? " color 0.5" : "", hasUv1 ? " uv1 0.25" : "", meshoptSeconds);
					evaluate("zenwhole", static_cast<double>(target), mesh, out);
				}
			}
			// B(Hoppe): LOD0 全体に 1 回の Hoppe(options.hoppe = 印で決めた設定。固定なし)。頂点を動かすので複製のメッシュで。
			for (const size_t target : wholeHoppeTargets)
			{
				RenderMeshData copy{ mesh };
				std::vector<uint32_t> remap(copy.vertices.size());
				meshopt_generatePositionRemap(remap.data(), &copy.vertices[0].position[0], copy.vertices.size(), sizeof(StaticMeshVertex));
				const std::vector<unsigned char> noLock(copy.vertices.size(), 0);
				const PlatformInstant hoppeStart{ PlatformInstant::Now() };
				const HoppeSimplifyResult result{ SimplifyHoppe(copy, remap, noLock, lod0.triangles, options.hoppe, target * 3) };
				const double hoppeSeconds{ hoppeStart.ElapsedAsSeconds() };
				std::printf("[ue107] %s zenwholehoppe target %zu result %zu shapeError %.6g attributeError %.6g appended %u stalled %u/%u/%u/%u seconds %.3f variant %s\n",
					asset.name.c_str(), target, result.indices.size() / 3, static_cast<double>(result.shapeError), static_cast<double>(result.attributeError), result.appendedVertices,
					result.stalledEdges[0], result.stalledEdges[1], result.stalledEdges[2], result.stalledEdges[3], hoppeSeconds, variant.c_str());
				std::printf("[ue107]   profile total %.3f s: evaluate %.3f (%llu calls) requeue %.3f collapse %.3f | pops %llu stale %llu heapMax %llu\n",
					result.profileTotalSeconds, result.profileEvaluateSeconds, static_cast<uint64_t>(result.profileEvaluations), result.profileRecomputeSeconds,
					result.profileCollapseSeconds, static_cast<uint64_t>(result.profilePops), static_cast<uint64_t>(result.profileStalePops),
					static_cast<uint64_t>(result.profileHeapMaxSize));
				std::printf("[ue107]   evaluate phases: topology %.3f groups+quadrics %.3f placement %.3f candidates %.3f\n", result.profileEvaluatePhaseSeconds[0],
					result.profileEvaluatePhaseSeconds[1], result.profileEvaluatePhaseSeconds[2], result.profileEvaluatePhaseSeconds[3]);
				evaluate("zenwholehoppe", static_cast<double>(target), copy, result.indices);
			}
			// Zen の段そのもの(CutAtLevel。τ の切り口と違い段を混ぜない。段の梯子の刻みを見る)。
			for (uint32_t L = 1; L < 32; ++L)
			{
				const Cut cut{ level_error::CutAtLevel(mesh, L) };
				if (cut.triangles.empty()) { break; }
				evaluate("zenlevel", static_cast<double>(L), mesh, cut.triangles);
				if (cut.clusters.size() == 1) { break; }
			}
			// 外のメッシュの段(UE の書き出し・§68 の全体 1 回の簡約)。頂点を参照の後ろに足した 1 つのメッシュにして同じ空間で比べる。
			const auto evaluateExternal = [&](const char* const kind, const std::filesystem::path& dir, const std::string& prefix)
			{
				std::vector<std::filesystem::path> files{};
				for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator{ dir })
				{
					const std::string file{ entry.path().filename().string() };
					if (entry.is_regular_file() && file.rfind(prefix, 0) == 0 && entry.path().extension() == ".bin") { files.push_back(entry.path()); }
				}
				std::sort(files.begin(), files.end());
				for (const std::filesystem::path& path : files)
				{
					whole_lod::Level level{};
					ASSERT_TRUE(whole_lod::LoadExternal(path, level)) << path.string();
					RenderMeshData merged{};
					merged.vertices = mesh.vertices;
					merged.vertices.insert(merged.vertices.end(), level.mesh.vertices.begin(), level.mesh.vertices.end());
					std::vector<uint32_t> indices{ level.indices };
					const uint32_t offset{ static_cast<uint32_t>(mesh.vertices.size()) };
					for (uint32_t& v : indices) { v += offset; }
					const std::string stem{ path.stem().string() };
					const size_t sep{ stem.rfind("__") };
					const double label{ sep == std::string::npos ? 0.0 : std::strtod(stem.c_str() + sep + 2, nullptr) };
					evaluate(kind, label, merged, indices);
				}
			};
			evaluateExternal("ue", asset.ueDir, asset.ueShort + "__");
			for (const External& external : externals)
			{
				// 接頭辞の <GUID> は資産の GUID に置き換える(資産ごとの書き出し)。
				std::string prefix{ external.prefix };
				const size_t at{ prefix.find("<GUID>") };
				if (at != std::string::npos) { prefix.replace(at, 6, asset.guid); }
				if (!std::filesystem::exists(external.dir)) { continue; }
				evaluateExternal(external.kind.c_str(), external.dir, prefix);
			}
			json << "]}";
		}
		json << "}}\n";
	}

}
