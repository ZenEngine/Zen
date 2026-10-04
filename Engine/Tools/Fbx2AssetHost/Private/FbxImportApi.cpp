// FBX → MeshDescriptor 変換(Zen-Fbx2AssetHost.dll の本体。C ABI は Public/Fbx2AssetHost.h)。
// FBX を読んで MeshDescriptor(ジオメトリ+スキン+モーフ)を構築し、cook 入口(PrepareMeshDescriptorForCook →
// Build*RenderMesh)を通して ImportedMeshGeometry(ZMGI)artifact を書く。C# importer が最終 .znasset を組む。
// MeshDescriptor そのものは ZnMesh/MeshDescriptorCodec.h(ZMDS)で保存可能だが、現行の import 契約は ZMGI のまま。
// スレッド契約: 呼び出しごとの状態しか持たない(ログ受け口はスレッドローカル)= 別ファイルの同時変換可。
#include <Fbx2AssetHost.h>
#include "FbxImport.h"
#include "FbxSkinImport.h"
#include "FbxToolLog.h"
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMeshCook/ImportedAnimation.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Modules/ModuleManager.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ツール DLL のモジュール宣言(DLL 時のメモリオーバーライド + 静的リンクアンカー。1 バイナリ 1 回。詳細は ModuleManager.h)。
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, Fbx2AssetHost)

using zen::FbxLog;

namespace
{
	// cook 入口(PrepareMeshDescriptorForCook / Build*)の診断をコンソールへ出す。
	void PrintMeshIssues(const char* meshName, const std::vector<zen::MeshValidationIssue>& issues)
	{
		for (const zen::MeshValidationIssue& issue : issues)
		{
			const zen::StringView message{ issue.message.ToView() };
			FbxLog(0, "[%s] mesh '%s': %.*s (element=%u)\n",
				issue.severity == zen::MeshValidationSeverity::Error ? "error" : "warn",
				meshName, static_cast<int>(message.Len()),
				reinterpret_cast<const char*>(message.GetData()), issue.elementIndex);
		}
	}

	[[nodiscard]] const char* NodeName(const ufbx_node* node) noexcept
	{
		return node != nullptr && node->name.data != nullptr ? node->name.data : "";
	}

	// メッシュを持つノードを収集する(Unity/UE と同じく「ノード=メッシュアセットの単位」)。
	// LOD の扱いは呼び出し側(CollectMeshLodEntries)が担う — ここは素朴な平坦化のみ。
	void CollectMeshNodes(ufbx_node* node, std::vector<ufbx_node*>& outNodes)
	{
		if (node == nullptr)
		{
			return;
		}
		if (node->mesh != nullptr)
		{
			outNodes.push_back(node);
		}
		for (size_t childIndex = 0; childIndex < node->children.count; ++childIndex)
		{
			CollectMeshNodes(node->children.data[childIndex], outNodes);
		}
	}

	// ===== 離散 LOD グルーピング(SkinnedMeshLod.md)=====
	// FBX の LOD 表現 2 系統を「代表(LOD0)+追加 LOD 列」へ正規化する:
	//  1. LODGroup ノード(子 = LOD レベル。先頭が最詳細)
	//  2. 命名規約 <base>(_|.|␣|-)LOD<N>(大文字小文字不問。区切り必須で "BLOD2" 等の誤爆を防ぐ)
	// 取り込み方針: SkinnedMesh は全 LOD を 1 アセットへ束ねる(cook が per-LOD product 化)。
	// Static の LOD1+ は捨てる(Static の LOD は meshlet LOD の担当=設計の二重化を避ける)。

	struct MeshLodEntry final
	{
		ufbx_node* node{ nullptr };
		int lodIndex{ 0 };          // 0 = 代表(最詳細)
		bool fromLodGroup{ false }; // LODGroup 由来(命名規約グルーピングの対象外)
		std::string displayName{};  // 代表のみ使用: アセット名(LOD サフィックス除去 or LODGroup 名)
	};

	/**
	* 「(先頭 or 区切り)LOD<N>」サフィックスを解析する。戻り true のとき
	* outBase = サフィックス(と直前の区切り)を除いた名前、outIndex = N。base 空は不成立。
	*/
	[[nodiscard]] bool TryParseLodSuffix(const char* name, std::string& outBase, int& outIndex)
	{
		if (name == nullptr)
		{
			return false;
		}
		const size_t length = std::strlen(name);
		size_t digitsBegin = length;
		while (digitsBegin > 0 && name[digitsBegin - 1] >= '0' && name[digitsBegin - 1] <= '9')
		{
			--digitsBegin;
		}
		if (digitsBegin == length || digitsBegin < 3)
		{
			return false; // 末尾に数字が無い / "LOD" が入る余地が無い
		}
		const auto toLower = [](const char c)
		{
			return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
		};
		if (toLower(name[digitsBegin - 3]) != 'l' || toLower(name[digitsBegin - 2]) != 'o'
			|| toLower(name[digitsBegin - 1]) != 'd')
		{
			return false;
		}
		size_t baseEnd = digitsBegin - 3;
		if (baseEnd > 0)
		{
			const char before = name[baseEnd - 1];
			if (before != '_' && before != ' ' && before != '.' && before != '-')
			{
				return false;
			}
			--baseEnd; // 区切りも base から除く
		}
		if (baseEnd == 0)
		{
			return false; // 名前全体が "LOD<N>" は base 無し=グルーピング不成立
		}
		outBase = std::string(name, baseEnd);
		outIndex = std::atoi(name + digitsBegin);
		return true;
	}

	/** LODGroup を解決しながらメッシュノードを LOD エントリ列へ平坦化する(グループは連続で並ぶ)。 */
	void CollectMeshLodEntries(ufbx_node* node, std::vector<MeshLodEntry>& outEntries)
	{
		if (node == nullptr)
		{
			return;
		}
		if (node->attrib_type == UFBX_ELEMENT_LOD_GROUP)
		{
			// LODGroup: 子がそのまま LOD レベル。各レベルの先頭メッシュを採用(複数は未対応=警告)。
			int lodIndex = 0;
			for (size_t childIndex = 0; childIndex < node->children.count; ++childIndex)
			{
				std::vector<ufbx_node*> levelMeshes{};
				CollectMeshNodes(node->children.data[childIndex], levelMeshes);
				if (levelMeshes.empty())
				{
					continue;
				}
				for (size_t extra = 1; extra < levelMeshes.size(); ++extra)
				{
					FbxLog(0, "[lod] LODGroup '%s' level %d: multiple meshes not supported, skipping '%s'\n",
						NodeName(node), lodIndex, NodeName(levelMeshes[extra]));
				}
				MeshLodEntry entry{};
				entry.node = levelMeshes[0];
				entry.lodIndex = lodIndex;
				entry.fromLodGroup = true;
				if (lodIndex == 0)
				{
					// アセット名 = LODGroup 名から "LodGroup" サフィックスを剥がしたもの
					// (UE エクスポートは "<メッシュ名>_LodGroup" と付ける。剥がして素の名前に)。
					std::string display{ NodeName(node) };
					const auto toLower = [](const char c)
					{
						return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
					};
					constexpr const char* kSuffix{ "lodgroup" };
					constexpr size_t kSuffixLength{ 8 };
					if (display.size() > kSuffixLength)
					{
						bool matches{ true };
						for (size_t i = 0; i < kSuffixLength; ++i)
						{
							if (toLower(display[display.size() - kSuffixLength + i]) != kSuffix[i])
							{
								matches = false;
								break;
							}
						}
						if (matches)
						{
							display.resize(display.size() - kSuffixLength);
							while (!display.empty()
								&& (display.back() == '_' || display.back() == ' ' || display.back() == '-'
									|| display.back() == '.'))
							{
								display.pop_back();
							}
						}
					}
					entry.displayName = !display.empty() ? display : std::string{ NodeName(node) };
				}
				outEntries.push_back(std::move(entry));
				++lodIndex;
			}
			return;
		}
		if (node->mesh != nullptr)
		{
			MeshLodEntry entry{};
			entry.node = node;
			entry.displayName = NodeName(node);
			outEntries.push_back(std::move(entry));
		}
		for (size_t childIndex = 0; childIndex < node->children.count; ++childIndex)
		{
			CollectMeshLodEntries(node->children.data[childIndex], outEntries);
		}
	}

