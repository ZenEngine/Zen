// FBX → MeshDescriptor 変換ツール(Phase2: 取り込みの土台)。
// 現状: FBX を読み MeshDescriptor を構築して統計を出力する。
// 次段: MeshDescriptor を .znasset へシリアライズ(SaveAssetFile)し、StaticMeshCooker が cook する。
#include "FbxImport.h"
#include "FbxSkinImport.h"
#include <ZnMesh/MeshDescriptor.h>
#include <ZnMeshCook/ImportedMeshGeometry.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Memory/Memory.h>

#include <fbxsdk.h>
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

// 各 EXE/DLL は global new/delete を zen::Memory(単一共有ヒープ)へ流す規約。
// これが無いと DLL 側で確保した STL を本 exe の既定CRTヒープで解放し、ヒープ不一致クラッシュになる。
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

namespace
{
	// cook 入口(PrepareMeshDescriptorForCook / Build*)の診断をコンソールへ出す。
	void PrintMeshIssues(const char* meshName, const std::vector<zen::MeshValidationIssue>& issues)
	{
		for (const zen::MeshValidationIssue& issue : issues)
		{
			const zen::StringView message{ issue.message.ToView() };
			std::printf("[%s] mesh '%s': %.*s (element=%u)\n",
				issue.severity == zen::MeshValidationSeverity::Error ? "error" : "warn",
				meshName, static_cast<int>(message.Len()),
				reinterpret_cast<const char*>(message.GetData()), issue.elementIndex);
		}
	}

	// メッシュを持つノードを収集する(Unity/UE と同じく「ノード=メッシュアセットの単位」)。
	// LOD の扱いは呼び出し側(CollectMeshLodEntries)が担う — ここは素朴な平坦化のみ。
	void CollectMeshNodes(fbxsdk::FbxNode* node, std::vector<fbxsdk::FbxNode*>& outNodes)
	{
		if (node == nullptr)
		{
			return;
		}
		if (node->GetMesh() != nullptr)
		{
			outNodes.push_back(node);
		}
		for (int childIndex = 0; childIndex < node->GetChildCount(); ++childIndex)
		{
			CollectMeshNodes(node->GetChild(childIndex), outNodes);
		}
	}

	// ===== 離散 LOD グルーピング(SkinnedMeshLod.md)=====
	// FBX の LOD 表現 2 系統を「代表(LOD0)+追加 LOD 列」へ正規化する:
	//  1. FbxLODGroup ノード(子 = LOD レベル。先頭が最詳細)
	//  2. 命名規約 <base>(_|.|␣|-)LOD<N>(大文字小文字不問。区切り必須で "BLOD2" 等の誤爆を防ぐ)
	// 取り込み方針: SkinnedMesh は全 LOD を 1 アセットへ束ねる(cook が per-LOD product 化)。
	// Static の LOD1+ は捨てる(Static の LOD は meshlet LOD の担当=設計の二重化を避ける)。

	struct MeshLodEntry final
	{
		fbxsdk::FbxNode* node{ nullptr };
		int lodIndex{ 0 };          // 0 = 代表(最詳細)
		bool fromLodGroup{ false }; // FbxLODGroup 由来(命名規約グルーピングの対象外)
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
	void CollectMeshLodEntries(fbxsdk::FbxNode* node, std::vector<MeshLodEntry>& outEntries)
	{
		if (node == nullptr)
		{
			return;
		}
		if (const fbxsdk::FbxNodeAttribute* attribute{ node->GetNodeAttribute() };
			attribute != nullptr && attribute->GetAttributeType() == fbxsdk::FbxNodeAttribute::eLODGroup)
		{
			// FbxLODGroup: 子がそのまま LOD レベル。各レベルの先頭メッシュを採用(複数は未対応=警告)。
			int lodIndex = 0;
			for (int childIndex = 0; childIndex < node->GetChildCount(); ++childIndex)
			{
				std::vector<fbxsdk::FbxNode*> levelMeshes{};
				CollectMeshNodes(node->GetChild(childIndex), levelMeshes);
				if (levelMeshes.empty())
				{
					continue;
				}
				for (size_t extra = 1; extra < levelMeshes.size(); ++extra)
				{
					std::printf("[lod] LODGroup '%s' level %d: multiple meshes not supported, skipping '%s'\n",
						node->GetName(), lodIndex, levelMeshes[extra]->GetName());
				}
				MeshLodEntry entry{};
				entry.node = levelMeshes[0];
				entry.lodIndex = lodIndex;
				entry.fromLodGroup = true;
				if (lodIndex == 0)
				{
					// アセット名 = LODGroup 名から "LodGroup" サフィックスを剥がしたもの
					// (UE エクスポートは "<メッシュ名>_LodGroup" と付ける。剥がして素の名前に)。
					std::string display{ node->GetName() != nullptr ? node->GetName() : "" };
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
					entry.displayName = !display.empty() ? display
						: (node->GetName() != nullptr ? node->GetName() : "");
				}
				outEntries.push_back(std::move(entry));
				++lodIndex;
			}
			return;
		}
		if (node->GetMesh() != nullptr)
		{
			MeshLodEntry entry{};
			entry.node = node;
			entry.displayName = node->GetName() != nullptr ? node->GetName() : "";
			outEntries.push_back(std::move(entry));
		}
		for (int childIndex = 0; childIndex < node->GetChildCount(); ++childIndex)
		{
			CollectMeshLodEntries(node->GetChild(childIndex), outEntries);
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
			if (!TryParseLodSuffix(flat[i].node->GetName(), base, lodIndex))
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
				std::printf("[lod] no representative for '%s', importing as standalone mesh\n",
					flat[i].node->GetName());
				MeshLodEntry entry{ flat[i] };
				entry.lodIndex = 0;
				result.push_back(std::move(entry));
			}
		}
		return result;
	}

