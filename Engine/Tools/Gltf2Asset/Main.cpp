// glTF (.gltf/.glb) → MeshDescriptor 変換ツール。Fbx2Asset と同じ外部インポータ契約:
// <outputDir>/geometry/NNNN.bin(ImportedMeshGeometry v2)+ scene.json を書き、
// 最終 .znasset(GUID 採番・マテリアル/テクスチャ合成)は C# エディタ側が作る。
// パーサ = tinygltf v3(C API・arena 管理。画像はデコードしない設計なので抽出はこちらの stb)。
// MVP スコープ: 静的メッシュ + pbrMetallicRoughness のみ(スキン/アニメ/ライト/KHR 拡張/alphaMode は
// 未対応=警告で可視化)。glTF 仕様上の座標(右手 Y-up・CCW・m 単位・UV top-left)は生パススルー。
#include "GltfImport.h"
#include "GltfTextureExport.h"
#include "ToolNaming.h"
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <tiny_gltf_v3.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// 各 EXE/DLL は global new/delete を zen::Memory(単一共有ヒープ)へ流す規約。
// これが無いと DLL 側で確保した STL を本 exe の既定CRTヒープで解放し、ヒープ不一致クラッシュになる。
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

namespace
{
	using zen::gltf2asset::SanitizeName;

	[[nodiscard]] std::string ToStd(const tg3_str& text)
	{
		return text.data != nullptr ? std::string{ text.data, text.len } : std::string{};
	}

	[[nodiscard]] std::string EscapeJson(const std::string& text)
	{
		std::string result{};
		result.reserve(text.size() + 8);
		for (const char c : text)
		{
			switch (c)
			{
			case '"': result += "\\\""; break;
			case '\\': result += "\\\\"; break;
			case '\n': result += "\\n"; break;
			case '\r': result += "\\r"; break;
			case '\t': result += "\\t"; break;
			default:
				if (static_cast<unsigned char>(c) < 0x20)
				{
					constexpr char kHex[]{ "0123456789abcdef" };
					result += "\\u00";
					result += kHex[(static_cast<unsigned char>(c) >> 4) & 0xF];
					result += kHex[static_cast<unsigned char>(c) & 0xF];
				}
				else
				{
					result += c; // UTF-8 マルチバイトはそのまま通す
				}
				break;
			}
		}
		return result;
	}

	// ===== シーンマニフェスト(scene.json)。FBX 版と同一スキーマ+チャネルセレクタ拡張 =====
	// glTF は metallicRoughness を 1 枚に G=roughness / B=metallic とパックするため、
	// roughnessChannel/metallicChannel でサンプルチャネルを C# のグラフ生成へ伝える
	// (キー省略時の C# 既定は "r" = FBX 経路は挙動不変)。

	struct ManifestMaterial
	{
		std::string name{};
		double baseColor[3]{ 0.8, 0.8, 0.8 };
		double roughness{ 0.8 };
		double metallic{ 0.0 };
		std::string albedoTexture{};    // 解決済み絶対パス(相対欄は使わない=空)
		std::string normalTexture{};
		std::string roughnessTexture{};
		std::string metallicTexture{};
		char roughnessChannel{ 'r' };
		char metallicChannel{ 'r' };
	};

	struct ManifestNode
	{
		std::string name{};
		std::string geometryFile{};
		double t[3]{};
		double q[4]{ 0, 0, 0, 1 };
		double s[3]{ 1, 1, 1 };
		std::vector<std::string> materials{}; // materialSlot 順のマテリアル名
	};