	/**
	* 命名規約(<base>_LOD<N>)の後付けグルーピング: LODGroup 由来でないエントリを base 名
	* (大文字小文字不問)で束ね、[代表, LOD1, LOD2, ...] の連続列へ並べ替える。
	* 代表が見つからない LOD ノードは単独メッシュとして残す(黙って捨てない)。
	*/
	[[nodiscard]] std::vector<MeshLodEntry> GroupMeshLodEntries(std::vector<MeshLodEntry> flat)
	{
		const auto keyOf = [](const std::string& text)
		{
			std::string key{ text };
			for (char& c : key)
			{
				c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
			}
			return key;
		};

		// pass1: 命名規約を解析。LOD>0 は base 別の保留リストへ、LOD0 は displayName を base へ剥がす。
		enum class Kind : uint8_t { Plain, NamedLod };
		std::vector<Kind> kinds(flat.size(), Kind::Plain);
		std::vector<int> namedIndices(flat.size(), 0);
		std::unordered_map<std::string, std::vector<size_t>> pendingByBase{};
		for (size_t i = 0; i < flat.size(); ++i)
		{
			if (flat[i].fromLodGroup)
			{
				continue;
			}
			std::string base{};
			int lodIndex{ 0 };
			if (!TryParseLodSuffix(NodeName(flat[i].node), base, lodIndex))
			{
				continue;
			}
			if (lodIndex == 0)
			{
				flat[i].displayName = base; // "X_LOD0" → アセット名 "X"
			}
			else
			{
				kinds[i] = Kind::NamedLod;
				namedIndices[i] = lodIndex;
				pendingByBase[keyOf(base)].push_back(i);
			}
		}

		// pass2: 元の順序で出力し、代表の直後へ保留 LOD を N 昇順で連結する。
		std::vector<MeshLodEntry> result{};
		result.reserve(flat.size());
		std::vector<bool> consumed(flat.size(), false);
		for (size_t i = 0; i < flat.size(); ++i)
		{
			if (consumed[i] || kinds[i] == Kind::NamedLod)
			{
				continue;
			}
			consumed[i] = true;
			const bool namedGroupCandidate{ !flat[i].fromLodGroup && flat[i].lodIndex == 0 };
			result.push_back(flat[i]);
			if (!namedGroupCandidate)
			{
				continue;
			}
			const auto pendingIt = pendingByBase.find(keyOf(flat[i].displayName));
			if (pendingIt == pendingByBase.end())
			{
				continue;
			}
			std::vector<size_t> lods{ pendingIt->second };
			std::sort(lods.begin(), lods.end(),
				[&](const size_t a, const size_t b) { return namedIndices[a] < namedIndices[b]; });
			int nextLod = 1;
			for (const size_t lodEntry : lods)
			{
				if (consumed[lodEntry])
				{
					continue;
				}
				consumed[lodEntry] = true;
				MeshLodEntry entry{ flat[lodEntry] };
				entry.lodIndex = nextLod++; // 欠番(LOD1 無しで LOD2 等)は詰める
				result.push_back(std::move(entry));
			}
		}
		// pass3: 代表が見つからなかった LOD ノード(孤児)は単独メッシュとして残す。
		for (size_t i = 0; i < flat.size(); ++i)
		{
			if (!consumed[i])
			{
				FbxLog(0, "[lod] no representative for '%s', importing as standalone mesh\n",
					NodeName(flat[i].node));
				MeshLodEntry entry{ flat[i] };
				entry.lodIndex = 0;
				result.push_back(std::move(entry));
			}
		}
		return result;
	}

	// ライトを持つノードを収集する(Import Into Level 用。メッシュとは別ツリー走査)。
	void CollectLightNodes(ufbx_node* node, std::vector<ufbx_node*>& outNodes)
	{
		if (node == nullptr)
		{
			return;
		}
		if (node->light != nullptr)
		{
			outNodes.push_back(node);
		}
		for (size_t childIndex = 0; childIndex < node->children.count; ++childIndex)
		{
			CollectLightNodes(node->children.data[childIndex], outNodes);
		}
	}

	// 一様スケール行列(単位変換 U。頂点を m 化する)。
	[[nodiscard]] ufbx_matrix MakeUniformScale(const double scale) noexcept
	{
		ufbx_transform t{};
		t.rotation.w = 1.0;
		t.scale.x = scale;
		t.scale.y = scale;
		t.scale.z = scale;
		return ufbx_transform_to_matrix(&t);
	}

	// 統合(互換)モード用: 全ノードを1メッシュへ合流させるため、global transform まで焼いて整合させる
	// (geometry_to_world は ufbx の変換後ワールド = R·global·geo。ワールドは深い形と同一)。
	// ノード分割の焼き込み(geometric offset + 軸変換 R のみ)は FbxSceneSpace::GeometryBake(FbxImport.h)。
	[[nodiscard]] ufbx_matrix EvaluateCombineBakeTransform(const ufbx_node* node)
	{
		return node->geometry_to_world;
	}

	// ===== シーンマニフェスト(scene.json)=====
	// Import Into Level 用: ノードの配置(transform)・スロット別マテリアル名・マテリアル定義
	// (係数+テクスチャ参照)をメッシュ資産と別に書き出す。メッシュ .znasset 自体は従来どおり
	// ローカル空間・整数スロットのみ(資産の再利用性を保つ)。エディタ(C#)がこれを読んで
	// エンティティ生成とマテリアル復元を行う。

	struct ManifestMaterial
	{
		std::string name{};
		double baseColor[3]{ 0.8, 0.8, 0.8 };
		double roughness{ 0.8 };
		double metallic{ 0.0 };
		std::string albedoTexture{};         // テクスチャの絶対パス(オーサリング時。ufbx_texture.absolute_filename)
		std::string albedoTextureRelative{}; // FBX からの相対パス(ufbx_texture.relative_filename。移動後はこちらが有効なことが多い)
		std::string normalTexture{};
		std::string normalTextureRelative{};
		std::string roughnessTexture{};
		std::string roughnessTextureRelative{};
		std::string metallicTexture{};
		std::string metallicTextureRelative{};
		std::string opacityTexture{};         // 切り抜きのマスク(白 = 不透明)。FBX の TransparentColor / TransparencyFactor スロット
		std::string opacityTextureRelative{};
	};

	struct ManifestNode
	{
		std::string name{};          // FBX ノード名(エンティティ名に使う)
		std::string geometryFile{};  // geometry artifact(outDir 相対。例 "geometry/0000.bin")。一時輸送物
		double t[3]{};        // global transform(座標系は FBX のまま、単位は m 変換済み。頂点と同じ系で整合)
		double q[4]{ 0, 0, 0, 1 };
		double s[3]{ 1, 1, 1 };
		std::vector<std::string> materials{}; // materialSlot 順のマテリアル名
		// スキンメッシュ: palette がシーングローバル(m)のバインド配置まで写すため、
		// エンティティ transform は identity 契約(t/q/s は identity で書く)。
		bool skinned{ false };
		std::string skeleton{}; // skinned 時のスケルトン .znasset ファイル名

