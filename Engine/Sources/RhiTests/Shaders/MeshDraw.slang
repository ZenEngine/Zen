// @thirdparty Begin - agfx
// 直接 DispatchMesh(mesh のみ / task + mesh)の場面は agfx の src/agfx/agfx_tests/tests/mesh_common.cpp と
// test_draw_mesh_shader.cpp / test_draw_task_mesh_shader.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。テストの記述と golden から組み直した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
import TwoTriangles;

cbuffer MeshDrawPush : register(b0)
{
	float4 tint;     // (1,1,1,1)
	uint groupCount; // task が起動する mesh グループ数(2)
	uint pad0;
	uint pad1;
	uint pad2;
};

struct MeshDrawVertex
{
	float4 position : SV_Position;
	float4 color : COLOR0; // 補間する
};

// 頂点値だけを返す(OutputVertices を引数で渡すと DXC 検証で落ちるため、書き込みはエントリ内で行う)。
MeshDrawVertex MakeMeshDrawVertex(uint group, uint colorSet, bool reverseColors, uint thread)
{
	MeshDrawVertex v;
	v.position = float4(kTwoTriangles[group][thread], 0.0, 1.0);
	v.color = float4(kTwoTrianglePalette[colorSet][reverseColors ? 2 - thread : thread], 1.0) * tint;
	return v;
}

// 直接 DispatchMesh(2, 1, 1): 位置も色も SV_GroupID から。
[shader("mesh")]
[numthreads(3, 1, 1)]
[outputtopology("triangle")]
void MsMeshDrawTwoTriangles(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID,
	OutputVertices<MeshDrawVertex, 3> verts, OutputIndices<uint3, 1> tris)
{
	SetMeshOutputCounts(3, 1);
	verts[gtid.x] = MakeMeshDrawVertex(groupId.x, groupId.x, false, gtid.x);
	if (gtid.x == 0)
	{
		tris[0] = uint3(0, 1, 2);
	}
}

struct MeshDrawPayload
{
	uint colorSet[2]; // mesh 群 g が使う色セット(逆順: groupCount - 1 - g)
};

// task 1 グループ → DispatchMesh(groupCount, 1, 1)。色セットを payload で逆順に渡す。
[shader("amplification")]
[numthreads(1, 1, 1)]
void AsMeshDrawTwoTriangles()
{
	MeshDrawPayload p;
	for (uint g = 0; g < 2; ++g)
	{
		p.colorSet[g] = groupCount - 1 - g;
	}
	DispatchMesh(groupCount, 1, 1, p);
}

// 位置は SV_GroupID、色は payload(+ 頂点内の色順も逆)。payload が届かないと mesh のみ版と同じ画像になる。
[shader("mesh")]
[numthreads(3, 1, 1)]
[outputtopology("triangle")]
void MsMeshDrawTwoTrianglesPayload(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID, in payload MeshDrawPayload p,
	OutputVertices<MeshDrawVertex, 3> verts, OutputIndices<uint3, 1> tris)
{
	SetMeshOutputCounts(3, 1);
	verts[gtid.x] = MakeMeshDrawVertex(groupId.x, p.colorSet[groupId.x], true, gtid.x);
	if (gtid.x == 0)
	{
		tris[0] = uint3(0, 1, 2);
	}
}

[shader("pixel")]
float4 PsMeshDrawTriangle(MeshDrawVertex i) : SV_Target0
{
	return i.color;
}
// @thirdparty End - agfx