	// ライトを持つノードを収集する(Import Into Level 用。メッシュとは別ツリー走査)。
	void CollectLightNodes(fbxsdk::FbxNode* node, std::vector<fbxsdk::FbxNode*>& outNodes)
	{
		if (node == nullptr)
		{
			return;
		}
		if (node->GetLight() != nullptr)
		{
			outNodes.push_back(node);
		}
		for (int childIndex = 0; childIndex < node->GetChildCount(); ++childIndex)
		{
			CollectLightNodes(node->GetChild(childIndex), outNodes);
		}
	}

	// geometric offset(ピボット補正)。メッシュ自身の空間の一部なので頂点へ焼く(Unity/UE と同じ)。
	// **ノードの transform(親子/配置)は焼かない**: メッシュ資産はローカル空間で再利用可能にし、
	// シーン内の位置はエンティティ配置(将来の Import Into Level)が持つ。
	[[nodiscard]] fbxsdk::FbxAMatrix EvaluateGeometricOffset(fbxsdk::FbxNode* node)
	{
		return fbxsdk::FbxAMatrix{
			node->GetGeometricTranslation(fbxsdk::FbxNode::eSourcePivot),
			node->GetGeometricRotation(fbxsdk::FbxNode::eSourcePivot),
			node->GetGeometricScaling(fbxsdk::FbxNode::eSourcePivot) };
	}

