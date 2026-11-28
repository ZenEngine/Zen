// glTF (.gltf/.glb) → MeshDescriptor 変換ツール。Fbx2Asset と同じ外部インポータ契約:
// <outputDir>/geometry/NNNN.bin(ImportedMeshGeometry v2)+ scene.json を書き、
// 最終 .znasset(GUID 採番・マテリアル/テクスチャ合成)は C# エディタ側が作る。
// パーサ = tinygltf v3(C API・arena 管理。画像はデコードしない設計なので抽出はこちらの stb)。
// スコープ: 静的メッシュ + pbrMetallicRoughness + alphaMode / doubleSided / emissive / occlusion / テクスチャごとの
// サンプラと KHR_texture_transform / KHR_materials_emissive_strength / KHR_materials_clearcoat / KHR_materials_unlit
// を manifest へ運ぶ(エンジンで表現できるかは C# のグラフ生成が判断する。Docs/Design/GltfFeatureTests.md §5)。
// 運べないもの(スキン/アニメ/ライト/他の KHR 拡張/頂点カラー/UV1 の幾何)は manifest の unsupported と警告で可視化。
// glTF 仕様上の座標(右手 Y-up・CCW・m 単位・UV top-left)は生パススルー。
#include "GltfImport.h"
#include "GltfTextureExport.h"
#include "ToolNaming.h"
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <tiny_gltf_v3.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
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

