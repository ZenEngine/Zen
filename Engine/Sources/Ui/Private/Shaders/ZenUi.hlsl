// ゲームUI(ZnUiCore の UiDrawList)描画シェーダ (SM6.6 bindless / vertex pulling)
//
// エンジンのグローバルルートシグネチャ前提:
//   b0 = ルート定数(PushConstants)、s2 = 静的サンプラーLinearClamp
//   SRVはResourceDescriptorHeapで直接インデックスする。
//
// 頂点は UiVertex(float2 pos, float2 uv, u32 col, u32 shapeIndex = 24バイト)。
//
// 2つの塗り経路がある:
//  - 通常(shapeIndex == 0xFFFFFFFF): 頂点カラー × テクスチャ(テキスト・画像・矩形・グラデーション)
//  - SDF 形状(shapeIndex 有効): 角丸ボックスの距離場を評価し、AA・枠線・ドロップシャドウ・グローを
//    ピクセルシェーダで出す。uv には形状ローカル座標(中心原点・変換前の論理px)が入る。
//    CPU テッセレーション無し=常に 1 クアッド・解像度非依存で滑らか(スケール/回転しても崩れない)。
//    合成はレジスタ内(シャドウ→塗り→枠線→グロー)で行い、premultiplied で計算してから
//    ストレートアルファへ戻す(パイプラインのブレンドは SrcAlpha/InvSrcAlpha のまま)。
//
// コンパイル: CompileShaders.bat を実行(dxcでDXILヘッダを生成する)。

cbuffer PushConstants : register(b0)
{
	float2 scale;
	float2 translate;
	uint vertexBufferIndex;  // トランジェントチャンクのByteAddressBufferインデックス
	uint vertexOffsetBytes;  // チャンク内の頂点先頭オフセット
	uint textureIndex;       // bindless SRVインデックス(0xFFFFFFFF=なし)
	uint shapeBufferIndex;   // SDF 形状パラメータの ByteAddressBuffer(0xFFFFFFFF=なし)
	uint shapeOffsetBytes;   // チャンク内の形状先頭オフセット
	uint3 padding;
};

SamplerState linearClampSampler : register(s2);

static const uint kShapeNone = 0xFFFFFFFFu;
static const uint kShapeStride = 64u;

struct VsOutput
{
	float4 position : SV_Position;
	float4 color : COLOR0;
	float2 uv : TEXCOORD0;			// テクスチャUV、または形状ローカル座標
	nointerpolation uint shapeIndex : TEXCOORD1;
};

// UiShapeParams(64B・C++ 側と同一レイアウト)。
struct ShapeParams
{
	float2 halfSize;
	float4 cornerRadii;		// TL, TR, BR, BL
	float borderThickness;
	uint borderColor;
	float shadowSize;
	float2 shadowOffset;
	uint shadowColor;
	float glowSize;
	uint glowColor;
};

float4 UnpackColor(uint packed)
{
	return float4(
		(packed >> 0) & 0xFF,
		(packed >> 8) & 0xFF,
		(packed >> 16) & 0xFF,
		(packed >> 24) & 0xFF) / 255.0;
}

ShapeParams LoadShape(uint index)
{
	ByteAddressBuffer shapes = ResourceDescriptorHeap[shapeBufferIndex];
	const uint offset = shapeOffsetBytes + index * kShapeStride;

	ShapeParams shape;
	shape.halfSize = asfloat(shapes.Load2(offset));
	shape.cornerRadii = asfloat(shapes.Load4(offset + 8));
	shape.borderThickness = asfloat(shapes.Load(offset + 24));
	shape.borderColor = shapes.Load(offset + 28);
	shape.shadowSize = asfloat(shapes.Load(offset + 32));
	shape.shadowOffset = asfloat(shapes.Load2(offset + 36));
	shape.shadowColor = shapes.Load(offset + 44);
	shape.glowSize = asfloat(shapes.Load(offset + 48));
	shape.glowColor = shapes.Load(offset + 52);
	return shape;
}