		/** 追加 LOD(LOD1..)の geometry artifact(skinned のみ。SkinnedMeshLod.md)。 */
		std::vector<std::string> lodFiles{};
	};

	// FBX ライト → マニフェスト(Import Into Level が PointLight/DirectionalLightComponent を生成する)。
	struct ManifestLight
	{
		std::string name{};
		int type{ 0 };            // 0=point, 1=directional, 2=spot(現状エディタは point 扱い)
		double t[3]{};            // world 位置(m 変換済み)
		double q[4]{ 0, 0, 0, 1 };// world 回転(directional/spot の向き)
		double color[3]{ 1, 1, 1 };
		double intensity{ 1.0 };  // FBX の Intensity(実値。エディタ側でエンジン値へマッピング)
		double radius{ 0.0 };     // 減衰半径(m。FBX far attenuation。0=エディタ既定)
		double innerAngleDeg{ 0.0 };
		double outerAngleDeg{ 0.0 };
	};

	// FBX ライトノードから ManifestLight を抽出する。位置/回転は global transform(深い形・m 変換)。
	[[nodiscard]] ManifestLight ExtractLight(const zen::FbxSceneSpace& space, const ufbx_node* node)
	{
		const ufbx_light* light{ node->light };
		ManifestLight result{};
		result.name = NodeName(node);
		switch (light->type)
		{
		case UFBX_LIGHT_POINT: result.type = 0; break;
		case UFBX_LIGHT_DIRECTIONAL: result.type = 1; break;
		case UFBX_LIGHT_SPOT: result.type = 2; break;
		default: result.type = 0; break; // area/volume → point フォールバック
		}

		const ufbx_matrix global{ space.DeepGlobal(*node) };
		const ufbx_transform trs{ ufbx_matrix_to_transform(&global) };
		result.t[0] = trs.translation.x * space.metersPerFbxUnit;
		result.t[1] = trs.translation.y * space.metersPerFbxUnit;
		result.t[2] = trs.translation.z * space.metersPerFbxUnit;
		result.q[0] = trs.rotation.x; result.q[1] = trs.rotation.y; result.q[2] = trs.rotation.z; result.q[3] = trs.rotation.w;

		result.color[0] = light->color.x; result.color[1] = light->color.y; result.color[2] = light->color.z;
		// FBX の "Intensity" 生値(ufbx_light.intensity は 0.01 倍済みなので props から引く。エディタ側でマッピング)。
		result.intensity = ufbx_find_real(&light->props, "Intensity", light->intensity * 100.0);
		if (ufbx_find_int(&light->props, "EnableFarAttenuation", 0) != 0)
		{
			result.radius = ufbx_find_real(&light->props, "FarAttenuationEnd", 0.0) * space.metersPerFbxUnit;
		}
		result.innerAngleDeg = light->inner_angle;
		result.outerAngleDeg = light->outer_angle;
		return result;
	}

	// マテリアルマップからファイルテクスチャを引く(レイヤードは先頭レイヤーのみ)。
	void ReadTexture(const ufbx_material_map& map, std::string& outAbsolute, std::string& outRelative)
	{
		const ufbx_texture* texture{ map.texture };
		if (texture != nullptr && texture->type == UFBX_TEXTURE_LAYERED && texture->layers.count > 0)
		{
			texture = texture->layers.data[0].texture;
		}
		if (texture == nullptr || texture->type != UFBX_TEXTURE_FILE)
		{
			return;
		}
		outAbsolute = std::string{ texture->absolute_filename.data, texture->absolute_filename.length };
		outRelative = std::string{ texture->relative_filename.data, texture->relative_filename.length };
	}