	[[nodiscard]] bool WriteSceneManifest(const std::string& path, const char* sourcePath,
		double appliedMetersPerUnit, const std::vector<ManifestNode>& nodes,
		const std::vector<ManifestMaterial>& materials)
	{
		std::ofstream file{ path, std::ios::binary };
		if (!file)
		{
			return false;
		}
		file << "{\n";
		file << "  \"source\": \"" << EscapeJson(sourcePath != nullptr ? sourcePath : "") << "\",\n";
		file << "  \"unitScaleFactor\": 1,\n"; // glTF は仕様上 m 単位(FBX の SystemUnit 相当は無い)
		file << "  \"appliedMetersPerUnit\": " << appliedMetersPerUnit << ",\n";
		file << "  \"materials\": [\n";
		for (size_t i = 0; i < materials.size(); ++i)
		{
			const ManifestMaterial& m{ materials[i] };
			file << "    { \"name\": \"" << EscapeJson(m.name) << "\","
				<< " \"baseColor\": [" << m.baseColor[0] << ", " << m.baseColor[1] << ", " << m.baseColor[2] << "],"
				<< " \"roughness\": " << m.roughness << ","
				<< " \"metallic\": " << m.metallic << ","
				<< " \"albedoTexture\": \"" << EscapeJson(m.albedoTexture) << "\","
				<< " \"albedoTextureRelative\": \"\","
				<< " \"normalTexture\": \"" << EscapeJson(m.normalTexture) << "\","
				<< " \"normalTextureRelative\": \"\","
				<< " \"roughnessTexture\": \"" << EscapeJson(m.roughnessTexture) << "\","
				<< " \"roughnessTextureRelative\": \"\","
				<< " \"roughnessChannel\": \"" << m.roughnessChannel << "\","
				<< " \"metallicTexture\": \"" << EscapeJson(m.metallicTexture) << "\","
				<< " \"metallicTextureRelative\": \"\","
				<< " \"metallicChannel\": \"" << m.metallicChannel << "\" }"
				<< (i + 1 < materials.size() ? ",\n" : "\n");
		}
		file << "  ],\n";
		file << "  \"nodes\": [\n";
		for (size_t i = 0; i < nodes.size(); ++i)
		{
			const ManifestNode& n{ nodes[i] };
			file << "    { \"name\": \"" << EscapeJson(n.name) << "\","
				<< " \"geometry\": { \"file\": \"" << EscapeJson(n.geometryFile) << "\","
				<< " \"kind\": \"static\","
				<< " \"codec\": \"ImportedMeshGeometry\","
				<< " \"version\": " << zen::kImportedMeshGeometryVersion << " },"
				<< " \"translation\": [" << n.t[0] << ", " << n.t[1] << ", " << n.t[2] << "],"
				<< " \"rotation\": [" << n.q[0] << ", " << n.q[1] << ", " << n.q[2] << ", " << n.q[3] << "],"
				<< " \"scale\": [" << n.s[0] << ", " << n.s[1] << ", " << n.s[2] << "],"
				<< " \"materials\": [";
			for (size_t slot = 0; slot < n.materials.size(); ++slot)
			{
				file << "\"" << EscapeJson(n.materials[slot]) << "\"" << (slot + 1 < n.materials.size() ? ", " : "");
			}
			file << "] }" << (i + 1 < nodes.size() ? ",\n" : "\n");
		}
		file << "  ],\n";
		file << "  \"lights\": [\n";
		file << "  ]\n";
		file << "}\n";
		return file.good();
	}

	// ===== 4x4 行列(glTF と同じ column-major。m[col*4+row])=====

	struct Mat4
	{
		double m[16]{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	};

	[[nodiscard]] Mat4 Multiply(const Mat4& a, const Mat4& b)
	{
		Mat4 result{};
		for (int col = 0; col < 4; ++col)
		{
			for (int row = 0; row < 4; ++row)
			{
				double sum{ 0.0 };
				for (int k = 0; k < 4; ++k)
				{
					sum += a.m[k * 4 + row] * b.m[col * 4 + k];
				}
				result.m[col * 4 + row] = sum;
			}
		}
		return result;
	}

