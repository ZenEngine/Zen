#pragma once

// メッシュレットの監査テストが共有する「元の資産を読む」部品(定義は MeshletHoppeSimplifyAuditTest.cpp)。
#include <ZnMeshCook/RenderMesh.h>

#include <filesystem>
#include <map>
#include <string>

namespace zen::test::hoppe_audit
{
	/** 元の資産(Samples/Sandbox/Assets の StaticMesh)を GUID(16 進 32 文字・ファイルの並び)で引く表。 */
	[[nodiscard]] std::map<std::string, std::filesystem::path> SourceAssets(const std::filesystem::path& cookedDir);

	/** cook ホストと同じ入力: 取り込み済みジオメトリ + MikkTSpace の接線の作り直し(既定 useImportedTangents = 0)。 */
	[[nodiscard]] bool LoadCookInput(const std::filesystem::path& source, RenderMeshData& mesh);
}