	[[nodiscard]] ManifestMaterial ExtractMaterial(const ufbx_material& material)
	{
		ManifestMaterial result{};
		result.name = std::string{ material.name.data, material.name.length };

		// Lambert/Phong の古典係数を PBR へ近似変換する(FBX 標準マテリアルの範囲)。
		// 未指定時の既定値は FBX 標準マテリアルのもの(Diffuse 0.2・DiffuseFactor 1・Shininess 20)。
		const ufbx_material_fbx_maps& fbx{ material.fbx };
		ufbx_vec3 diffuse{};
		diffuse.x = diffuse.y = diffuse.z = 0.2;
		if (fbx.diffuse_color.has_value)
		{
			diffuse = fbx.diffuse_color.value_vec3;
		}
		const double factor{ fbx.diffuse_factor.has_value ? fbx.diffuse_factor.value_real : 1.0 };
		if (material.shader_type == UFBX_SHADER_FBX_PHONG)
		{
			result.baseColor[0] = diffuse.x * factor;
			result.baseColor[1] = diffuse.y * factor;
			result.baseColor[2] = diffuse.z * factor;
			// Phong 指数 → roughness(Blinn-Phong 近似: r = sqrt(2/(shininess+2)))。
			const double shininess{ fbx.specular_exponent.has_value ? fbx.specular_exponent.value_real : 20.0 };
			result.roughness = std::sqrt(2.0 / (shininess > 0.0 ? shininess + 2.0 : 2.0));
			if (result.roughness > 1.0) { result.roughness = 1.0; }
			if (result.roughness < 0.04) { result.roughness = 0.04; }
		}
		else if (material.shader_type == UFBX_SHADER_FBX_LAMBERT)
		{
			result.baseColor[0] = diffuse.x * factor;
			result.baseColor[1] = diffuse.y * factor;
			result.baseColor[2] = diffuse.z * factor;
			result.roughness = 1.0; // 鏡面項なし = 完全拡散
		}

		ReadTexture(fbx.diffuse_color, result.albedoTexture, result.albedoTextureRelative);
		ReadTexture(fbx.normal_map, result.normalTexture, result.normalTextureRelative);
		if (result.normalTexture.empty())
		{
			ReadTexture(fbx.bump, result.normalTexture, result.normalTextureRelative);
		}
		// PBR マップは FBX の標準チャンネルが無いため、DCC エクスポータが legacy Phong スロットへ詰めるのが慣例:
		// roughness → ShininessExponent、metallic → AmbientColor。この Sponza もこの規約。
		// (glTF や Maya PBR 拡張の別プロパティ名を使う FBX もあるが、まずこの慣例を拾う。)
		ReadTexture(fbx.specular_exponent, result.roughnessTexture, result.roughnessTextureRelative);
		ReadTexture(fbx.ambient_color, result.metallicTexture, result.metallicTextureRelative);
		// 切り抜き(葉・鎖・格子): 透過のスロットに繋がったテクスチャを「白 = 不透明」のマスクとして渡す
		// (この種の FBX はオパシティマップを TransparentColor へ繋ぐのが慣例。係数だけの透過は扱わない)。
		ReadTexture(fbx.transparency_color, result.opacityTexture, result.opacityTextureRelative);
		if (result.opacityTexture.empty())
		{
			ReadTexture(fbx.transparency_factor, result.opacityTexture, result.opacityTextureRelative);
		}
		return result;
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

	// スキンアセット(骨格 1 本+クリップ群)のマニフェスト記録。
	struct ManifestSkin
	{
		std::string skeletonFile{};
		std::vector<std::pair<std::string, std::string>> clips{}; // (クリップ名, ファイル名)
	};

	[[nodiscard]] bool WriteSceneManifest(const std::string& path, const char* sourcePath,
		double unitScaleFactor, double appliedMetersPerUnit, const std::vector<ManifestNode>& nodes,
		const std::vector<ManifestMaterial>& materials, const std::vector<ManifestLight>& lights,
		const ManifestSkin& skin)
	{
		std::ofstream file{ path, std::ios::binary };
		if (!file)
		{
			return false;
		}
		file << "{\n";
		file << "  \"source\": \"" << EscapeJson(sourcePath != nullptr ? sourcePath : "") << "\",\n";
		file << "  \"unitScaleFactor\": " << unitScaleFactor << ",\n";
		file << "  \"appliedMetersPerUnit\": " << appliedMetersPerUnit << ",\n";
		if (!skin.skeletonFile.empty())
		{
			file << "  \"skeleton\": \"" << EscapeJson(skin.skeletonFile) << "\",\n";
			file << "  \"clips\": [\n";
			for (size_t i = 0; i < skin.clips.size(); ++i)
			{
				file << "    { \"name\": \"" << EscapeJson(skin.clips[i].first) << "\","
					<< " \"file\": \"" << EscapeJson(skin.clips[i].second) << "\" }"
					<< (i + 1 < skin.clips.size() ? ",\n" : "\n");
			}
			file << "  ],\n";
		}
		file << "  \"materials\": [\n";
		for (size_t i = 0; i < materials.size(); ++i)
		{
			const ManifestMaterial& m{ materials[i] };
			file << "    { \"name\": \"" << EscapeJson(m.name) << "\","
				<< " \"baseColor\": [" << m.baseColor[0] << ", " << m.baseColor[1] << ", " << m.baseColor[2] << "],"
				<< " \"roughness\": " << m.roughness << ","
				<< " \"metallic\": " << m.metallic << ","
				<< " \"albedoTexture\": \"" << EscapeJson(m.albedoTexture) << "\","
				<< " \"albedoTextureRelative\": \"" << EscapeJson(m.albedoTextureRelative) << "\","
				<< " \"normalTexture\": \"" << EscapeJson(m.normalTexture) << "\","
				<< " \"normalTextureRelative\": \"" << EscapeJson(m.normalTextureRelative) << "\","
				<< " \"roughnessTexture\": \"" << EscapeJson(m.roughnessTexture) << "\","
				<< " \"roughnessTextureRelative\": \"" << EscapeJson(m.roughnessTextureRelative) << "\","
				<< " \"metallicTexture\": \"" << EscapeJson(m.metallicTexture) << "\","
				<< " \"metallicTextureRelative\": \"" << EscapeJson(m.metallicTextureRelative) << "\","
				<< " \"opacityTexture\": \"" << EscapeJson(m.opacityTexture) << "\","
				<< " \"opacityTextureRelative\": \"" << EscapeJson(m.opacityTextureRelative) << "\" }"
				<< (i + 1 < materials.size() ? ",\n" : "\n");
		}
		file << "  ],\n";
		file << "  \"nodes\": [\n";
		for (size_t i = 0; i < nodes.size(); ++i)
		{
			const ManifestNode& n{ nodes[i] };
			file << "    { \"name\": \"" << EscapeJson(n.name) << "\","
				<< " \"geometry\": { \"file\": \"" << EscapeJson(n.geometryFile) << "\","
				<< " \"kind\": \"" << (n.skinned ? "skinned" : "static") << "\","
				<< " \"codec\": \"ImportedMeshGeometry\","
				<< " \"version\": " << zen::kImportedMeshGeometryVersion << " },";
			if (!n.lodFiles.empty())
			{
				// 追加 LOD(LOD1..)。geometry と同じ記述形式(C# は同じ検証で読む)。
				file << " \"lods\": [";
				for (size_t lod = 0; lod < n.lodFiles.size(); ++lod)
				{
					file << "{ \"file\": \"" << EscapeJson(n.lodFiles[lod]) << "\","
						<< " \"kind\": \"skinned\","
						<< " \"codec\": \"ImportedMeshGeometry\","
						<< " \"version\": " << zen::kImportedMeshGeometryVersion << " }"
						<< (lod + 1 < n.lodFiles.size() ? ", " : "");
				}
				file << "],";
			}
			file << " \"translation\": [" << n.t[0] << ", " << n.t[1] << ", " << n.t[2] << "],"
				<< " \"rotation\": [" << n.q[0] << ", " << n.q[1] << ", " << n.q[2] << ", " << n.q[3] << "],"
				<< " \"scale\": [" << n.s[0] << ", " << n.s[1] << ", " << n.s[2] << "],";
			if (n.skinned)
			{
				file << " \"skinned\": true, \"skeleton\": \"" << EscapeJson(n.skeleton) << "\",";
			}
			file << " \"materials\": [";
			for (size_t slot = 0; slot < n.materials.size(); ++slot)
			{
				file << "\"" << EscapeJson(n.materials[slot]) << "\"" << (slot + 1 < n.materials.size() ? ", " : "");
			}
			file << "] }" << (i + 1 < nodes.size() ? ",\n" : "\n");
		}
		file << "  ],\n";
		file << "  \"lights\": [\n";
		for (size_t i = 0; i < lights.size(); ++i)
		{
			const ManifestLight& l{ lights[i] };
			file << "    { \"name\": \"" << EscapeJson(l.name) << "\","
				<< " \"type\": " << l.type << ","
				<< " \"translation\": [" << l.t[0] << ", " << l.t[1] << ", " << l.t[2] << "],"
				<< " \"rotation\": [" << l.q[0] << ", " << l.q[1] << ", " << l.q[2] << ", " << l.q[3] << "],"
				<< " \"color\": [" << l.color[0] << ", " << l.color[1] << ", " << l.color[2] << "],"
				<< " \"intensity\": " << l.intensity << ","
				<< " \"radius\": " << l.radius << ","
				<< " \"innerAngle\": " << l.innerAngleDeg << ","
				<< " \"outerAngle\": " << l.outerAngleDeg << " }"
				<< (i + 1 < lights.size() ? ",\n" : "\n");
		}
		file << "  ]\n";
		file << "}\n";
		return file.good();
	}

	// ノード名 → ファイル名。出力名は **エディタ採用時の正規化(C# AssetNaming.Sanitize)の不動点**で
	// あること — ツール出力名と採用後のファイル名が一致しないと、再インポートの突き合わせが崩れて
	// unmatched +「name 2」増殖になる(例: テイク名 "Unreal Take" の空白)。
	//   - OS 禁止文字/制御文字は従来どおり '_' へ置換(Sanitize は '_' を残すので不動点。**除去に変えると
	//     旧ツールで取り込んだ既存アセット(例 "Armature|Walk" → Armature_Walk_clip)が一致しなくなる**)。
	//   - 空白と '^' は Sanitize が除去する(旧ツールは残していた=採用時に消えていた)ので、ここでも除去する。
	// 空になったら mesh_<idx>。
	[[nodiscard]] std::string SanitizeName(const char* name, size_t fallbackIndex)
	{
		const std::string_view source{ name != nullptr ? name : "" };
		std::string result{};
		result.reserve(source.size());
		for (const char c : source)
		{
			if (c == '^' || c == ' ')
			{
				continue; // 除去(C# Sanitize と同じ)
			}
			const bool replaced{ c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"'
				|| c == '<' || c == '>' || c == '|' || static_cast<unsigned char>(c) < 0x20 };
			result.push_back(replaced ? '_' : c);
		}
		if (result.empty())
		{
			result = "mesh_" + std::to_string(fallbackIndex);
		}
		return result;
	}
}

namespace
{
	/** ZenImportFbx の本体(ログ受け口は設定済み)。戻り値は終了コード。 */
	int RunFbxImport(const char* inputPath, const char* outputPath, const ZenFbxImportOptions& importOptions)
	{
	// 段階タイマ(前段からの経過 ms を表示。どの段が主因か計測する)。
	auto stageClock = std::chrono::steady_clock::now();
	const auto stageMs = [&stageClock]() -> double
	{
		const auto now = std::chrono::steady_clock::now();
		const double ms{ std::chrono::duration<double, std::milli>(now - stageClock).count() };
		stageClock = now;
		return ms;
	};

	// オプション(--up-axis は ufbx のロード設定に反映する。--unit-scale は単位変換の係数上書き。1 で変換なし)。
	const char upAxisOverride{ importOptions.upAxisOverride };
	if (upAxisOverride != 0 && upAxisOverride != 'y' && upAxisOverride != 'Y' && upAxisOverride != 'z' && upAxisOverride != 'Z')
	{
		FbxLog(2, "[error] invalid up-axis override (expected y or z): %c", upAxisOverride);
		return 4;
	}
	const double unitScaleOverride{ importOptions.metersPerUnitOverride }; // 0 = 自動(SystemUnit から決定)
	if (unitScaleOverride < 0.0 || (unitScaleOverride != unitScaleOverride))
	{
		FbxLog(2, "[error] invalid unit-scale override (must be > 0): %f", unitScaleOverride);
		return 4;
	}
	FbxLog(0, "[1/6] init ufbx\n");
	ufbx_load_opts loadOpts{};
	zen::ConfigureFbxLoadOptions(loadOpts, upAxisOverride);

	FbxLog(0, "[2/6] open %s\n", inputPath);
	FbxLog(0, "[3/6] import scene\n");
	ufbx_error loadError{};
	ufbx_scene* scene{ ufbx_load_file(inputPath, &loadOpts, &loadError) };
	if (scene == nullptr)
	{
		char message[512]{};
		ufbx_format_error(message, sizeof(message), &loadError);
		FbxLog(2, "[error] FBX load failed: %s\n", message);
		return 2;
	}
	// 以降の早期 return で必ず解放する。
	struct SceneGuard final
	{
		ufbx_scene* scene;
		~SceneGuard() { ufbx_free_scene(scene); }
	} sceneGuard{ scene };
	FbxLog(0, "    import: %.0f ms\n", stageMs());
	for (size_t warningIndex = 0; warningIndex < scene->metadata.warnings.count; ++warningIndex)
	{
		const ufbx_warning& warning{ scene->metadata.warnings.data[warningIndex] };
		FbxLog(0, "    [ufbx warn] %s%s\n", warning.description.data,
			warning.count > 1 ? " (repeated)" : "");
	}

	// 軸系変換: FBX はファイルごとに上方向/前方向/手系を宣言する(Blender 既定は Z 上、Maya は Y 上)。
	// Zen の規約は右手系・Y 上・-Z 前方 = FBX SDK の OpenGL 軸系と同一。ufbx の target_axes で root に
	// 回転 R を置き(TRANSFORM_ROOT)、以降の全処理(メッシュ・骨格・クリップ)は FbxSceneSpace の
	// 「深い」規約(頂点へ R を焼き、各ノードのグローバルは node_to_world·R⁻¹)で同じ系に揃える。
	// これをしないと Z 上のソースが倒れたまま入る。--up-axis=<y|z> で宣言を上書きできる。
	{
		const ufbx_coordinate_axes source{ scene->settings.axes };
		const ufbx_coordinate_axes& target{ ufbx_axes_right_handed_y_up };
		const auto axisName{ [](const ufbx_coordinate_axis axis) -> const char*
		{
			switch (axis)
			{
			case UFBX_COORDINATE_AXIS_POSITIVE_X: return "+X";
			case UFBX_COORDINATE_AXIS_NEGATIVE_X: return "-X";
			case UFBX_COORDINATE_AXIS_POSITIVE_Y: return "+Y";
			case UFBX_COORDINATE_AXIS_NEGATIVE_Y: return "-Y";
			case UFBX_COORDINATE_AXIS_POSITIVE_Z: return "+Z";
			case UFBX_COORDINATE_AXIS_NEGATIVE_Z: return "-Z";
			default: return "?";
			}
		} };
		if (upAxisOverride != 0)
		{
			FbxLog(0, "    axis: declaration overridden to %c-up (declared up=%s)\n",
				(upAxisOverride == 'z' || upAxisOverride == 'Z') ? 'Z' : 'Y', axisName(source.up));
		}
		else if (source.right == target.right && source.up == target.up && source.front == target.front)
		{
			FbxLog(0, "    axis: already Y-up right-handed (no conversion)\n");
		}
		else
		{
			FbxLog(0, "    axis: converted (source right=%s up=%s front=%s) -> Y-up right-handed\n",
				axisName(source.right), axisName(source.up), axisName(source.front));
		}
	}

	// 単位変換: ufbx の unit_meters は「1 FBX 単位 = 何 m か」(cm=0.01, m=1)。
	// Zen の規約は 1 unit = 1 m なので、取り込み時に頂点と配置(translation)を m へ変換する
	// (UE/Unity と同じ「エンジン正準単位へのインポート」。cm の Sponza をそのまま使うと 100 倍になる)。
	// --unit-scale=<metersPerFbxUnit> で上書き可能(SystemUnit メタデータが嘘の FBX 向け。1 で変換なし)。
	const double autoMetersPerFbxUnit{ scene->settings.unit_meters > 0.0 ? scene->settings.unit_meters : 0.01 };
	const double metersPerFbxUnit{ unitScaleOverride > 0.0 ? unitScaleOverride : autoMetersPerFbxUnit };
	const ufbx_matrix unitScale{ MakeUniformScale(metersPerFbxUnit) };
	const zen::FbxSceneSpace space{ zen::MakeFbxSceneSpace(*scene, metersPerFbxUnit) };
	FbxLog(0, "    unit: %.4f m per FBX unit (%s; auto=%.4f)\n", metersPerFbxUnit,
		unitScaleOverride > 0.0 ? "override" : "auto from SystemUnit", autoMetersPerFbxUnit);

	// 三角形化はローダ側では行わない。多角形は MeshDescriptor へそのまま取り込み、
	// build 時に正典三角形化(MeshDescriptor::BuildTriangles = earcut。凹多角形対応)する。
	FbxLog(0, "[4/6] (skip triangulate; earcut at build time)\n");

	FbxLog(0, "[5/6] collect mesh nodes\n");
	std::vector<ufbx_node*> meshNodes{};
	CollectMeshNodes(scene->root_node, meshNodes);
	FbxLog(0, "    mesh nodes: %zu\n", meshNodes.size());

	// FBX の UV はネイティブが bottom-left origin(OpenGL/Maya 流。V=0=下端)。エンジンの
	// テクスチャ規約は top-left(D3D12/glTF 流。V=0=上端)なので、取り込み時に V を反転して
	// 正規化する(これをしないとサンプル結果が上下反転する)。
	zen::FbxMeshImportOptions options{};
	options.flipTexCoordV = true;
	int result{ 0 };

	// 互換モード: 出力が .znasset なら従来どおり全ノードを1メッシュへ統合して書く(selftest/手動用)。
	const bool combineToSingle{ std::strlen(outputPath) > 8
		&& std::strcmp(outputPath + std::strlen(outputPath) - 8, ".znasset") == 0 };

	FbxLog(0, "[6/6] build render mesh + write (%s)\n", combineToSingle ? "combine" : "per-node");
	if (combineToSingle)
	{
		zen::MeshDescriptor mesh{};
		for (ufbx_node* node : meshNodes)
		{
			// unitScale を最後に適用(= m 化)。global * geometric の「右が先」の合成順。
			const ufbx_matrix combine{ EvaluateCombineBakeTransform(node) };
			const ufbx_matrix bake{ ufbx_matrix_mul(&unitScale, &combine) };
			(void)zen::AppendFbxMeshToMeshDescriptor(*node->mesh, node, mesh, options, &bake);
		}
		FbxLog(0, "    traverse+build: %.0f ms\n", stageMs());
		std::vector<zen::MeshValidationIssue> meshIssues{};
		if (!zen::PrepareMeshDescriptorForCook(mesh, &meshIssues))
		{
			PrintMeshIssues("(combined)", meshIssues);
			FbxLog(2, "[error] mesh failed cook validation\n");
			return 5;
		}
		const zen::RenderMeshData renderMesh{ zen::BuildRenderMesh(mesh, &meshIssues) };
		PrintMeshIssues("(combined)", meshIssues);
		FbxLog(0, "[ok] renderVertices=%zu indices=%zu subMeshes=%zu\n",
			renderMesh.vertices.size(), renderMesh.indices.size(), renderMesh.subMeshes.size());
		const char8_t* outPath{ reinterpret_cast<const char8_t*>(outputPath) };
		if (zen::WriteMeshAssetFile(outPath, zen::Guid::Generate(), renderMesh))
		{
			FbxLog(0, "[wrote] %s\n", outputPath);
		}
		else
		{
			FbxLog(2, "[error] failed to write %s\n", outputPath);
			result = 3;
		}
	}
	else
	{
		// ノード分割(既定): Unity/UE と同じく「FBX ノード = メッシュアセット」。頂点は**ノードローカル空間**
		// (geometric offset のみ焼く)。シーン内の配置(node transform)はメッシュ資産に混ぜない=再利用可能。
		// 名前はノード名(重複は _N)。
		const std::string outDir{ outputPath };
		std::unordered_set<std::string> usedNames{};
		size_t written{ 0 };

		// Import Into Level 用のマニフェスト収集(配置 transform / スロット別マテリアル名 / マテリアル定義)。
		std::vector<ManifestNode> manifestNodes{};
		std::vector<ManifestMaterial> manifestMaterials{};
		std::unordered_set<std::string> manifestMaterialNames{};
		ManifestSkin manifestSkin{};

		// ===== スキン(骨格 1 本+クリップ群を先に確定。スキンメッシュノードが参照する)=====
		zen::FbxSceneSkeleton sceneSkeleton{};
		const bool hasSkin{ zen::BuildFbxSceneSkeleton(scene, space, sceneSkeleton) };
		zen::Guid skeletonGuid{};
		std::vector<zen::AnimClipData> animClips{}; // cook 相当(ルートモーション抽出済み)= 量子化 AABB の sweep 用
		size_t skinAssetsWritten{ 0 }; // skeleton+clip の出力数(メッシュ 0 のアニメ専用 FBX を成功にする)
		// authoring artifact('ZSKA' / 'ZANA' の生 blob)を書く。最終 .znasset は C# が組む(メッシュの geometry と同じ契約)。
		const auto writeArtifact{ [](const std::string& path, const std::vector<std::byte>& blob) -> bool
		{
			std::ofstream out{ path, std::ios::binary };
			return out.is_open()
				&& out.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size())).good();
		} };
		if (hasSkin)
		{
			skeletonGuid = zen::Guid::Generate();
			const std::string skeletonPath{ outDir + "/skeleton.zska" };
			if (writeArtifact(skeletonPath, zen::BuildImportedSkeleton(sceneSkeleton.data)))
			{
				usedNames.insert("skeleton");
				manifestSkin.skeletonFile = "skeleton.zska";
				++skinAssetsWritten;
				FbxLog(0, "[wrote] %s (joints=%zu)\n", skeletonPath.c_str(), sceneSkeleton.data.joints.size());
			}
			else
			{
				FbxLog(2, "[error] failed to write %s\n", skeletonPath.c_str());
				result = 3;
			}

			std::vector<zen::ImportedAnimClipData> importedClips{};
			std::vector<std::string> clipNames{};
			zen::BakeFbxAnimClips(scene, sceneSkeleton, space, importedClips, clipNames);
			for (size_t clipIndex = 0; clipIndex < importedClips.size(); ++clipIndex)
			{
				std::string clipName{ SanitizeName(clipNames[clipIndex].c_str(), clipIndex) + "_clip" };
				if (!usedNames.insert(clipName).second)
				{
					clipName += "_" + std::to_string(clipIndex);
					usedNames.insert(clipName);
				}
				const std::string clipPath{ outDir + "/" + clipName + ".zana" };
				if (writeArtifact(clipPath, zen::BuildImportedAnimClip(importedClips[clipIndex])))
				{
					manifestSkin.clips.emplace_back(clipNames[clipIndex], clipName + ".zana");
					++skinAssetsWritten;
					FbxLog(0, "[wrote] %s (frames=%u joints=%zu rate=%.1f)\n", clipPath.c_str(),
						importedClips[clipIndex].frameCount, importedClips[clipIndex].jointPathHashes.size(),
						static_cast<double>(importedClips[clipIndex].sampleRate));
				}
				else
				{
					FbxLog(2, "[error] failed to write %s\n", clipPath.c_str());
					result = 3;
				}
				// 量子化 AABB の sweep は cook 既定(ルートモーション抽出)と同じポーズで行う。
				zen::AnimClipData cooked{};
				zen::CookAnimClip(importedClips[clipIndex], zen::AnimClipCookOptions{ .extractRootMotion = true }, cooked);
				animClips.push_back(std::move(cooked));
			}
		}