	// node のローカル行列(matrix 直指定 or T*R*S 合成。glTF 仕様: M = T * R * S)。
	// v3 は rotation/scale/translation に既定値が常に入っている(has_matrix で行列指定を判別)。
	[[nodiscard]] Mat4 NodeLocalMatrix(const tg3_node& node)
	{
		if (node.has_matrix != 0)
		{
			Mat4 result{};
			for (int i = 0; i < 16; ++i)
			{
				result.m[i] = node.matrix[i];
			}
			return result;
		}
		const double tx{ node.translation[0] }, ty{ node.translation[1] }, tz{ node.translation[2] };
		const double qx{ node.rotation[0] }, qy{ node.rotation[1] }, qz{ node.rotation[2] }, qw{ node.rotation[3] };
		const double sx{ node.scale[0] }, sy{ node.scale[1] }, sz{ node.scale[2] };

		// 回転 3x3(単位クォータニオン前提)に scale を右から、translation を平行移動列に。
		Mat4 result{};
		const double xx{ qx * qx }, yy{ qy * qy }, zz{ qz * qz };
		const double xy{ qx * qy }, xz{ qx * qz }, yz{ qy * qz };
		const double wx{ qw * qx }, wy{ qw * qy }, wz{ qw * qz };
		const double r[9]{
			1 - 2 * (yy + zz), 2 * (xy + wz),     2 * (xz - wy),     // col0
			2 * (xy - wz),     1 - 2 * (xx + zz), 2 * (yz + wx),     // col1
			2 * (xz + wy),     2 * (yz - wx),     1 - 2 * (xx + yy), // col2
		};
		result.m[0] = r[0] * sx; result.m[1] = r[1] * sx; result.m[2] = r[2] * sx;
		result.m[4] = r[3] * sy; result.m[5] = r[4] * sy; result.m[6] = r[5] * sy;
		result.m[8] = r[6] * sz; result.m[9] = r[7] * sz; result.m[10] = r[8] * sz;
		result.m[12] = tx; result.m[13] = ty; result.m[14] = tz;
		return result;
	}