// EXE のモジュール宣言(メモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_APPLICATION(Gltf2Asset)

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

	// テクスチャ 1 枚の参照(役割ごと)。サンプラは glTF の GL 列挙値のまま(10497=REPEAT / 33071=CLAMP / 33648=MIRROR、
	// 9728=NEAREST / 9729=LINEAR / 9984..9987=mip 付き。-1 = 未指定)。transform は KHR_texture_transform。
	struct ManifestTexture
	{
		std::string path{};      // 解決済み絶対パス(空 = 無し)
		int32_t texCoord{ 0 };
		int32_t wrapS{ 10497 };
		int32_t wrapT{ 10497 };
		int32_t magFilter{ -1 };
		int32_t minFilter{ -1 };
		bool hasTransform{ false };
		double offset[2]{ 0.0, 0.0 };
		double rotation{ 0.0 };
		double scale[2]{ 1.0, 1.0 };
		int32_t transformTexCoord{ -1 }; // KHR_texture_transform.texCoord(-1 = 上書きなし)
	};

	struct ManifestMaterial
	{
		std::string name{};
		double baseColor[4]{ 0.8, 0.8, 0.8, 1.0 };
		double roughness{ 0.8 };
		double metallic{ 0.0 };
		std::string alphaMode{ "OPAQUE" };
		double alphaCutoff{ 0.5 };
		bool doubleSided{ false };
		double emissive[3]{ 0.0, 0.0, 0.0 };
		double emissiveStrength{ 1.0 };
		double normalScale{ 1.0 };
		double occlusionStrength{ 1.0 };
		bool hasClearcoat{ false };
		double clearcoat{ 0.0 };
		double clearcoatRoughness{ 0.0 };
		bool unlit{ false };
		// このマテリアルを使うプリミティブのどれかが COLOR_0 を持つ(glTF の仕様 = baseColor × COLOR_0。VertexColorUv1.md §3.4)。
		bool usesVertexColor{ false };
		// 役割 → テクスチャ。キー: albedo / normal / roughness / metallic / emissive / occlusion / clearcoat / clearcoatRoughness。
		std::vector<std::pair<std::string, ManifestTexture>> textures{};
		char roughnessChannel{ 'r' };
		char metallicChannel{ 'r' };
		char clearcoatChannel{ 'r' };          // KHR_materials_clearcoat: clearcoatTexture は R
		char clearcoatRoughnessChannel{ 'g' }; // clearcoatRoughnessTexture は G
		std::vector<std::string> unsupported{};

		[[nodiscard]] const ManifestTexture* Find(std::string_view role) const
		{
			for (const auto& [key, texture] : textures)
			{
				if (key == role)
				{
					return &texture;
				}
			}
			return nullptr;
		}
	};

	struct ManifestNode
	{
		std::string name{};
		std::string meshName{}; // ソースのメッシュの名前(無ければ空)。資産名をメッシュ名から取る取り込みオプション用
		std::string geometryFile{};
		double t[3]{};
		double q[4]{ 0, 0, 0, 1 };
		double s[3]{ 1, 1, 1 };
		std::vector<std::string> materials{}; // materialSlot 順のマテリアル名
	};

	[[nodiscard]] std::string TexturePath(const ManifestMaterial& material, std::string_view role)
	{
		const ManifestTexture* texture{ material.Find(role) };
		return texture != nullptr ? texture->path : std::string{};
	}

	void WriteStringArray(std::ofstream& file, const std::vector<std::string>& values)
	{
		file << "[";
		for (size_t i = 0; i < values.size(); ++i)
		{
			file << "\"" << EscapeJson(values[i]) << "\"" << (i + 1 < values.size() ? ", " : "");
		}
		file << "]";
	}

	[[nodiscard]] bool WriteSceneManifest(const std::string& path, const char* sourcePath,
		double appliedMetersPerUnit, const std::vector<ManifestNode>& nodes,
		const std::vector<ManifestMaterial>& materials, const std::vector<std::string>& sceneUnsupported)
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
				<< " \"materialModel\": \"gltf\","
				<< " \"baseColor\": [" << m.baseColor[0] << ", " << m.baseColor[1] << ", " << m.baseColor[2] << ", " << m.baseColor[3] << "],"
				<< " \"roughness\": " << m.roughness << ","
				<< " \"metallic\": " << m.metallic << ","
				<< " \"albedoTexture\": \"" << EscapeJson(TexturePath(m, "albedo")) << "\","
				<< " \"albedoTextureRelative\": \"\","
				<< " \"normalTexture\": \"" << EscapeJson(TexturePath(m, "normal")) << "\","
				<< " \"normalTextureRelative\": \"\","
				<< " \"roughnessTexture\": \"" << EscapeJson(TexturePath(m, "roughness")) << "\","
				<< " \"roughnessTextureRelative\": \"\","
				<< " \"roughnessChannel\": \"" << m.roughnessChannel << "\","
				<< " \"metallicTexture\": \"" << EscapeJson(TexturePath(m, "metallic")) << "\","
				<< " \"metallicTextureRelative\": \"\","
				<< " \"metallicChannel\": \"" << m.metallicChannel << "\","
				<< " \"alphaMode\": \"" << EscapeJson(m.alphaMode) << "\","
				<< " \"alphaCutoff\": " << m.alphaCutoff << ","
				<< " \"doubleSided\": " << (m.doubleSided ? "true" : "false") << ","
				<< " \"emissive\": [" << m.emissive[0] << ", " << m.emissive[1] << ", " << m.emissive[2] << "],"
				<< " \"emissiveStrength\": " << m.emissiveStrength << ","
				<< " \"emissiveTexture\": \"" << EscapeJson(TexturePath(m, "emissive")) << "\","
				<< " \"occlusionTexture\": \"" << EscapeJson(TexturePath(m, "occlusion")) << "\","
				<< " \"occlusionStrength\": " << m.occlusionStrength << ","
				<< " \"normalScale\": " << m.normalScale << ","
				<< " \"hasClearcoat\": " << (m.hasClearcoat ? "true" : "false") << ","
				<< " \"clearcoat\": " << m.clearcoat << ","
				<< " \"clearcoatRoughness\": " << m.clearcoatRoughness << ","
				<< " \"clearcoatTexture\": \"" << EscapeJson(TexturePath(m, "clearcoat")) << "\","
				<< " \"clearcoatChannel\": \"" << m.clearcoatChannel << "\","
				<< " \"clearcoatRoughnessTexture\": \"" << EscapeJson(TexturePath(m, "clearcoatRoughness")) << "\","
				<< " \"clearcoatRoughnessChannel\": \"" << m.clearcoatRoughnessChannel << "\","
				<< " \"unlit\": " << (m.unlit ? "true" : "false") << ","
				<< " \"usesVertexColor\": " << (m.usesVertexColor ? "true" : "false") << ","
				<< " \"textures\": {";
			for (size_t t = 0; t < m.textures.size(); ++t)
			{
				const auto& [role, texture] = m.textures[t];
				file << " \"" << role << "\": { \"texCoord\": " << texture.texCoord
					<< ", \"wrapS\": " << texture.wrapS << ", \"wrapT\": " << texture.wrapT
					<< ", \"magFilter\": " << texture.magFilter << ", \"minFilter\": " << texture.minFilter;
				if (texture.hasTransform)
				{
					file << ", \"transform\": { \"offset\": [" << texture.offset[0] << ", " << texture.offset[1] << "]"
						<< ", \"rotation\": " << texture.rotation
						<< ", \"scale\": [" << texture.scale[0] << ", " << texture.scale[1] << "]"
						<< ", \"texCoord\": " << texture.transformTexCoord << " }";
				}
				file << " }" << (t + 1 < m.textures.size() ? "," : " ");
			}
			file << "}, \"unsupported\": ";
			WriteStringArray(file, m.unsupported);
			file << " }" << (i + 1 < materials.size() ? ",\n" : "\n");
		}
		file << "  ],\n";
		file << "  \"nodes\": [\n";
		for (size_t i = 0; i < nodes.size(); ++i)
		{
			const ManifestNode& n{ nodes[i] };
			file << "    { \"name\": \"" << EscapeJson(n.name) << "\","
				<< " \"meshName\": \"" << EscapeJson(n.meshName) << "\","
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
		file << "  ],\n";
		file << "  \"unsupported\": ";
		WriteStringArray(file, sceneUnsupported);
		file << "\n}\n";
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
		for (int32_t col = 0; col < 4; ++col)
		{
			for (int32_t row = 0; row < 4; ++row)
			{
				double sum{ 0.0 };
				for (int32_t k = 0; k < 4; ++k)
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
			for (int32_t i = 0; i < 16; ++i)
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
		for (int32_t col = 0; col < 3; ++col)
		{
			for (int32_t row = 0; row < 3; ++row)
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
		for (int32_t col = 0; col < 3; ++col)
		{
			const double scale{ outS[col] };
			for (int32_t row = 0; row < 3; ++row)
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
			int32_t i{ 0 };
			if (r[1][1] > r[0][0]) { i = 1; }
			if (r[2][2] > r[i][i]) { i = 2; }
			const int32_t j{ (i + 1) % 3 };
			const int32_t k{ (i + 2) % 3 };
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

	// ===== 拡張(tg3_value の木)の読み =====

	[[nodiscard]] const tg3_value* FindExtension(const tg3_extras_ext& ext, std::string_view name)
	{
		for (uint32_t i = 0; i < ext.extensions_count; ++i)
		{
			if (std::string_view{ ext.extensions[i].name.data, ext.extensions[i].name.len } == name)
			{
				return &ext.extensions[i].value;
			}
		}
		return nullptr;
	}

	[[nodiscard]] const tg3_value* FindMember(const tg3_value* object, std::string_view key)
	{
		if (object == nullptr || object->type != TG3_VALUE_OBJECT)
		{
			return nullptr;
		}
		for (uint32_t i = 0; i < object->object_count; ++i)
		{
			if (std::string_view{ object->object_data[i].key.data, object->object_data[i].key.len } == key)
			{
				return &object->object_data[i].value;
			}
		}
		return nullptr;
	}

	[[nodiscard]] double NumberOr(const tg3_value* value, double fallback)
	{
		if (value == nullptr)
		{
			return fallback;
		}
		if (value->type == TG3_VALUE_REAL)
		{
			return value->real_val;
		}
		if (value->type == TG3_VALUE_INT)
		{
			return static_cast<double>(value->int_val);
		}
		return fallback;
	}

	void ReadNumberArray(const tg3_value* value, double* out, uint32_t count)
	{
		if (value == nullptr || value->type != TG3_VALUE_ARRAY)
		{
			return;
		}
		for (uint32_t i = 0; i < count && i < value->array_count; ++i)
		{
			out[i] = NumberOr(&value->array_data[i], out[i]);
		}
	}

	// 拡張オブジェクト内の textureInfo({index, texCoord, extensions})。
	struct ExtensionTextureInfo
	{
		int32_t index{ -1 };
		int32_t texCoord{ 0 };
		const tg3_value* extensions{ nullptr };
	};

	[[nodiscard]] ExtensionTextureInfo ReadExtensionTextureInfo(const tg3_value* info)
	{
		ExtensionTextureInfo result{};
		if (info == nullptr || info->type != TG3_VALUE_OBJECT)
		{
			return result;
		}
		result.index = static_cast<int32_t>(NumberOr(FindMember(info, "index"), -1.0));
		result.texCoord = static_cast<int32_t>(NumberOr(FindMember(info, "texCoord"), 0.0));
		result.extensions = FindMember(info, "extensions");
		return result;
	}

	// テクスチャ参照 1 つを ManifestTexture へ(画像の書き出し・サンプラ・KHR_texture_transform)。
	// transformExtension は textureInfo の extensions に入っている KHR_texture_transform オブジェクト(無ければ null)。
	[[nodiscard]] ManifestTexture MakeTexture(const tg3_model& model, int32_t textureIndex, int32_t texCoord,
		const tg3_value* transformExtension, zen::GltfTextureExporter& textures)
	{
		ManifestTexture result{};
		result.path = textures.ResolvePng(TextureImageIndex(model, textureIndex));
		result.texCoord = texCoord;
		if (textureIndex >= 0 && static_cast<uint32_t>(textureIndex) < model.textures_count)
		{
			const int32_t samplerIndex{ model.textures[textureIndex].sampler };
			if (samplerIndex >= 0 && static_cast<uint32_t>(samplerIndex) < model.samplers_count)
			{
				const tg3_sampler& sampler{ model.samplers[samplerIndex] };
				result.wrapS = sampler.wrap_s;
				result.wrapT = sampler.wrap_t;
				result.magFilter = sampler.mag_filter;
				result.minFilter = sampler.min_filter;
			}
		}
		if (transformExtension != nullptr && transformExtension->type == TG3_VALUE_OBJECT)
		{
			result.hasTransform = true;
			ReadNumberArray(FindMember(transformExtension, "offset"), result.offset, 2);
			result.rotation = NumberOr(FindMember(transformExtension, "rotation"), 0.0);
			ReadNumberArray(FindMember(transformExtension, "scale"), result.scale, 2);
			result.transformTexCoord = static_cast<int32_t>(NumberOr(FindMember(transformExtension, "texCoord"), -1.0));
		}
		return result;
	}

	[[nodiscard]] ManifestTexture MakeTexture(const tg3_model& model, const tg3_texture_info& info,
		zen::GltfTextureExporter& textures)
	{
		return MakeTexture(model, info.index, info.tex_coord, FindExtension(info.ext, "KHR_texture_transform"), textures);
	}

	[[nodiscard]] ManifestTexture MakeTexture(const tg3_model& model, const ExtensionTextureInfo& info,
		zen::GltfTextureExporter& textures)
	{
		return MakeTexture(model, info.index, info.texCoord, FindMember(info.extensions, "KHR_texture_transform"), textures);
	}

	void AddUnsupported(ManifestMaterial& material, std::string message)
	{
		std::printf("[warn] material '%s': %s\n", material.name.c_str(), message.c_str());
		material.unsupported.push_back(std::move(message));
	}

	[[nodiscard]] ManifestMaterial ExtractMaterial(const tg3_model& model,
		const tg3_material& material, const std::string& finalName, zen::GltfTextureExporter& textures)
	{
		ManifestMaterial result{};
		result.name = finalName;

		const tg3_pbr_metallic_roughness& pbr{ material.pbr_metallic_roughness };
		for (int32_t c = 0; c < 4; ++c)
		{
			result.baseColor[c] = pbr.base_color_factor[c];
		}
		result.roughness = pbr.roughness_factor;
		result.metallic = pbr.metallic_factor;

		if (pbr.base_color_texture.index >= 0)
		{
			result.textures.emplace_back("albedo", MakeTexture(model, pbr.base_color_texture, textures));
		}
		if (material.normal_texture.index >= 0)
		{
			result.textures.emplace_back("normal", MakeTexture(model, material.normal_texture.index,
				material.normal_texture.tex_coord, FindExtension(material.normal_texture.ext, "KHR_texture_transform"), textures));
			result.normalScale = material.normal_texture.scale;
		}
		if (pbr.metallic_roughness_texture.index >= 0)
		{
			// glTF は 1 枚に G=roughness / B=metallic をパック。同じ画像を両ロールに割り当て、
			// サンプルチャネルだけ変える(C# のグラフ生成が G/B ピンへ接続する)。
			const ManifestTexture texture{ MakeTexture(model, pbr.metallic_roughness_texture, textures) };
			result.textures.emplace_back("roughness", texture);
			result.textures.emplace_back("metallic", texture);
			result.roughnessChannel = 'g';
			result.metallicChannel = 'b';
		}
		if (material.emissive_texture.index >= 0)
		{
			result.textures.emplace_back("emissive", MakeTexture(model, material.emissive_texture, textures));
		}
		if (material.occlusion_texture.index >= 0)
		{
			result.textures.emplace_back("occlusion", MakeTexture(model, material.occlusion_texture.index,
				material.occlusion_texture.tex_coord, FindExtension(material.occlusion_texture.ext, "KHR_texture_transform"), textures));
			result.occlusionStrength = material.occlusion_texture.strength;
		}
		for (int32_t c = 0; c < 3; ++c)
		{
			result.emissive[c] = material.emissive_factor[c];
		}
		const std::string alphaMode{ ToStd(material.alpha_mode) };
		result.alphaMode = alphaMode.empty() ? std::string{ "OPAQUE" } : alphaMode;
		result.alphaCutoff = material.alpha_cutoff;
		result.doubleSided = material.double_sided != 0;

		// マテリアル拡張: 運べるものだけ読み、それ以外は unsupported に残す(黙って落とさない)。
		for (uint32_t i = 0; i < material.ext.extensions_count; ++i)
		{
			const tg3_extension& extension{ material.ext.extensions[i] };
			const std::string name{ ToStd(extension.name) };
			if (name == "KHR_materials_emissive_strength")
			{
				result.emissiveStrength = NumberOr(FindMember(&extension.value, "emissiveStrength"), 1.0);
			}
			else if (name == "KHR_materials_unlit")
			{
				result.unlit = true;
			}
			else if (name == "KHR_materials_clearcoat")
			{
				result.hasClearcoat = true;
				result.clearcoat = NumberOr(FindMember(&extension.value, "clearcoatFactor"), 0.0);
				result.clearcoatRoughness = NumberOr(FindMember(&extension.value, "clearcoatRoughnessFactor"), 0.0);
				const ExtensionTextureInfo coat{ ReadExtensionTextureInfo(FindMember(&extension.value, "clearcoatTexture")) };
				if (coat.index >= 0)
				{
					result.textures.emplace_back("clearcoat", MakeTexture(model, coat, textures));
				}
				const ExtensionTextureInfo coatRoughness{
					ReadExtensionTextureInfo(FindMember(&extension.value, "clearcoatRoughnessTexture")) };
				if (coatRoughness.index >= 0)
				{
					result.textures.emplace_back("clearcoatRoughness", MakeTexture(model, coatRoughness, textures));
				}
				if (FindMember(&extension.value, "clearcoatNormalTexture") != nullptr)
				{
					AddUnsupported(result, "KHR_materials_clearcoat.clearcoatNormalTexture(クリアコート専用の法線)は未対応");
				}
			}
			else
			{
				AddUnsupported(result, "extension " + name + " は未対応");
			}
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
				zen::RecordGltfGeometryUnsupported("node '" + ToStd(node.name) + "': スキンは未対応(静的メッシュとして取り込み)");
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
	for (int32_t argIndex = 3; argIndex < argc; ++argIndex)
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
		// 運べる拡張(マテリアル側で読む)。これ以外の必須拡張は出力が正しくない可能性がある。
	std::vector<std::string> sceneUnsupported{};
	for (uint32_t requiredIndex = 0; requiredIndex < model.extensions_required_count; ++requiredIndex)
	{
		const std::string name{ ToStd(model.extensions_required[requiredIndex]) };
		if (name == "KHR_texture_transform" || name == "KHR_materials_emissive_strength"
			|| name == "KHR_materials_clearcoat" || name == "KHR_materials_unlit")
		{
			continue;
		}
		std::printf("[warn] required extension %s not supported; output may be incorrect\n", name.c_str());
		sceneUnsupported.push_back("required extension " + name + " は未対応");
	}
	// マテリアルの外に載る拡張(ライト・バリアント等)。マテリアル内の拡張はマテリアルごとに報告するのでここでは数えない。
	for (uint32_t usedIndex = 0; usedIndex < model.extensions_used_count; ++usedIndex)
	{
		const std::string name{ ToStd(model.extensions_used[usedIndex]) };
		const bool required{ std::any_of(model.extensions_required, model.extensions_required + model.extensions_required_count,
			[&name](const tg3_str& requiredName) { return ToStd(requiredName) == name; }) };
		if (required || name == "KHR_texture_transform")
		{
			continue;
		}
		if (name == "KHR_materials_variants")
		{
			sceneUnsupported.push_back("extension KHR_materials_variants は未対応(既定のマテリアルだけ取り込む)");
		}
		else if (name.rfind("KHR_materials_", 0) != 0)
		{
			sceneUnsupported.push_back("extension " + name + " は未対応");
		}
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

	// material を省略した primitive は glTF 仕様の既定マテリアル(baseColor 1・metallic 1・roughness 1)で描く。エンジンの
	// 未割当スロットは開発用の仮マテリアル(灰色 + チェッカー)なので、明示的なマテリアルとして足す(VertexColorUv1.md §3.4)。
	int32_t defaultMaterialIndex{ -1 };
	for (uint32_t meshIndex = 0; meshIndex < model.meshes_count && defaultMaterialIndex < 0; ++meshIndex)
	{
		for (uint32_t primitiveIndex = 0; primitiveIndex < model.meshes[meshIndex].primitives_count; ++primitiveIndex)
		{
			if (model.meshes[meshIndex].primitives[primitiveIndex].material < 0)
			{
				std::string name{ "gltf_default_material" };
				for (size_t suffix{ 1 }; std::find(materialNames.begin(), materialNames.end(), name) != materialNames.end(); ++suffix)
				{
					name = "gltf_default_material_" + std::to_string(suffix);
				}
				materialNames.push_back(std::move(name));
				defaultMaterialIndex = static_cast<int32_t>(materialNames.size() - 1);
				break;
			}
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
	if (defaultMaterialIndex >= 0)
	{
		ManifestMaterial defaults{};
		defaults.name = materialNames[static_cast<size_t>(defaultMaterialIndex)];
		for (double& channel : defaults.baseColor)
		{
			channel = 1.0;
		}
		defaults.metallic = 1.0;
		defaults.roughness = 1.0;
		manifestMaterials.push_back(std::move(defaults));
	}
	// COLOR_0 を持つプリミティブのマテリアルに印を付ける(持たないプリミティブは頂点カラー = 白なので、同じマテリアルを共有しても正しい)。
	for (uint32_t meshIndex = 0; meshIndex < model.meshes_count; ++meshIndex)
	{
		const tg3_mesh& gltfMesh{ model.meshes[meshIndex] };
		for (uint32_t primitiveIndex = 0; primitiveIndex < gltfMesh.primitives_count; ++primitiveIndex)
		{
			const tg3_primitive& primitive{ gltfMesh.primitives[primitiveIndex] };
			const int32_t materialIndex{ primitive.material >= 0 ? primitive.material : defaultMaterialIndex };
			if (materialIndex < 0 || static_cast<size_t>(materialIndex) >= manifestMaterials.size())
			{
				continue;
			}
			for (uint32_t attribute = 0; attribute < primitive.attributes_count; ++attribute)
			{
				if (ToStd(primitive.attributes[attribute].key) == "COLOR_0")
				{
					manifestMaterials[static_cast<size_t>(materialIndex)].usesVertexColor = true;
				}
			}
		}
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
	int32_t result{ 0 };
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
				static_cast<float>(metersPerUnit), mesh, defaultMaterialIndex) != zen::GltfMeshImportResult::Succeeded)
			{
				std::printf("[warn] skip mesh '%s' (no triangle geometry)\n", gltfMeshName.c_str());
				outputByMesh.emplace(instance.meshIndex, MeshOutput{});
				continue;
			}
			// COLOR_0 / TEXCOORD_1 を運ぶ(無い属性・全角が白の色は BuildRenderMesh が「持たない」にする。VertexColorUv1.md)。
			zen::RenderMeshBuildOptions buildOptions{};
			buildOptions.vertexAttributes = zen::kMeshVertexAttributeAll;
			const zen::RenderMeshData renderMesh{ zen::BuildRenderMesh(mesh, nullptr, buildOptions) };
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
		manifestNode.meshName = meshName;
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
		for (const std::string& message : zen::TakeGltfGeometryUnsupported())
		{
			sceneUnsupported.push_back(message);
		}
		if (WriteSceneManifest(manifestPath, argv[1], metersPerUnit, manifestNodes, manifestMaterials, sceneUnsupported))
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