		// 離散 LOD グルーピング(SkinnedMeshLod.md): LODGroup/命名規約を解決し、
		// [代表(LOD0), LOD1, LOD2, ...] の連続列にする。skinned は全 LOD を 1 アセットへ束ね、
		// static の LOD1+ は捨てる(Static の LOD は meshlet LOD の担当)。
		std::vector<MeshLodEntry> meshEntries{};
		CollectMeshLodEntries(scene->root_node, meshEntries);
		meshEntries = GroupMeshLodEntries(std::move(meshEntries));

		// 直前に書けた代表(LOD0)の状態(後続 LOD エントリの連結先判定)。
		bool lastRepresentativeWritten{ false };
		bool lastRepresentativeSkinned{ false };

		for (size_t nodeIndex = 0; nodeIndex < meshEntries.size(); ++nodeIndex)
		{
			const MeshLodEntry& lodEntry{ meshEntries[nodeIndex] };
			ufbx_node* node{ lodEntry.node };
			const char* nodeName{ NodeName(node) };

			// LOD1+ は skinned 代表への連結のみ。代表が static/未出力なら重い build 前に捨てる。
			if (lodEntry.lodIndex > 0 && (!lastRepresentativeWritten || !lastRepresentativeSkinned))
			{
				FbxLog(0, "[lod] skip LOD%d '%s' (representative is %s)\n", lodEntry.lodIndex,
					nodeName, lastRepresentativeWritten ? "static" : "missing");
				continue;
			}

			zen::MeshDescriptor mesh{};
			// unitScale を最後に適用(頂点を m 化)。法線は inverse-transpose、接線は線形部で変換
			// (FbxImport.cpp の TransformNormal/TransformDirection)= 非一様スケールでも正しい。
			const ufbx_matrix geometryBake{ space.GeometryBake(*node) };
			const ufbx_matrix bake{ ufbx_matrix_mul(&unitScale, &geometryBake) };

			// 診断: 配置(node transform)を持つノードは、ローカル空間資産を原点に置いても元の位置に出ない
			// (=Import Into Level が要る)。負スケールは巻き順反転で背面カリングに消える可能性。
			if (lodEntry.lodIndex == 0)
			{
				const ufbx_matrix global{ space.DeepGlobal(*node) };
				const ufbx_transform trs{ ufbx_matrix_to_transform(&global) };
				const ufbx_vec3 t4{ trs.translation };
				const ufbx_vec3 s4{ trs.scale };
				const ufbx_quat q4{ trs.rotation };
				const auto length3{ [](const double x, const double y, const double z) { return std::sqrt(x * x + y * y + z * z); } };
				const bool hasT{ length3(t4.x, t4.y, t4.z) > 1e-4 };
				const bool hasR{ length3(q4.x, q4.y, q4.z) > 1e-4 };
				const bool hasS{ length3(s4.x - 1.0, s4.y - 1.0, s4.z - 1.0) > 1e-4 };
				const bool negDet{ (s4.x * s4.y * s4.z) < 0.0 };
				const ufbx_vec3 geoT{ node->geometry_transform.translation };
				const bool hasGeo{ length3(geoT.x, geoT.y, geoT.z) > 1e-4 };
				if (hasT || hasR || hasS || negDet || hasGeo)
				{
					FbxLog(0, "[xform] %s T=(%.2f,%.2f,%.2f) Q=(%.3f,%.3f,%.3f,%.3f) S=(%.2f,%.2f,%.2f)%s%s\n",
						nodeName, t4.x, t4.y, t4.z, q4.x, q4.y, q4.z, q4.w, s4.x, s4.y, s4.z,
						negDet ? " NEG-DET" : "", hasGeo ? " GEO" : "");
				}
			}
			if (zen::AppendFbxMeshToMeshDescriptor(*node->mesh, node, mesh, options, &bake)
				!= zen::FbxMeshImportResult::Succeeded)
			{
				FbxLog(1, "[warn] skip node '%s' (empty/invalid mesh)\n", nodeName);
				continue;
			}
			// スキンノードは skin joint 列+point ウェイトも同じ descriptor へ載せる(静的/スキンの
			// 違いは mesh.HasSkin() だけ。選別・量子化・jointBounds は cook 側)。
			zen::FbxNodeSkinData nodeSkin{};
			const bool nodeSkinned{ hasSkin && zen::ExtractFbxNodeSkin(node, sceneSkeleton, space, mesh, nodeSkin) };

			// cook 入口: 検証+不足法線の生成。失敗(壊れた topology/非有限値)は静かに通さずスキップ。
			std::vector<zen::MeshValidationIssue> meshIssues{};
			if (!zen::PrepareMeshDescriptorForCook(mesh, &meshIssues))
			{
				PrintMeshIssues(nodeName, meshIssues);
				FbxLog(1, "[warn] skip node '%s' (failed cook validation)\n", nodeName);
				result = 3;
				continue;
			}

			// スキンノードはウェイト込み溶接+SkinBinding を焼く(メッシュレットは cook 段で生成=静的と同じ)。
			zen::SkinnedRenderMeshData skinnedMesh{};
			zen::RenderMeshData staticMesh{};
			if (nodeSkinned)
			{
				skinnedMesh = zen::BuildSkinnedRenderMesh(mesh, &meshIssues);
				skinnedMesh.skeletonGuid = skeletonGuid;
				// 量子化 AABB = バインド+全クリップ sweep+マージン(ランタイムのスキン済みバッファ格子)。
				zen::SweepSkinnedQuantBounds(sceneSkeleton, animClips,
					zen::Span<const int32_t>{ nodeSkin.skinJointToSkeleton.data(), nodeSkin.skinJointToSkeleton.size() },
					zen::Span<const float>{ skinnedMesh.jointBounds.data(), skinnedMesh.jointBounds.size() },
					/*margin*/ 0.25f, skinnedMesh.quantBoundsMin, skinnedMesh.quantBoundsMax);
			}
			else
			{
				staticMesh = zen::BuildRenderMesh(mesh, &meshIssues);
			}
			PrintMeshIssues(nodeName, meshIssues);
			const zen::RenderMeshData& geometry{ nodeSkinned ? skinnedMesh.base : staticMesh };
			if (geometry.vertices.empty() || geometry.indices.empty())
			{
				FbxLog(1, "[warn] skip node '%s' (no renderable geometry)\n", nodeName);
				continue;
			}

			// 追加 LOD(LOD1..): 代表(直前に push した manifest ノード)へ geometry artifact を連結する。
			// 名前は要らない(アセットは代表の 1 つ。C# composer が LOD bulk として束ねる)。
			if (lodEntry.lodIndex > 0)
			{
				if (!nodeSkinned)
				{
					FbxLog(0, "[lod] skip LOD%d '%s' (not skinned; representative is skinned)\n",
						lodEntry.lodIndex, nodeName);
					continue;
				}
				const std::string geoIndex{ std::to_string(written) };
				const std::string geoName{ "geometry/"
					+ std::string(geoIndex.size() < 4 ? 4 - geoIndex.size() : 0, '0') + geoIndex + ".bin" };
				const std::string outPath{ outDir + "/" + geoName };
				const std::vector<std::byte> blob{ zen::BuildImportedSkinnedMeshGeometry(skinnedMesh) };
				std::filesystem::create_directories(outDir + "/geometry");
				std::ofstream out{ outPath, std::ios::binary };
				const bool wroteLod{ out.is_open()
					&& out.write(reinterpret_cast<const char*>(blob.data()),
						static_cast<std::streamsize>(blob.size())).good() };
				if (wroteLod)
				{
					++written;
					manifestNodes.back().lodFiles.push_back(geoName);
					FbxLog(0, "[wrote] %s (LOD%d of '%s', vertices=%zu)\n", outPath.c_str(),
						lodEntry.lodIndex, manifestNodes.back().name.c_str(), geometry.vertices.size());
				}
				else
				{
					FbxLog(2, "[error] failed to write %s\n", outPath.c_str());
					result = 3;
				}
				continue;
			}

			std::string name{ SanitizeName(
				!lodEntry.displayName.empty() ? lodEntry.displayName.c_str() : nodeName, nodeIndex) };
			if (!usedNames.insert(name).second)
			{
				size_t suffix{ 1 };
				std::string candidate;
				do { candidate = name + "_" + std::to_string(suffix++); } while (!usedNames.insert(candidate).second);
				name = std::move(candidate);
			}
			// geometry artifact(一時輸送物)。最終 .znasset の所有者は C# importer — GUID 採番も C# 側。
			const std::string geoIndex{ std::to_string(written) };
			const std::string geoName{ "geometry/"
				+ std::string(geoIndex.size() < 4 ? 4 - geoIndex.size() : 0, '0') + geoIndex + ".bin" };
			const std::string outPath{ outDir + "/" + geoName };
			const std::vector<std::byte> blob{ nodeSkinned
				? zen::BuildImportedSkinnedMeshGeometry(skinnedMesh)
				: zen::BuildImportedMeshGeometry(staticMesh) };
			bool wroteAsset{ false };
			{
				std::filesystem::create_directories(outDir + "/geometry");
				std::ofstream out{ outPath, std::ios::binary };
				wroteAsset = out.is_open()
					&& out.write(reinterpret_cast<const char*>(blob.data()),
						static_cast<std::streamsize>(blob.size())).good();
			}
			if (wroteAsset)
			{
				FbxLog(0, "[wrote] %s (vertices=%zu subMeshes=%zu%s)\n",
					outPath.c_str(), geometry.vertices.size(), geometry.subMeshes.size(),
					nodeSkinned ? " skinned" : "");
				++written;

				// マニフェストへノードを記録する。transform は global(階層を畳んだ配置)。
				// translation は頂点と同じく m へ変換する(回転/スケールは相対値なのでそのまま)。
				// スキンノードは identity 契約(palette がバインド配置まで写す)なので既定値のまま。
				ManifestNode manifestNode{};
				manifestNode.name = !lodEntry.displayName.empty() ? lodEntry.displayName : name;
				manifestNode.geometryFile = geoName;
				if (nodeSkinned)
				{
					manifestNode.skinned = true;
					manifestNode.skeleton = manifestSkin.skeletonFile;
				}
				else
				{
					// 深い形のグローバル(node_to_world·R⁻¹)。頂点に焼いた R と対で world が保たれる。
					const ufbx_matrix global{ space.DeepGlobal(*node) };
					const ufbx_transform trs{ ufbx_matrix_to_transform(&global) };
					manifestNode.t[0] = trs.translation.x * metersPerFbxUnit;
					manifestNode.t[1] = trs.translation.y * metersPerFbxUnit;
					manifestNode.t[2] = trs.translation.z * metersPerFbxUnit;
					manifestNode.q[0] = trs.rotation.x; manifestNode.q[1] = trs.rotation.y;
					manifestNode.q[2] = trs.rotation.z; manifestNode.q[3] = trs.rotation.w;
					manifestNode.s[0] = trs.scale.x; manifestNode.s[1] = trs.scale.y; manifestNode.s[2] = trs.scale.z;
				}

				// materialSlot 順のマテリアル名 = MeshDescriptor の polygon group(取り込み時にスロット順で追加済み)。
				for (const zen::MeshPolygonGroup& group : mesh.GetPolygonGroups())
				{
					manifestNode.materials.emplace_back(
						reinterpret_cast<const char*>(group.name.GetData()), group.name.Len());
				}
				manifestNodes.push_back(std::move(manifestNode));

				// マテリアル定義(名前で一意化。ノード間で共有されるものは1回だけ)。
				// マテリアル列 = ノードのインスタンス別リスト(空ならメッシュ側)。AppendFbxMeshToMeshDescriptor と同じ選択。
				const ufbx_material_list& nodeMaterials{ node->materials.count > 0 ? node->materials : node->mesh->materials };
				for (size_t materialIndex = 0; materialIndex < nodeMaterials.count; ++materialIndex)
				{
					const ufbx_material* material{ nodeMaterials.data[materialIndex] };
					if (material == nullptr)
					{
						continue;
					}
					const std::string materialName{ material->name.data, material->name.length };
					if (manifestMaterialNames.insert(materialName).second)
					{
						manifestMaterials.push_back(ExtractMaterial(*material));
					}
				}
			}
			else
			{
				FbxLog(2, "[error] failed to write %s\n", outPath.c_str());
				result = 3;
			}
			// 後続の LOD エントリ(LOD1..)の連結先判定(skinned 代表だけが LOD を受け取る)。
			lastRepresentativeWritten = wroteAsset;
			lastRepresentativeSkinned = wroteAsset && nodeSkinned;
		}
		FbxLog(0, "[ok] wrote %zu/%zu mesh assets in %.0f ms\n", written, meshEntries.size(), stageMs());