	// world 行列 → T/R(クォータニオン)/S 分解。det<0(鏡映)は X 軸 scale を負に寄せる
	// (Fbx2Asset の NEG-DET 診断と同方針。負スケールは巻き順反転=背面カリングに消える可能性)。
	void DecomposeTrs(const Mat4& world, double outT[3], double outQ[4], double outS[3], const char* nodeName)
	{
		outT[0] = world.m[12]; outT[1] = world.m[13]; outT[2] = world.m[14];

		double c[3][3]{};
		for (int col = 0; col < 3; ++col)
		{
			for (int row = 0; row < 3; ++row)
			{
				c[col][row] = world.m[col * 4 + row];
			}
		}
		const auto length = [](const double v[3]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
		outS[0] = length(c[0]); outS[1] = length(c[1]); outS[2] = length(c[2]);

		const double det{
			c[0][0] * (c[1][1] * c[2][2] - c[2][1] * c[1][2])
			- c[1][0] * (c[0][1] * c[2][2] - c[2][1] * c[0][2])
			+ c[2][0] * (c[0][1] * c[1][2] - c[1][1] * c[0][2]) };
		if (det < 0.0)
		{
			std::printf("[xform] %s NEG-DET (mirrored; scale.x negated)\n", nodeName);
			outS[0] = -outS[0];
		}

		double r[3][3]{};
		for (int col = 0; col < 3; ++col)
		{
			const double scale{ outS[col] };
			for (int row = 0; row < 3; ++row)
			{
				r[col][row] = scale != 0.0 ? c[col][row] / scale : (row == col ? 1.0 : 0.0);
			}
		}
		// 直交性チェック(せん断は TRS で表現不能=警告で可視化)。
		const auto dot = [](const double a[3], const double b[3])
		{
			return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
		};
		if (std::abs(dot(r[0], r[1])) > 1e-3 || std::abs(dot(r[1], r[2])) > 1e-3
			|| std::abs(dot(r[0], r[2])) > 1e-3)
		{
			std::printf("[warn] node '%s': shear in transform not representable as TRS\n", nodeName);
		}

		// 回転行列 → クォータニオン(trace 法。r[col][row] = 列優先)。
		const double trace{ r[0][0] + r[1][1] + r[2][2] };
		double qx{}, qy{}, qz{}, qw{ 1.0 };
		if (trace > 0.0)
		{
			const double root{ std::sqrt(trace + 1.0) };
			qw = 0.5 * root;
			const double inv{ 0.5 / root };
			qx = (r[1][2] - r[2][1]) * inv;
			qy = (r[2][0] - r[0][2]) * inv;
			qz = (r[0][1] - r[1][0]) * inv;
		}
		else
		{
			int i{ 0 };
			if (r[1][1] > r[0][0]) { i = 1; }
			if (r[2][2] > r[i][i]) { i = 2; }
			const int j{ (i + 1) % 3 };
			const int k{ (i + 2) % 3 };
			const double root{ std::sqrt(r[i][i] - r[j][j] - r[k][k] + 1.0) };
			double q[3]{};
			q[i] = 0.5 * root;
			const double inv{ 0.5 / root };
			qw = (r[j][k] - r[k][j]) * inv;
			q[j] = (r[i][j] + r[j][i]) * inv;
			q[k] = (r[i][k] + r[k][i]) * inv;
			qx = q[0]; qy = q[1]; qz = q[2];
		}
		outQ[0] = qx; outQ[1] = qy; outQ[2] = qz; outQ[3] = qw;
	}

	// ===== マテリアル抽出(pbrMetallicRoughness → マニフェスト)=====

	// texture index → 画像 index(texture → source image)。無効は -1。
	[[nodiscard]] int32_t TextureImageIndex(const tg3_model& model, const int32_t textureIndex)
	{
		if (textureIndex < 0 || static_cast<uint32_t>(textureIndex) >= model.textures_count)
		{
			return -1;
		}
		return model.textures[textureIndex].source;
	}

	[[nodiscard]] ManifestMaterial ExtractMaterial(const tg3_model& model,
		const tg3_material& material, const std::string& finalName, zen::GltfTextureExporter& textures)
	{
		ManifestMaterial result{};
		result.name = finalName;

		const tg3_pbr_metallic_roughness& pbr{ material.pbr_metallic_roughness };
		result.baseColor[0] = pbr.base_color_factor[0];
		result.baseColor[1] = pbr.base_color_factor[1];
		result.baseColor[2] = pbr.base_color_factor[2];
		result.roughness = pbr.roughness_factor;
		result.metallic = pbr.metallic_factor;

		if (pbr.base_color_texture.index >= 0)
		{
			result.albedoTexture = textures.ResolvePng(TextureImageIndex(model, pbr.base_color_texture.index));
			if (pbr.base_color_texture.tex_coord != 0)
			{
				std::printf("[warn] material '%s': baseColorTexture texCoord %d not supported (UV0 only)\n",
					finalName.c_str(), pbr.base_color_texture.tex_coord);
			}
		}
		if (material.normal_texture.index >= 0)
		{
			result.normalTexture = textures.ResolvePng(TextureImageIndex(model, material.normal_texture.index));
			if (material.normal_texture.scale != 1.0)
			{
				std::printf("[warn] material '%s': normalTexture.scale %.3f ignored\n",
					finalName.c_str(), material.normal_texture.scale);
			}
		}
		if (pbr.metallic_roughness_texture.index >= 0)
		{
			// glTF は 1 枚に G=roughness / B=metallic をパック。同じ画像を両ロールに割り当て、
			// サンプルチャネルだけ変える(C# のグラフ生成が G/B ピンへ接続する)。
			const std::string path{
				textures.ResolvePng(TextureImageIndex(model, pbr.metallic_roughness_texture.index)) };
			result.roughnessTexture = path;
			result.metallicTexture = path;
			result.roughnessChannel = 'g';
			result.metallicChannel = 'b';
		}

		// 未対応機能は黙って落とさず警告する(描画正しさ比較の用途で「対応していないだけ」を可視化)。
		const std::string alphaMode{ ToStd(material.alpha_mode) };
		if (!alphaMode.empty() && alphaMode != "OPAQUE")
		{
			std::printf("[warn] material '%s': alphaMode %s not supported (rendered opaque)\n",
				finalName.c_str(), alphaMode.c_str());
		}
		if (material.double_sided != 0)
		{
			std::printf("[warn] material '%s': doubleSided not supported (backface culled)\n", finalName.c_str());
		}
		if (material.emissive_texture.index >= 0
			|| material.emissive_factor[0] != 0.0 || material.emissive_factor[1] != 0.0
			|| material.emissive_factor[2] != 0.0)
		{
			std::printf("[warn] material '%s': emissive not supported, dropped\n", finalName.c_str());
		}
		if (material.occlusion_texture.index >= 0)
		{
			std::printf("[warn] material '%s': occlusionTexture not supported, dropped\n", finalName.c_str());
		}
		for (uint32_t i = 0; i < material.ext.extensions_count; ++i)
		{
			std::printf("[warn] material '%s': extension %s not supported\n",
				finalName.c_str(), ToStd(material.ext.extensions[i].name).c_str());
		}
		return result;
	}

	// mesh を持つノードの world 行列を収集する(scene の roots から。scene 無しは親を持たない
	// ノードを roots とみなす)。
	struct MeshInstance
	{
		int32_t nodeIndex{ -1 };
		int32_t meshIndex{ -1 };
		Mat4 world{};
	};

	void CollectMeshInstances(const tg3_model& model, const int32_t nodeIndex, const Mat4& parentWorld,
		std::vector<MeshInstance>& outInstances)
	{
		if (nodeIndex < 0 || static_cast<uint32_t>(nodeIndex) >= model.nodes_count)
		{
			return;
		}
		const tg3_node& node{ model.nodes[nodeIndex] };
		const Mat4 world{ Multiply(parentWorld, NodeLocalMatrix(node)) };
		if (node.mesh >= 0 && static_cast<uint32_t>(node.mesh) < model.meshes_count)
		{
			outInstances.push_back(MeshInstance{ nodeIndex, node.mesh, world });
			if (node.skin >= 0)
			{
				std::printf("[warn] node '%s': skinning not supported, imported as static mesh\n",
					ToStd(node.name).c_str());
			}
		}
		for (uint32_t child = 0; child < node.children_count; ++child)
		{
			CollectMeshInstances(model, node.children[child], world, outInstances);
		}
	}
}

int main(int argc, char** argv)
{
	if (argc < 3)
	{
		std::printf("usage: Gltf2Asset <input.gltf|.glb> <outputDir> [options]\n");
		std::printf("options:\n");
		std::printf("  --unit-scale=<metersPerUnit>  単位変換の係数(既定 1.0。glTF は仕様上 m 単位。\n");
		std::printf("                                メタデータが嘘のアセット向けの上書き)\n");
		return 1;
	}

	// 段階ログは即時フラッシュする(パイプ/リダイレクト下でもどこで止まったか分かるように)。
	std::setvbuf(stdout, nullptr, _IONBF, 0);

	double metersPerUnit{ 1.0 }; // glTF は仕様上 m 単位(FBX と違い変換は通常不要)
	for (int argIndex = 3; argIndex < argc; ++argIndex)
	{
		if (std::strncmp(argv[argIndex], "--unit-scale=", 13) == 0)
		{
			metersPerUnit = std::atof(argv[argIndex] + 13);
			if (metersPerUnit <= 0.0)
			{
				std::printf("[error] invalid --unit-scale (must be > 0): %s\n", argv[argIndex]);
				return 4;
			}
		}
	}

	const std::string inputPath{ argv[1] };
	const std::string outDir{ argv[2] };

	std::printf("[1/4] load %s\n", inputPath.c_str());
	// .gltf/.glb はマジックで自動判別される。外部 .bin/data-URI バッファは parse が解決する
	// (ファイル読みは TINYGLTF3_ENABLE_FS の既定 fopen 経路 — TinyGltfImpl.cpp)。
	// 画像は v3 ではロード/デコードされない(GltfTextureExporter が bytes を取り出して stb で処理)。
	tg3_model model{};
	tg3_error_stack loadErrors{};
	tg3_error_stack_init(&loadErrors);
	tg3_parse_options parseOptions{};
	tg3_parse_options_init(&parseOptions);
	const tg3_error_code loadResult{ tg3_parse_file(&model, &loadErrors,
		inputPath.c_str(), static_cast<uint32_t>(inputPath.size()), &parseOptions) };
	for (uint32_t errorIndex = 0; errorIndex < tg3_errors_count(&loadErrors); ++errorIndex)
	{
		const tg3_error_entry* entry{ tg3_errors_get(&loadErrors, errorIndex) };
		if (entry != nullptr && entry->message != nullptr)
		{
			std::printf("[%s] %s%s%s\n",
				entry->severity == TG3_SEVERITY_ERROR ? "error"
					: (entry->severity == TG3_SEVERITY_WARNING ? "warn" : "info"),
				entry->message,
				entry->json_path != nullptr ? " at " : "",
				entry->json_path != nullptr ? entry->json_path : "");
		}
	}
	if (loadResult != TG3_OK || tg3_errors_has_error(&loadErrors) != 0)
	{
		std::printf("[error] glTF load failed (code %d)\n", static_cast<int>(loadResult));
		tg3_error_stack_free(&loadErrors);
		tg3_model_free(&model);
		return 2;
	}
	for (uint32_t requiredIndex = 0; requiredIndex < model.extensions_required_count; ++requiredIndex)
	{
		std::printf("[warn] required extension %s not supported; output may be incorrect\n",
			ToStd(model.extensions_required[requiredIndex]).c_str());
	}

	std::error_code ec{};
	const std::string sourceDir{ std::filesystem::absolute(std::filesystem::path{ inputPath }, ec)
		.parent_path().string() };

	// ===== マテリアル名の確定(slot 名とマニフェスト定義の join キー。無名/重複は先に解決)=====
	std::vector<std::string> materialNames{};
	{
		std::unordered_set<std::string> usedMaterialNames{};
		materialNames.reserve(model.materials_count);
		for (uint32_t materialIndex = 0; materialIndex < model.materials_count; ++materialIndex)
		{
			const std::string rawName{ ToStd(model.materials[materialIndex].name) };
			std::string name{ SanitizeName(
				rawName.empty() ? nullptr : rawName.c_str(), materialIndex, "material") };
			if (!usedMaterialNames.insert(name).second)
			{
				size_t suffix{ 1 };
				std::string candidate{};
				do { candidate = name + "_" + std::to_string(suffix++); } while (!usedMaterialNames.insert(candidate).second);
				name = std::move(candidate);
			}
			materialNames.push_back(std::move(name));
		}
	}

	std::printf("[2/4] extract materials (%u)\n", model.materials_count);
	zen::GltfTextureExporter textureExporter{ model, sourceDir, outDir };
	std::vector<ManifestMaterial> manifestMaterials{};
	manifestMaterials.reserve(model.materials_count);
	for (uint32_t materialIndex = 0; materialIndex < model.materials_count; ++materialIndex)
	{
		manifestMaterials.push_back(ExtractMaterial(
			model, model.materials[materialIndex], materialNames[materialIndex], textureExporter));
	}

	// ===== ノード走査(scene roots → mesh instance + world 行列)=====
	std::printf("[3/4] collect mesh nodes\n");
	std::vector<MeshInstance> instances{};
	{
		std::vector<int32_t> roots{};
		const int32_t sceneIndex{ model.default_scene >= 0
			&& static_cast<uint32_t>(model.default_scene) < model.scenes_count
			? model.default_scene : (model.scenes_count == 0 ? -1 : 0) };
		if (sceneIndex >= 0)
		{
			const tg3_scene& scene{ model.scenes[sceneIndex] };
			roots.assign(scene.nodes, scene.nodes + scene.nodes_count);
		}
		else
		{
			// scene 無し: 親を持たないノードを roots とみなす。
			std::vector<bool> isChild(model.nodes_count, false);
			for (uint32_t nodeIndex = 0; nodeIndex < model.nodes_count; ++nodeIndex)
			{
				const tg3_node& node{ model.nodes[nodeIndex] };
				for (uint32_t child = 0; child < node.children_count; ++child)
				{
					const int32_t childIndex{ node.children[child] };
					if (childIndex >= 0 && static_cast<uint32_t>(childIndex) < model.nodes_count)
					{
						isChild[childIndex] = true;
					}
				}
			}
			for (uint32_t nodeIndex = 0; nodeIndex < model.nodes_count; ++nodeIndex)
			{
				if (!isChild[nodeIndex])
				{
					roots.push_back(static_cast<int32_t>(nodeIndex));
				}
			}
		}
		for (const int32_t root : roots)
		{
			CollectMeshInstances(model, root, Mat4{}, instances);
		}
	}
	std::printf("    mesh nodes: %zu (meshes: %u)\n", instances.size(), model.meshes_count);

	// ===== 参照されている mesh を初出順に geometry blob 化(複数ノード共有 = 同一ファイル参照)=====
	std::printf("[4/4] build render mesh + write\n");
	int result{ 0 };
	size_t written{ 0 };
	struct MeshOutput
	{
		std::string geometryFile{};
		std::vector<std::string> slotMaterialNames{};
	};
	std::unordered_map<int32_t, MeshOutput> outputByMesh{};
	std::vector<ManifestNode> manifestNodes{};
	std::unordered_set<std::string> usedNames{};

	for (const MeshInstance& instance : instances)
	{
		const auto existing{ outputByMesh.find(instance.meshIndex) };
		if (existing == outputByMesh.end())
		{
			const tg3_mesh& gltfMesh{ model.meshes[instance.meshIndex] };
			const std::string gltfMeshName{ ToStd(gltfMesh.name) };
			zen::MeshDescriptor mesh{};
			if (zen::AppendGltfMeshToMeshDescriptor(model, gltfMesh, materialNames,
				static_cast<float>(metersPerUnit), mesh) != zen::GltfMeshImportResult::Succeeded)
			{
				std::printf("[warn] skip mesh '%s' (no triangle geometry)\n", gltfMeshName.c_str());
				outputByMesh.emplace(instance.meshIndex, MeshOutput{});
				continue;
			}
			const zen::RenderMeshData renderMesh{ zen::BuildRenderMesh(mesh) };
			if (renderMesh.vertices.empty() || renderMesh.indices.empty())
			{
				std::printf("[warn] skip mesh '%s' (no renderable geometry)\n", gltfMeshName.c_str());
				outputByMesh.emplace(instance.meshIndex, MeshOutput{});
				continue;
			}

			// geometry artifact(一時輸送物)。最終 .znasset の所有者は C# importer — GUID 採番も C# 側。
			const std::string geoIndex{ std::to_string(written) };
			const std::string geoName{ "geometry/"
				+ std::string(geoIndex.size() < 4 ? 4 - geoIndex.size() : 0, '0') + geoIndex + ".bin" };
			const std::string outPath{ outDir + "/" + geoName };
			const std::vector<std::byte> blob{ zen::BuildImportedMeshGeometry(renderMesh) };
			std::filesystem::create_directories(outDir + "/geometry", ec);
			std::ofstream out{ outPath, std::ios::binary };
			const bool wroteAsset{ out.is_open()
				&& out.write(reinterpret_cast<const char*>(blob.data()),
					static_cast<std::streamsize>(blob.size())).good() };
			if (!wroteAsset)
			{
				std::printf("[error] failed to write %s\n", outPath.c_str());
				result = 3;
				outputByMesh.emplace(instance.meshIndex, MeshOutput{});
				continue;
			}
			++written;

			MeshOutput output{};
			output.geometryFile = geoName;
			// materialSlot 順のマテリアル名 = MeshDescriptor の polygon group(取り込み時にスロット順で追加済み)。
			for (const zen::MeshPolygonGroup& group : mesh.GetPolygonGroups())
			{
				output.slotMaterialNames.emplace_back(
					reinterpret_cast<const char*>(group.name.GetData()), group.name.Len());
			}
			std::printf("[wrote] %s (vertices=%zu subMeshes=%zu)\n",
				outPath.c_str(), renderMesh.vertices.size(), renderMesh.subMeshes.size());
			outputByMesh.emplace(instance.meshIndex, std::move(output));
		}

		const MeshOutput& output{ outputByMesh[instance.meshIndex] };
		if (output.geometryFile.empty())
		{
			continue; // build/書き込み失敗 mesh のインスタンスはノードも出さない
		}

		// ノード名 → mesh 名 → mesh_<idx> フォールバック。重複は _N。
		const tg3_node& node{ model.nodes[instance.nodeIndex] };
		const std::string nodeName{ ToStd(node.name) };
		const std::string meshName{ ToStd(model.meshes[instance.meshIndex].name) };
		std::string name{ SanitizeName(!nodeName.empty() ? nodeName.c_str()
			: (!meshName.empty() ? meshName.c_str() : nullptr), static_cast<size_t>(instance.nodeIndex)) };
		if (!usedNames.insert(name).second)
		{
			size_t suffix{ 1 };
			std::string candidate{};
			do { candidate = name + "_" + std::to_string(suffix++); } while (!usedNames.insert(candidate).second);
			name = std::move(candidate);
		}

		ManifestNode manifestNode{};
		manifestNode.name = std::move(name);
		manifestNode.geometryFile = output.geometryFile;
		manifestNode.materials = output.slotMaterialNames;
		DecomposeTrs(instance.world, manifestNode.t, manifestNode.q, manifestNode.s, manifestNode.name.c_str());
		// 頂点と同じ単位へ(translation にも unit scale。既定 1.0 = 変換なし)。
		manifestNode.t[0] *= metersPerUnit;
		manifestNode.t[1] *= metersPerUnit;
		manifestNode.t[2] *= metersPerUnit;
		manifestNodes.push_back(std::move(manifestNode));
	}
	std::printf("[ok] wrote %zu mesh assets, %zu placed nodes\n", written, manifestNodes.size());

	// シーンマニフェスト(scene.json)。エディタの Import Into Level / ComposeAsync がエンティティ生成・
	// マテリアル/テクスチャ復元に使う。
	if (written > 0)
	{
		const std::string manifestPath{ outDir + "/scene.json" };
		if (WriteSceneManifest(manifestPath, argv[1], metersPerUnit, manifestNodes, manifestMaterials))
		{
			std::printf("[wrote] %s (nodes=%zu materials=%zu)\n",
				manifestPath.c_str(), manifestNodes.size(), manifestMaterials.size());
		}
		else
		{
			std::printf("[error] failed to write %s\n", manifestPath.c_str());
			result = 3;
		}
	}
	if (written == 0 && result == 0)
	{
		result = 3; // 1つも書けなかったら失敗扱い(メッシュ無し glTF 等)
	}
	tg3_error_stack_free(&loadErrors);
	tg3_model_free(&model);
	return result;
}