	// 統合(互換)モード用: 全ノードを1メッシュへ合流させるため、global transform まで焼いて整合させる。
	[[nodiscard]] fbxsdk::FbxAMatrix EvaluateCombineBakeTransform(fbxsdk::FbxNode* node)
	{
		return node->EvaluateGlobalTransform() * EvaluateGeometricOffset(node);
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
		std::string albedoTexture{};         // FbxFileTexture::GetFileName()(オーサリング時の絶対パス)
		std::string albedoTextureRelative{}; // GetRelativeFileName()(FBX からの相対。移動後はこちらが有効なことが多い)
		std::string normalTexture{};
		std::string normalTextureRelative{};
		std::string roughnessTexture{};
		std::string roughnessTextureRelative{};
		std::string metallicTexture{};
		std::string metallicTextureRelative{};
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

	// FBX ライトノードから ManifestLight を抽出する。位置/回転は global transform(m 変換)。
	[[nodiscard]] ManifestLight ExtractLight(fbxsdk::FbxNode* node, double metersPerFbxUnit)
	{
		const fbxsdk::FbxLight* light{ node->GetLight() };
		ManifestLight result{};
		result.name = node->GetName() != nullptr ? node->GetName() : "";
		switch (light->LightType.Get())
		{
		case fbxsdk::FbxLight::ePoint: result.type = 0; break;
		case fbxsdk::FbxLight::eDirectional: result.type = 1; break;
		case fbxsdk::FbxLight::eSpot: result.type = 2; break;
		default: result.type = 0; break; // area/volume → point フォールバック
		}

		const fbxsdk::FbxAMatrix global{ node->EvaluateGlobalTransform() };
		const fbxsdk::FbxVector4 t{ global.GetT() * metersPerFbxUnit };
		const fbxsdk::FbxQuaternion q{ global.GetQ() };
		result.t[0] = t[0]; result.t[1] = t[1]; result.t[2] = t[2];
		result.q[0] = q[0]; result.q[1] = q[1]; result.q[2] = q[2]; result.q[3] = q[3];

		const fbxsdk::FbxDouble3 c{ light->Color.Get() };
		result.color[0] = c[0]; result.color[1] = c[1]; result.color[2] = c[2];
		result.intensity = light->Intensity.Get();
		if (light->EnableFarAttenuation.Get())
		{
			result.radius = light->FarAttenuationEnd.Get() * metersPerFbxUnit;
		}
		result.innerAngleDeg = light->InnerAngle.Get();
		result.outerAngleDeg = light->OuterAngle.Get();
		return result;
	}

	// プロパティからファイルテクスチャを引く(レイヤードは先頭のみ)。
	void ReadTexture(const fbxsdk::FbxSurfaceMaterial& material, const char* propertyName,
		std::string& outAbsolute, std::string& outRelative)
	{
		const fbxsdk::FbxProperty prop{ material.FindProperty(propertyName) };
		if (!prop.IsValid())
		{
			return;
		}
		if (const auto* texture{ prop.GetSrcObject<fbxsdk::FbxFileTexture>(0) })
		{
			outAbsolute = texture->GetFileName() != nullptr ? texture->GetFileName() : "";
			outRelative = texture->GetRelativeFileName() != nullptr ? texture->GetRelativeFileName() : "";
		}
	}

	[[nodiscard]] ManifestMaterial ExtractMaterial(const fbxsdk::FbxSurfaceMaterial& material)
	{
		ManifestMaterial result{};
		result.name = material.GetName() != nullptr ? material.GetName() : "";

		// Lambert/Phong の古典係数を PBR へ近似変換する(FBX 標準マテリアルの範囲)。
		if (material.GetClassId().Is(fbxsdk::FbxSurfacePhong::ClassId))
		{
			const auto& phong{ static_cast<const fbxsdk::FbxSurfacePhong&>(material) };
			const fbxsdk::FbxDouble3 diffuse{ phong.Diffuse.Get() };
			const double factor{ phong.DiffuseFactor.Get() };
			result.baseColor[0] = diffuse[0] * factor;
			result.baseColor[1] = diffuse[1] * factor;
			result.baseColor[2] = diffuse[2] * factor;
			// Phong 指数 → roughness(Blinn-Phong 近似: r = sqrt(2/(shininess+2)))。
			const double shininess{ phong.Shininess.Get() };
			result.roughness = std::sqrt(2.0 / (shininess > 0.0 ? shininess + 2.0 : 2.0));
			if (result.roughness > 1.0) { result.roughness = 1.0; }
			if (result.roughness < 0.04) { result.roughness = 0.04; }
		}
		else if (material.GetClassId().Is(fbxsdk::FbxSurfaceLambert::ClassId))
		{
			const auto& lambert{ static_cast<const fbxsdk::FbxSurfaceLambert&>(material) };
			const fbxsdk::FbxDouble3 diffuse{ lambert.Diffuse.Get() };
			const double factor{ lambert.DiffuseFactor.Get() };
			result.baseColor[0] = diffuse[0] * factor;
			result.baseColor[1] = diffuse[1] * factor;
			result.baseColor[2] = diffuse[2] * factor;
			result.roughness = 1.0; // 鏡面項なし = 完全拡散
		}

		ReadTexture(material, fbxsdk::FbxSurfaceMaterial::sDiffuse, result.albedoTexture, result.albedoTextureRelative);
		ReadTexture(material, fbxsdk::FbxSurfaceMaterial::sNormalMap, result.normalTexture, result.normalTextureRelative);
		if (result.normalTexture.empty())
		{
			ReadTexture(material, fbxsdk::FbxSurfaceMaterial::sBump, result.normalTexture, result.normalTextureRelative);
		}
		// PBR マップは FBX の標準チャンネルが無いため、DCC エクスポータが legacy Phong スロットへ詰めるのが慣例:
		// roughness → ShininessExponent(sShininess)、metallic → AmbientColor(sAmbient)。この Sponza もこの規約。
		// (glTF や Maya PBR 拡張の別プロパティ名を使う FBX もあるが、まずこの慣例を拾う。)
		ReadTexture(material, fbxsdk::FbxSurfaceMaterial::sShininess, result.roughnessTexture, result.roughnessTextureRelative);
		ReadTexture(material, fbxsdk::FbxSurfaceMaterial::sAmbient, result.metallicTexture, result.metallicTextureRelative);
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
				<< " \"metallicTextureRelative\": \"" << EscapeJson(m.metallicTextureRelative) << "\" }"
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

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		std::printf("usage: Fbx2Asset <input.fbx> <outputDir> [options]      (メッシュノードごとに <node>.znasset を出力)\n");
		std::printf("       Fbx2Asset <input.fbx> <output.znasset> [options] (互換: 全ノードを1メッシュへ統合)\n");
		std::printf("       Fbx2Asset --selftest <output.znasset>\n");
		std::printf("options:\n");
		std::printf("  --unit-scale=<metersPerFbxUnit>  単位変換の係数を指定(省略時は FBX の SystemUnit から自動決定。\n");
		std::printf("                                   例: cm アセット=0.01、変換なし=1。メタデータが嘘の FBX 向け)\n");
		return 1;
	}

	// スキン経路の自己テスト(FBX ファイル不要=シーンをプログラム生成して本番経路を通す)。
	if (argc >= 3 && std::strcmp(argv[1], "--selftest-skin") == 0)
	{
		return zen::RunFbxSkinSelfTest(argv[2]);
	}

	// FBX 無しで znasset 書き出し/bulk 往復を検証する自己テスト(三角形を出力)。
	if (argc >= 3 && std::strcmp(argv[1], "--selftest") == 0)
	{
		zen::RenderMeshData mesh{};
		mesh.vertices = {
			zen::StaticMeshVertex{ { -0.5f, -0.5f, 0.0f }, { 0, 0, 1 }, { 0, 0 } },
			zen::StaticMeshVertex{ {  0.5f, -0.5f, 0.0f }, { 0, 0, 1 }, { 1, 0 } },
			zen::StaticMeshVertex{ {  0.0f,  0.5f, 0.0f }, { 0, 0, 1 }, { 0.5f, 1 } },
		};
		mesh.indices = { 0, 1, 2 };
		mesh.subMeshes.push_back(zen::StaticMeshSubMesh{ 0, 3, 0 });
		const char8_t* outPath8{ reinterpret_cast<const char8_t*>(argv[2]) };
		const bool wrote{ zen::WriteMeshAssetFile(outPath8, zen::Guid::Generate(), mesh) };

		// 書いたものを読み戻して往復検証する。結果は終了コードで通知する(0=往復OK)。
		zen::RenderMeshData back{};
		const bool read{ zen::ReadMeshAssetFile(outPath8, back) };
		const bool roundTrip{ wrote && read
			&& back.vertices.size() == 3 && back.indices.size() == 3 && back.subMeshes.size() == 1 };
		std::printf("selftest wrote=%d read=%d roundTrip=%d\n", wrote ? 1 : 0, read ? 1 : 0, roundTrip ? 1 : 0);
		return roundTrip ? 0 : 10; // 10 = 往復失敗(FBX パスの 2/3 と区別)
	}

	// 段階ログは即時フラッシュする(パイプ/リダイレクト下でもどこで止まったか分かるように)。
	std::setvbuf(stdout, nullptr, _IONBF, 0);

	// 段階タイマ(前段からの経過 ms を表示。どの段が主因か計測する)。
	auto stageClock = std::chrono::steady_clock::now();
	const auto stageMs = [&stageClock]() -> double
	{
		const auto now = std::chrono::steady_clock::now();
		const double ms{ std::chrono::duration<double, std::milli>(now - stageClock).count() };
		stageClock = now;
		return ms;
	};

	std::printf("[1/6] init FBX SDK\n");
	fbxsdk::FbxManager* manager = fbxsdk::FbxManager::Create();
	fbxsdk::FbxIOSettings* ioSettings = fbxsdk::FbxIOSettings::Create(manager, IOSROOT);
	manager->SetIOSettings(ioSettings);

	std::printf("[2/6] open %s\n", argv[1]);
	fbxsdk::FbxImporter* importer = fbxsdk::FbxImporter::Create(manager, "");
	if (!importer->Initialize(argv[1], -1, manager->GetIOSettings()))
	{
		std::printf("[error] FBX initialize failed: %s\n", importer->GetStatus().GetErrorString());
		manager->Destroy();
		return 2;
	}

	stageMs(); // ここまで(init+open)の計測開始点をリセット
	std::printf("[3/6] import scene\n");
	fbxsdk::FbxScene* scene = fbxsdk::FbxScene::Create(manager, "scene");
	importer->Import(scene);
	importer->Destroy();
	std::printf("    import: %.0f ms\n", stageMs());

	// 単位変換: FBX の正準単位は cm(GetScaleFactor は「1 FBX 単位 = 何 cm か」: cm=1, m=100)。
	// Zen の規約は 1 unit = 1 m なので、取り込み時に頂点と配置(translation)を m へ変換する
	// (UE/Unity と同じ「エンジン正準単位へのインポート」。cm の Sponza をそのまま使うと 100 倍になる)。
	// --unit-scale=<metersPerFbxUnit> で上書き可能(SystemUnit メタデータが嘘の FBX 向け。1 で変換なし)。
	double unitScaleOverride{ 0.0 }; // 0 = 自動(SystemUnit から決定)
	for (int argIndex = 3; argIndex < argc; ++argIndex)
	{
		if (std::strncmp(argv[argIndex], "--unit-scale=", 13) == 0)
		{
			unitScaleOverride = std::atof(argv[argIndex] + 13);
			if (unitScaleOverride <= 0.0)
			{
				std::printf("[error] invalid --unit-scale (must be > 0): %s\n", argv[argIndex]);
				manager->Destroy();
				return 4;
			}
		}
	}
	const double autoMetersPerFbxUnit{ scene->GetGlobalSettings().GetSystemUnit().GetScaleFactor() / 100.0 };
	const double metersPerFbxUnit{ unitScaleOverride > 0.0 ? unitScaleOverride : autoMetersPerFbxUnit };
	fbxsdk::FbxAMatrix unitScale{};
	unitScale.SetS(fbxsdk::FbxVector4(metersPerFbxUnit, metersPerFbxUnit, metersPerFbxUnit));
	std::printf("    unit: %.4f m per FBX unit (%s; auto=%.4f)\n", metersPerFbxUnit,
		unitScaleOverride > 0.0 ? "override" : "auto from SystemUnit", autoMetersPerFbxUnit);

	// 三角形化は FBX SDK の Triangulate を使わない(Sponza で ~85s と激遅)。多角形は MeshDescriptor へ
	// そのまま取り込み、build 時に正典三角形化(MeshDescriptor::BuildTriangles = earcut。凹多角形対応)する。
	std::printf("[4/6] (skip FBX triangulate; earcut at build time)\n");

	std::printf("[5/6] collect mesh nodes\n");
	std::vector<fbxsdk::FbxNode*> meshNodes{};
	CollectMeshNodes(scene->GetRootNode(), meshNodes);
	std::printf("    mesh nodes: %zu\n", meshNodes.size());

	// FBX の UV はネイティブが bottom-left origin(OpenGL/Maya 流。V=0=下端)。エンジンの
	// テクスチャ規約は top-left(D3D12/glTF 流。V=0=上端)なので、取り込み時に V を反転して
	// 正規化する(これをしないとサンプル結果が上下反転する)。
	zen::FbxMeshImportOptions options{};
	options.flipTexCoordV = true;
	int result{ 0 };

	// 互換モード: 出力が .znasset なら従来どおり全ノードを1メッシュへ統合して書く(selftest/手動用)。
	const bool combineToSingle{ argc >= 3 && std::strlen(argv[2]) > 8
		&& std::strcmp(argv[2] + std::strlen(argv[2]) - 8, ".znasset") == 0 };

	std::printf("[6/6] build render mesh + write (%s)\n", combineToSingle ? "combine" : "per-node");
	if (combineToSingle)
	{
		zen::MeshDescriptor mesh{};
		for (fbxsdk::FbxNode* node : meshNodes)
		{
			// unitScale を最後に適用(= m 化)。既存の global * geometric と同じ「右が先」の合成順。
			const fbxsdk::FbxAMatrix bake{ unitScale * EvaluateCombineBakeTransform(node) };
			zen::AppendFbxMeshToMeshDescriptor(*node->GetMesh(), mesh, options, &bake);
		}
		std::printf("    traverse+build: %.0f ms\n", stageMs());
		std::vector<zen::MeshValidationIssue> meshIssues{};
		if (!zen::PrepareMeshDescriptorForCook(mesh, &meshIssues))
		{
			PrintMeshIssues("(combined)", meshIssues);
			std::printf("[error] mesh failed cook validation\n");
			manager->Destroy();
			return 5;
		}
		const zen::RenderMeshData renderMesh{ zen::BuildRenderMesh(mesh, &meshIssues) };
		PrintMeshIssues("(combined)", meshIssues);
		std::printf("[ok] renderVertices=%zu indices=%zu subMeshes=%zu\n",
			renderMesh.vertices.size(), renderMesh.indices.size(), renderMesh.subMeshes.size());
		const char8_t* outPath{ reinterpret_cast<const char8_t*>(argv[2]) };
		if (zen::WriteMeshAssetFile(outPath, zen::Guid::Generate(), renderMesh))
		{
			std::printf("[wrote] %s\n", argv[2]);
		}
		else
		{
			std::printf("[error] failed to write %s\n", argv[2]);
			result = 3;
		}
	}
	else if (argc >= 3)
	{
		// ノード分割(既定): Unity/UE と同じく「FBX ノード = メッシュアセット」。頂点は**ノードローカル空間**
		// (geometric offset のみ焼く)。シーン内の配置(node transform)はメッシュ資産に混ぜない=再利用可能。
		// 名前はノード名(重複は _N)。
		const std::string outDir{ argv[2] };
		std::unordered_set<std::string> usedNames{};
		size_t written{ 0 };

		// Import Into Level 用のマニフェスト収集(配置 transform / スロット別マテリアル名 / マテリアル定義)。
		std::vector<ManifestNode> manifestNodes{};
		std::vector<ManifestMaterial> manifestMaterials{};
		std::unordered_set<std::string> manifestMaterialNames{};
		ManifestSkin manifestSkin{};

		// ===== スキン(骨格 1 本+クリップ群を先に確定。スキンメッシュノードが参照する)=====
		zen::FbxSceneSkeleton sceneSkeleton{};
		const bool hasSkin{ zen::BuildFbxSceneSkeleton(scene, metersPerFbxUnit, sceneSkeleton) };
		zen::Guid skeletonGuid{};
		std::vector<zen::AnimClipData> animClips{};
		size_t skinAssetsWritten{ 0 }; // skeleton+clip の出力数(メッシュ 0 のアニメ専用 FBX を成功にする)
		if (hasSkin)
		{
			skeletonGuid = zen::Guid::Generate();
			const std::string skeletonPath{ outDir + "/skeleton.znasset" };
			if (zen::WriteSkeletonAssetFile(reinterpret_cast<const char8_t*>(skeletonPath.c_str()),
				skeletonGuid, sceneSkeleton.data))
			{
				usedNames.insert("skeleton");
				manifestSkin.skeletonFile = "skeleton.znasset";
				++skinAssetsWritten;
				std::printf("[wrote] %s (joints=%zu)\n", skeletonPath.c_str(), sceneSkeleton.data.joints.size());
			}
			else
			{
				std::printf("[error] failed to write %s\n", skeletonPath.c_str());
				result = 3;
			}

			std::vector<std::string> clipNames{};
			zen::BakeFbxAnimClips(scene, sceneSkeleton, metersPerFbxUnit, animClips, clipNames);
			for (size_t clipIndex = 0; clipIndex < animClips.size(); ++clipIndex)
			{
				std::string clipName{ SanitizeName(clipNames[clipIndex].c_str(), clipIndex) + "_clip" };
				if (!usedNames.insert(clipName).second)
				{
					clipName += "_" + std::to_string(clipIndex);
					usedNames.insert(clipName);
				}
				const std::string clipPath{ outDir + "/" + clipName + ".znasset" };
				if (zen::WriteAnimClipAssetFile(reinterpret_cast<const char8_t*>(clipPath.c_str()),
					zen::Guid::Generate(), animClips[clipIndex]))
				{
					manifestSkin.clips.emplace_back(clipNames[clipIndex], clipName + ".znasset");
					++skinAssetsWritten;
					std::printf("[wrote] %s (frames=%u joints=%zu rootMotion=%s)\n", clipPath.c_str(),
						animClips[clipIndex].frameCount, animClips[clipIndex].jointPathHashes.size(),
						animClips[clipIndex].rootMotion.empty() ? "no" : "yes");
				}
				else
				{
					std::printf("[error] failed to write %s\n", clipPath.c_str());
					result = 3;
				}
			}
		}

		// 離散 LOD グルーピング(SkinnedMeshLod.md): LODGroup/命名規約を解決し、
		// [代表(LOD0), LOD1, LOD2, ...] の連続列にする。skinned は全 LOD を 1 アセットへ束ね、
		// static の LOD1+ は捨てる(Static の LOD は meshlet LOD の担当)。
		std::vector<MeshLodEntry> meshEntries{};
		CollectMeshLodEntries(scene->GetRootNode(), meshEntries);
		meshEntries = GroupMeshLodEntries(std::move(meshEntries));

		// 直前に書けた代表(LOD0)の状態(後続 LOD エントリの連結先判定)。
		bool lastRepresentativeWritten{ false };
		bool lastRepresentativeSkinned{ false };

		for (size_t nodeIndex = 0; nodeIndex < meshEntries.size(); ++nodeIndex)
		{
			const MeshLodEntry& lodEntry{ meshEntries[nodeIndex] };
			fbxsdk::FbxNode* node{ lodEntry.node };

			// LOD1+ は skinned 代表への連結のみ。代表が static/未出力なら重い build 前に捨てる。
			if (lodEntry.lodIndex > 0 && (!lastRepresentativeWritten || !lastRepresentativeSkinned))
			{
				std::printf("[lod] skip LOD%d '%s' (representative is %s)\n", lodEntry.lodIndex,
					node->GetName(), lastRepresentativeWritten ? "static" : "missing");
				continue;
			}

			zen::MeshDescriptor mesh{};
			// unitScale を最後に適用(頂点を m 化)。法線は inverse-transpose、接線は線形部で変換
			// (FbxImport.cpp の TransformNormal/TransformDirection)= 非一様スケールでも正しい。
			const fbxsdk::FbxAMatrix bake{ unitScale * EvaluateGeometricOffset(node) };

			// 診断: 配置(node transform)を持つノードは、ローカル空間資産を原点に置いても元の位置に出ない
			// (=Import Into Level が要る)。負スケールは巻き順反転で背面カリングに消える可能性。
			if (lodEntry.lodIndex == 0)
			{
				const fbxsdk::FbxAMatrix global{ node->EvaluateGlobalTransform() };
				const fbxsdk::FbxVector4 t4{ global.GetT() };
				const fbxsdk::FbxVector4 s4{ global.GetS() };
				const fbxsdk::FbxVector4 r4{ global.GetR() };
				const bool hasT{ t4.Length() > 1e-4 };
				const bool hasR{ r4.Length() > 1e-4 };
				const bool hasS{ (s4 - fbxsdk::FbxVector4(1, 1, 1)).Length() > 1e-4 };
				const bool negDet{ (s4[0] * s4[1] * s4[2]) < 0.0 };
				const fbxsdk::FbxVector4 geoT{ EvaluateGeometricOffset(node).GetT() };
				const bool hasGeo{ geoT.Length() > 1e-4 };
				if (hasT || hasR || hasS || negDet || hasGeo)
				{
					std::printf("[xform] %s T=(%.2f,%.2f,%.2f) R=(%.1f,%.1f,%.1f) S=(%.2f,%.2f,%.2f)%s%s\n",
						node->GetName(), t4[0], t4[1], t4[2], r4[0], r4[1], r4[2], s4[0], s4[1], s4[2],
						negDet ? " NEG-DET" : "", hasGeo ? " GEO" : "");
				}
			}
			if (zen::AppendFbxMeshToMeshDescriptor(*node->GetMesh(), mesh, options, &bake)
				!= zen::FbxMeshImportResult::Succeeded)
			{
				std::printf("[warn] skip node '%s' (empty/invalid mesh)\n", node->GetName());
				continue;
			}

			// cook 入口: 検証+不足法線の生成。失敗(壊れた topology/非有限値)は静かに通さずスキップ。
			std::vector<zen::MeshValidationIssue> meshIssues{};
			if (!zen::PrepareMeshDescriptorForCook(mesh, &meshIssues))
			{
				PrintMeshIssues(node->GetName(), meshIssues);
				std::printf("[warn] skip node '%s' (failed cook validation)\n", node->GetName());
				result = 3;
				continue;
			}

			// スキンノードはウェイト込み溶接+SkinBinding を焼く(メッシュレットは cook 段で生成=静的と同じ)。
			zen::FbxNodeSkinData nodeSkin{};
			const bool nodeSkinned{ hasSkin && zen::ExtractFbxNodeSkin(node, sceneSkeleton, metersPerFbxUnit, nodeSkin) };
			zen::SkinnedRenderMeshData skinnedMesh{};
			zen::RenderMeshData staticMesh{};
			if (nodeSkinned)
			{
				skinnedMesh = zen::BuildSkinnedRenderMesh(mesh,
					zen::Span<const zen::SkinWeight>{ nodeSkin.pointWeights.data(), nodeSkin.pointWeights.size() },
					&meshIssues);
				skinnedMesh.skeletonGuid = skeletonGuid;
				skinnedMesh.skinJointPathHashes = std::move(nodeSkin.skinJointPathHashes);
				skinnedMesh.inverseBind = std::move(nodeSkin.inverseBind);
				skinnedMesh.jointBounds = std::move(nodeSkin.jointBounds);
				// 量子化 AABB = バインド+全クリップ sweep+マージン(ランタイムのスキン済みバッファ格子)。
				zen::FbxNodeSkinData sweepInput{};
				sweepInput.skinJointToSkeleton = nodeSkin.skinJointToSkeleton;
				sweepInput.jointBounds = skinnedMesh.jointBounds;
				zen::SweepSkinnedQuantBounds(sceneSkeleton, animClips, sweepInput, /*margin*/ 0.25f,
					skinnedMesh.quantBoundsMin, skinnedMesh.quantBoundsMax);
			}
			else
			{
				staticMesh = zen::BuildRenderMesh(mesh, &meshIssues);
			}
			PrintMeshIssues(node->GetName(), meshIssues);
			const zen::RenderMeshData& geometry{ nodeSkinned ? skinnedMesh.base : staticMesh };
			if (geometry.vertices.empty() || geometry.indices.empty())
			{
				std::printf("[warn] skip node '%s' (no renderable geometry)\n", node->GetName());
				continue;
			}

			// 追加 LOD(LOD1..): 代表(直前に push した manifest ノード)へ geometry artifact を連結する。
			// 名前は要らない(アセットは代表の 1 つ。C# composer が LOD bulk として束ねる)。
			if (lodEntry.lodIndex > 0)
			{
				if (!nodeSkinned)
				{
					std::printf("[lod] skip LOD%d '%s' (not skinned; representative is skinned)\n",
						lodEntry.lodIndex, node->GetName());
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
					std::printf("[wrote] %s (LOD%d of '%s', vertices=%zu)\n", outPath.c_str(),
						lodEntry.lodIndex, manifestNodes.back().name.c_str(), geometry.vertices.size());
				}
				else
				{
					std::printf("[error] failed to write %s\n", outPath.c_str());
					result = 3;
				}
				continue;
			}

			std::string name{ SanitizeName(
				!lodEntry.displayName.empty() ? lodEntry.displayName.c_str() : node->GetName(), nodeIndex) };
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
				std::printf("[wrote] %s (vertices=%zu subMeshes=%zu%s)\n",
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
					const fbxsdk::FbxAMatrix global{ node->EvaluateGlobalTransform() };
					const fbxsdk::FbxVector4 t{ global.GetT() * metersPerFbxUnit };
					const fbxsdk::FbxQuaternion q{ global.GetQ() };
					const fbxsdk::FbxVector4 s{ global.GetS() };
					manifestNode.t[0] = t[0]; manifestNode.t[1] = t[1]; manifestNode.t[2] = t[2];
					manifestNode.q[0] = q[0]; manifestNode.q[1] = q[1]; manifestNode.q[2] = q[2]; manifestNode.q[3] = q[3];
					manifestNode.s[0] = s[0]; manifestNode.s[1] = s[1]; manifestNode.s[2] = s[2];
				}

				// materialSlot 順のマテリアル名 = MeshDescriptor の polygon group(取り込み時にスロット順で追加済み)。
				for (const zen::MeshPolygonGroup& group : mesh.GetPolygonGroups())
				{
					manifestNode.materials.emplace_back(
						reinterpret_cast<const char*>(group.name.GetData()), group.name.Len());
				}
				manifestNodes.push_back(std::move(manifestNode));

				// マテリアル定義(名前で一意化。ノード間で共有されるものは1回だけ)。
				for (int materialIndex = 0; materialIndex < node->GetMaterialCount(); ++materialIndex)
				{
					const fbxsdk::FbxSurfaceMaterial* material{ node->GetMaterial(materialIndex) };
					if (material == nullptr)
					{
						continue;
					}
					const std::string materialName{ material->GetName() != nullptr ? material->GetName() : "" };
					if (manifestMaterialNames.insert(materialName).second)
					{
						manifestMaterials.push_back(ExtractMaterial(*material));
					}
				}
			}
			else
			{
				std::printf("[error] failed to write %s\n", outPath.c_str());
				result = 3;
			}
			// 後続の LOD エントリ(LOD1..)の連結先判定(skinned 代表だけが LOD を受け取る)。
			lastRepresentativeWritten = wroteAsset;
			lastRepresentativeSkinned = wroteAsset && nodeSkinned;
		}
		std::printf("[ok] wrote %zu/%zu mesh assets in %.0f ms\n", written, meshEntries.size(), stageMs());

		// FBX ライトを収集する(Import Into Level が PointLight/DirectionalLightComponent を生成)。
		std::vector<ManifestLight> manifestLights{};
		{
			std::vector<fbxsdk::FbxNode*> lightNodes{};
			CollectLightNodes(scene->GetRootNode(), lightNodes);
			manifestLights.reserve(lightNodes.size());
			for (fbxsdk::FbxNode* lightNode : lightNodes)
			{
				manifestLights.push_back(ExtractLight(lightNode, metersPerFbxUnit));
			}
			std::printf("    light nodes: %zu\n", lightNodes.size());
		}

		// シーンマニフェスト(scene.json)。エディタの Import Into Level がエンティティ生成・
		// マテリアル復元に使う。頂点・translation は m へ変換済み(unitScaleFactor は変換に使った
		// 元 FBX の係数の記録。エディタ側で再適用しないこと)。
		// アニメ専用 FBX(メッシュ 0・skeleton/clip のみ)でも manifest は書く —
		// エディタの ImportGroupIndex(clip→既定 Skeleton)記録は scene.json の skeleton/clips が出どころ。
		if (written > 0 || skinAssetsWritten > 0)
		{
			const double unitScaleFactor{ scene->GetGlobalSettings().GetSystemUnit().GetScaleFactor() };
			const std::string manifestPath{ outDir + "/scene.json" };
			if (WriteSceneManifest(manifestPath, argv[1], unitScaleFactor, metersPerFbxUnit, manifestNodes, manifestMaterials, manifestLights, manifestSkin))
			{
				std::printf("[wrote] %s (nodes=%zu materials=%zu lights=%zu)\n",
					manifestPath.c_str(), manifestNodes.size(), manifestMaterials.size(), manifestLights.size());
			}
			else
			{
				std::printf("[warn] failed to write %s (Import Into Level 情報なしで続行)\n", manifestPath.c_str());
			}
		}
		if (written == 0 && skinAssetsWritten == 0 && result == 0)
		{
			result = 3; // 1つも書けなかったら失敗扱い(空 FBX 等)
		}
	}

	manager->Destroy();
	return result;
}