		// FBX ライトを収集する(Import Into Level が PointLight/DirectionalLightComponent を生成)。
		std::vector<ManifestLight> manifestLights{};
		{
			std::vector<ufbx_node*> lightNodes{};
			CollectLightNodes(scene->root_node, lightNodes);
			manifestLights.reserve(lightNodes.size());
			for (ufbx_node* lightNode : lightNodes)
			{
				manifestLights.push_back(ExtractLight(space, lightNode));
			}
			FbxLog(0, "    light nodes: %zu\n", lightNodes.size());
		}

		// シーンマニフェスト(scene.json)。エディタの Import Into Level がエンティティ生成・
		// マテリアル復元に使う。頂点・translation は m へ変換済み(unitScaleFactor は変換に使った
		// 元 FBX の係数の記録。エディタ側で再適用しないこと)。
		// アニメ専用 FBX(メッシュ 0・skeleton/clip のみ)でも manifest は書く —
		// エディタの ImportGroupIndex(clip→既定 Skeleton)記録は scene.json の skeleton/clips が出どころ。
		if (written > 0 || skinAssetsWritten > 0)
		{
			// FBX SDK の SystemUnit::GetScaleFactor()(1 FBX 単位 = 何 cm か)と同じ値を記録する。
			const double unitScaleFactor{ scene->settings.unit_meters * 100.0 };
			const std::string manifestPath{ outDir + "/scene.json" };
			if (WriteSceneManifest(manifestPath, inputPath, unitScaleFactor, metersPerFbxUnit, manifestNodes, manifestMaterials, manifestLights, manifestSkin))
			{
				FbxLog(0, "[wrote] %s (nodes=%zu materials=%zu lights=%zu)\n",
					manifestPath.c_str(), manifestNodes.size(), manifestMaterials.size(), manifestLights.size());
			}
			else
			{
				FbxLog(1, "[warn] failed to write %s (Import Into Level 情報なしで続行)\n", manifestPath.c_str());
			}
		}
		if (written == 0 && skinAssetsWritten == 0 && result == 0)
		{
			result = 3; // 1つも書けなかったら失敗扱い(空 FBX 等)
		}
	}