// 角丸ボックスの符号付き距離(内側が負)。象限ごとに半径を選ぶ。
float SdRoundedBox(float2 localPosition, float2 halfSize, float4 cornerRadii)
{
	// cornerRadii: TL, TR, BR, BL → 現在の象限に対応する半径を選ぶ。
	const float radiusTop = localPosition.x < 0.0 ? cornerRadii.x : cornerRadii.y;
	const float radiusBottom = localPosition.x < 0.0 ? cornerRadii.w : cornerRadii.z;
	const float radius = localPosition.y < 0.0 ? radiusTop : radiusBottom;

	const float2 corner = abs(localPosition) - halfSize + radius;
	return length(max(corner, 0.0)) + min(max(corner.x, corner.y), 0.0) - radius;
}

// 距離 → 被覆率(ピクセル微分で AA 幅を決めるので、拡大・回転・DPI に自動追従する)。
float Coverage(float distance)
{
	const float width = max(fwidth(distance), 1e-5);
	return saturate(0.5 - distance / width);
}

// premultiplied での上載せ合成。
float4 Over(float4 destination, float4 source)
{
	return source + destination * (1.0 - source.a);
}

float4 Premultiply(float4 color, float alpha)
{
	return float4(color.rgb * color.a * alpha, color.a * alpha);
}

VsOutput VsMain(uint vertexId : SV_VertexID)
{
	ByteAddressBuffer vertices = ResourceDescriptorHeap[vertexBufferIndex];
	const uint byteOffset = vertexOffsetBytes + vertexId * 24;
	const float2 pos = asfloat(vertices.Load2(byteOffset));
	const float2 uv = asfloat(vertices.Load2(byteOffset + 8));
	const uint col = vertices.Load(byteOffset + 16);
	const uint shapeIndex = vertices.Load(byteOffset + 20);

	VsOutput output;
	output.position = float4(pos * scale + translate, 0.0, 1.0);
	output.color = UnpackColor(col);
	output.uv = uv;
	output.shapeIndex = shapeIndex;
	return output;
}

float4 PsMain(VsOutput input) : SV_Target0
{
	if (input.shapeIndex == kShapeNone || shapeBufferIndex == kShapeNone)
	{
		// 通常経路: 頂点カラー × テクスチャ。
		float4 texel = float4(1.0, 1.0, 1.0, 1.0);
		if (textureIndex != kShapeNone)
		{
			Texture2D<float4> texture = ResourceDescriptorHeap[textureIndex];
			texel = texture.Sample(linearClampSampler, input.uv);
		}
		return input.color * texel;
	}

	// SDF 経路: 距離場から AA・枠線・シャドウ・グローを出し、レジスタ上で合成する。
	const ShapeParams shape = LoadShape(input.shapeIndex);
	const float2 local = input.uv;
	const float distance = SdRoundedBox(local, shape.halfSize, shape.cornerRadii);

	float4 result = float4(0.0, 0.0, 0.0, 0.0);	// premultiplied

	// 1) ドロップシャドウ(形状の外へ、オフセットしてぼかす)。
	if (shape.shadowSize > 0.0)
	{
		const float shadowDistance = SdRoundedBox(local - shape.shadowOffset, shape.halfSize, shape.cornerRadii);
		const float shadowAlpha = 1.0 - smoothstep(0.0, shape.shadowSize, shadowDistance);
		result = Over(result, Premultiply(UnpackColor(shape.shadowColor), shadowAlpha));
	}

	// 2) 外周グロー(形状の外へ滲む光)。
	if (shape.glowSize > 0.0)
	{
		const float glowAlpha = 1.0 - smoothstep(0.0, shape.glowSize, distance);
		result = Over(result, Premultiply(UnpackColor(shape.glowColor), glowAlpha));
	}

	// 3) 塗り(枠線があるぶん内側へ寄せる)。
	const float fillDistance = distance + shape.borderThickness;
	result = Over(result, Premultiply(input.color, Coverage(fillDistance)));

	// 4) 枠線(内側 thickness のリング)。
	if (shape.borderThickness > 0.0)
	{
		const float outer = Coverage(distance);
		const float inner = Coverage(fillDistance);
		result = Over(result, Premultiply(UnpackColor(shape.borderColor), saturate(outer - inner)));
	}

	// premultiplied → ストレートアルファ(パイプラインの SrcAlpha ブレンドに合わせる)。
	if (result.a <= 0.0001)
	{
		discard;
	}
	return float4(result.rgb / result.a, result.a);
}
