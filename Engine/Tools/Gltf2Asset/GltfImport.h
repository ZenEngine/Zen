#pragma once
#include <ZnMesh/MeshDescriptor.h>
#include <cstdint>
#include <string>
#include <vector>

struct tg3_model;
struct tg3_mesh;

namespace zen
{
	enum class GltfMeshImportResult
	{
		Succeeded,
		Empty, // 三角形 primitive が 1 つも無い(points/lines のみ等)
	};

	/**
	* 1つの glTF mesh(全 primitive)を MeshDescriptor へ追記する。
	* - polygon group は **マテリアル単位に統合**する(FBX 経路と同じ「slot=マテリアル単位」。
	*   同一マテリアルの primitive が複数あっても slot は増えない)。group 名 = materialNames[index]。
	*   material 無し primitive は無名 group(FBX の無名マテリアルと同じ扱い)。
	* - UV は **V フリップしない**(glTF は top-left origin = エンジン規約そのまま。FBX だけが反転)。
	* - 座標系も生パススルー(FBX 経路と同じ。glTF は右手 Y-up・CCW)。`unitScale` だけ位置へ乗じる
	*   (glTF は仕様上 m 単位なので通常 1.0)。
	* - NORMAL 欠落 primitive があればジオメトリから計算する(mesh 内に供給法線が混在する場合は
	*   計算が全面上書きになるため警告)。TANGENT は読まない(MikkTSpace が BuildRenderMesh で
	*   常に再生成する=FBX 経路と同じベイカ規約)。
	* - sparse accessor / 非三角形 mode は未対応(警告してスキップ)。
	* - material を省略した primitive は defaultMaterialIndex(materialNames の添字。glTF 仕様の既定マテリアルを呼び手が
	*   足したもの)の group に入れる。-1 なら無名 group。
	*/
	GltfMeshImportResult AppendGltfMeshToMeshDescriptor(
		const tg3_model& model, const tg3_mesh& mesh,
		const std::vector<std::string>& materialNames, float unitScale, MeshDescriptor& outMesh,
		int32_t defaultMaterialIndex = -1);

	/**
	* 取り込みで落としたもの(頂点カラー・UV1・非三角形・sparse 等)を人が読む文で記録する(同じ文は 1 回)。
	* scene.json の `unsupported` に載り、エディタの取り込み操作が diagnostics に出す(Docs/Design/GltfFeatureTests.md §5)。
	* ツールは 1 プロセス 1 ファイルなので、プロセス内の記録で足りる。
	*/
	void RecordGltfGeometryUnsupported(std::string message);

	/** 記録を取り出して空にする。 */
	[[nodiscard]] std::vector<std::string> TakeGltfGeometryUnsupported();
}