	return result;
}
}

extern "C"
{
	int ZenImportFbx(const char* inputPath, const char* outputPath, const ZenFbxImportOptions* options,
		ZenFbxLogFn log, void* logUser)
	{
		zen::FbxLogScope logScope{ log, logUser };
		if (inputPath == nullptr || outputPath == nullptr || inputPath[0] == '\0' || outputPath[0] == '\0')
		{
			FbxLog(2, "[error] ZenImportFbx: input/output path is empty");
			return 4;
		}
		ZenFbxImportOptions resolved{};
		resolved.size = sizeof(ZenFbxImportOptions);
		if (options != nullptr)
		{
			// 呼び出し側の構造体サイズぶんだけ取り込む(将来の末尾追加に対する前方互換)。
			const uint32_t copySize{ options->size < sizeof(ZenFbxImportOptions) ? options->size : static_cast<uint32_t>(sizeof(ZenFbxImportOptions)) };
			std::memcpy(&resolved, options, copySize);
			resolved.size = sizeof(ZenFbxImportOptions);
		}
		return RunFbxImport(inputPath, outputPath, resolved);
	}

	int ZenRunFbxSelfTest(const char* outputPath, ZenFbxLogFn log, void* logUser)
	{
		zen::FbxLogScope logScope{ log, logUser };
		if (outputPath == nullptr)
		{
			return 10;
		}
		// FBX 無しで znasset 書き出し/bulk 往復を検証する自己テスト(三角形を出力)。
		zen::RenderMeshData mesh{};
		mesh.vertices = {
			zen::StaticMeshVertex{ { -0.5f, -0.5f, 0.0f }, { 0, 0, 1 }, { 0, 0 } },
			zen::StaticMeshVertex{ {  0.5f, -0.5f, 0.0f }, { 0, 0, 1 }, { 1, 0 } },
			zen::StaticMeshVertex{ {  0.0f,  0.5f, 0.0f }, { 0, 0, 1 }, { 0.5f, 1 } },
		};
		mesh.indices = { 0, 1, 2 };
		mesh.subMeshes.push_back(zen::StaticMeshSubMesh{ 0, 3, 0 });
		const char8_t* outPath8{ reinterpret_cast<const char8_t*>(outputPath) };
		const bool wrote{ zen::WriteMeshAssetFile(outPath8, zen::Guid::Generate(), mesh) };

		// 書いたものを読み戻して往復検証する。結果は終了コードで通知する(0=往復OK)。
		zen::RenderMeshData back{};
		const bool read{ zen::ReadMeshAssetFile(outPath8, back) };
		const bool roundTrip{ wrote && read
			&& back.vertices.size() == 3 && back.indices.size() == 3 && back.subMeshes.size() == 1 };
		FbxLog(0, "selftest wrote=%d read=%d roundTrip=%d", wrote ? 1 : 0, read ? 1 : 0, roundTrip ? 1 : 0);
		return roundTrip ? 0 : 10; // 10 = 往復失敗(FBX パスの 2/3 と区別)
	}

	int ZenRunFbxSkinSelfTest(const char* outputDir, ZenFbxLogFn log, void* logUser)
	{
		zen::FbxLogScope logScope{ log, logUser };
		return outputDir != nullptr ? zen::RunFbxSkinSelfTest(outputDir) : 11;
	}
}
