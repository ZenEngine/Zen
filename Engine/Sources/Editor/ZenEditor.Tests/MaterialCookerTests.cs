using System;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Material;
using ZenEditor.Material.Cook;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// MaterialCooker v2(.material → 生成 PS DXIL + パラメータブロック + メタデータ product blob)の検証。
    /// cook は本物の Zen-ShaderCompiler を起動して MeshMaterial テンプレート合成をコンパイルするため、
    /// このテストは「生成 Slang がテンプレートと整合してコンパイルできる」ことまで保証する
    /// (要: リポジトリ内の Engine/Binaries/tools/Zen-ShaderCompiler.exe と Engine/Shaders/Private)。
    /// </summary>
    public sealed class MaterialCookerTests : IDisposable
    {
        private readonly string _mat = Path.Combine(Path.GetTempPath(), "ZenMatCook_" + Guid.NewGuid().ToString("N") + ".znasset");
        private readonly string _cooked = Path.Combine(Path.GetTempPath(), "ZenMatCook_" + Guid.NewGuid().ToString("N") + ".cooked");

        [Fact]
        public void Cook_ConstantGraph_EmitsShaderAndParamBlock()
        {
            // グラフ: Vector3(0.2,0.4,0.6)→BaseColor, Constant(0.3)→Roughness(いずれもソースへ焼かれる定数)。
            var graph = new MaterialGraph();
            var color = new Vector3Node { X = 0.2f, Y = 0.4f, Z = 0.6f };
            var rough = new ConstantNode { Value = 0.3f };
            graph.Add(color);
            graph.Add(rough);
            graph.Connect(color.Outputs[0], graph.Output.BaseColor);
            graph.Connect(rough.Outputs[0], graph.Output.Roughness);

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.False(string.IsNullOrEmpty(cooked.SourceHash));
            Assert.Equal(3, header.BulkChunks.Count); // param / GBuffer PS / VisBuffer リゾルブ PS(Opaque はシャドウ PS 無し)
            Assert.Equal(0xFFFFFFFFu, cooked.ShadowShaderChunk); // 0xFFFFFFFF = シャドウ PS 不在(Opaque 不変)
            Assert.Equal(0xFFFFFFFFu, cooked.ShadowDistanceShaderChunk);

            // パラメータ/テクスチャ無し → ブロックは生成側の `uint _unused` に対応する 4B。
            byte[] paramBlock = ReadBulk(header, (int)cooked.ParamBlockChunk);
            Assert.Equal(4, paramBlock.Length);

            // 生成 PS(G-Buffer 直描き / VisBuffer リゾルブ)はいずれも DXIL コンテナ('DXBC')。
            foreach (int chunk in new[] { (int)cooked.PixelShaderChunk, (int)cooked.ResolveShaderChunk })
            {
                byte[] dxil = ReadBulk(header, chunk);
                Assert.True(dxil.Length > 64);
                Assert.Equal((byte)'D', dxil[0]);
                Assert.Equal((byte)'X', dxil[1]);
                Assert.Equal((byte)'B', dxil[2]);
                Assert.Equal((byte)'C', dxil[3]);
            }
        }

        [Fact]
        public void Cook_TextureSample_RecordsTextureRefAtBlockOffset()
        {
            // グラフ: TextureSample → BaseColor。テクスチャはブロック内 uint(bindless SRV 欄)になる。
            var texId = new AssetId(0x1122334455667788UL, 0x99AABBCCDDEEFF00UL);
            var graph = new MaterialGraph();
            var sample = new TextureSampleNode
            {
                Texture = (AssetId<Texture2DAsset>)texId,
                SamplerOverride = TextureSamplerOverride.Clamp,
            };
            graph.Add(sample);
            graph.Connect(sample.Outputs[1], graph.Output.BaseColor); // [1] = RGB(Float3)

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.Single(cooked.Textures);
            Assert.Equal(0u, cooked.Textures[0].Offset); // パラメータ無し → 先頭
            Assert.Equal(texId.Low, cooked.Textures[0].GuidLow);
            Assert.Equal(texId.High, cooked.Textures[0].GuidHigh);
            // per-sample override(2=Clamp)が product のテクスチャ表へ載る(実効解決はランタイム bind 時)。
            Assert.Equal((byte)TextureSamplerOverride.Clamp, cooked.Textures[0].AddressOverride);

            // ブロックのテクスチャ欄は invalid(0xFFFFFFFF)で焼かれる(解決はランタイム PostLoad)。
            byte[] paramBlock = ReadBulk(header, (int)cooked.ParamBlockChunk);
            Assert.Equal(4, paramBlock.Length);
            Assert.Equal(0xFFFFFFFFu, BitConverter.ToUInt32(paramBlock, 0));
        }

        [Fact]
        public void Cook_ParameterValueEdit_KeepsSourceHashStable()
        {
            // パラメータノードは値をソースへ焼かない(リフト済み)。値だけの編集は SourceHash 不変 =
            // PSO を共有し再コンパイルしない(AAA のマテリアル/インスタンス分離の前提)。
            ParsedMaterial a = CookGraph(BuildParameterGraph(0.25f), out AssetFileHeader headerA);
            byte[] blockA = ReadBulk(headerA, (int)a.ParamBlockChunk);

            ParsedMaterial b = CookGraph(BuildParameterGraph(0.75f), out AssetFileHeader headerB);
            byte[] blockB = ReadBulk(headerB, (int)b.ParamBlockChunk);

            Assert.Equal(a.SourceHash, b.SourceHash);                       // シェーダは同一
            Assert.Equal(0.25f, BitConverter.ToSingle(blockA, 0), 5);       // 値はブロック側で異なる
            Assert.Equal(0.75f, BitConverter.ToSingle(blockB, 0), 5);
        }

        [Fact]
        public void Cook_MaskedGraph_EmitsDiscardAndClipParameter()
        {
            // Masked: 生成 PS に discard が入り、クリップ値は well-known Guid のスカラパラメータとして
            // ブロックに載る(ソースへ焼かない=インスタンス override が既存機構で効く)。
            // 本テストは実コンパイルまで通す = 「discard 入り evalSurface が G-Buffer/VisBuffer 両テンプレートで
            // コンパイルできる」ことの保証。
            var graph = new MaterialGraph();
            var mask = new ScalarParameterNode { ParameterName = "Mask", Value = 0.8f };
            graph.Add(mask);
            graph.Connect(mask.Outputs[0], graph.Output.OpacityMask);
            graph.Output.BlendMode = MaterialBlendMode.Masked;
            graph.Output.OpacityMaskClipValue = 0.4f;

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.Equal(1, cooked.BlendMode);
            Assert.Equal(0.4f, cooked.OpacityMaskClipValue, 5);

            // ブロック: p0=Mask(0.8) / p1=OpacityMaskClipValue(0.4)。
            byte[] paramBlock = ReadBulk(header, (int)cooked.ParamBlockChunk);
            Assert.Equal(8, paramBlock.Length);
            Assert.Equal(0.8f, BitConverter.ToSingle(paramBlock, 0), 5);
            Assert.Equal(0.4f, BitConverter.ToSingle(paramBlock, 4), 5);

            // Masked はシャドウ depth 用 PS(4 本目)+ポイントライト距離マップ用 PS(5 本目)+
            // VisBuffer マスクラスタ用 PS(6 本目)が bulk として焼かれる(いずれも実コンパイル済み DXIL)。
            Assert.Equal(6, header.BulkChunks.Count);
            Assert.Equal(3u, cooked.ShadowShaderChunk);
            Assert.Equal(4u, cooked.ShadowDistanceShaderChunk);
            Assert.Equal(5u, cooked.VisBufferMaskShaderChunk);
            foreach (uint chunk in new[] {
                cooked.ShadowShaderChunk, cooked.ShadowDistanceShaderChunk, cooked.VisBufferMaskShaderChunk })
            {
                byte[] dxil = ReadBulk(header, (int)chunk);
                Assert.True(dxil.Length > 64);
                Assert.Equal((byte)'D', dxil[0]);
                Assert.Equal((byte)'X', dxil[1]);
                Assert.Equal((byte)'B', dxil[2]);
                Assert.Equal((byte)'C', dxil[3]);
            }
        }

        [Fact]
        public void OutputNode_OpacityMaskPin_UsableOnlyWhenMasked()
        {
            // Opacity Mask ピンは Masked のときだけ消費される(エディタのグレーアウト判定)。
            var output = new MaterialOutputNode();
            Assert.False(output.IsInputUsable(output.OpacityMask)); // 既定 Opaque
            Assert.True(output.IsInputUsable(output.BaseColor));

            output.BlendMode = MaterialBlendMode.Masked;
            Assert.True(output.IsInputUsable(output.OpacityMask));
            Assert.True(output.IsInputUsable(output.BaseColor));
        }

        [Fact]
        public void MaskedGraph_GeneratedSource_HasDiscardAndAlphaTestFlag()
        {
            var graph = new MaterialGraph();
            graph.Output.BlendMode = MaterialBlendMode.Masked;
            var compiled = new ZenEditor.Material.Compiler.SlangMaterialCompiler().Compile(graph);

            Assert.False(compiled.HasErrors);
            Assert.Equal(MaterialBlendMode.Masked, compiled.BlendMode);
            // discard は生成コードに焼かない(テンプレート側が usesAlphaTest でゲートして行う)。
            // 代わりに alphaTestPasses(値を返す = MS/CS でも使える)を生成する。
            Assert.DoesNotContain("discard", compiled.Source);
            Assert.Contains("alphaTestPasses", compiled.Source);
            Assert.Contains("usesAlphaTest = true", compiled.Source);
            Assert.Contains(compiled.Parameters,
                p => p.Id == MaterialParameterIds.OpacityMaskClipValueId
                    && p.Name == MaterialParameterIds.OpacityMaskClipValueName);
        }

        [Fact]
        public void OpaqueGraph_GeneratedSource_IsUnchangedByMaskFeature()
        {
            // Opaque の生成ソースにマスク関連が一切現れない = 既存マテリアルの SourceHash/PSO を動かさない。
            var compiled = new ZenEditor.Material.Compiler.SlangMaterialCompiler().Compile(new MaterialGraph());

            Assert.False(compiled.HasErrors);
            Assert.DoesNotContain("discard", compiled.Source);
            Assert.Contains("usesAlphaTest = false", compiled.Source);
            Assert.DoesNotContain(compiled.Parameters, p => p.Id == MaterialParameterIds.OpacityMaskClipValueId);
        }

        private static MaterialGraph BuildParameterGraph(float metallic)
        {
            var graph = new MaterialGraph();
            var parameter = new ScalarParameterNode { ParameterName = "Metallic", Value = metallic };
            graph.Add(parameter);
            graph.Connect(parameter.Outputs[0], graph.Output.Metallic);
            return graph;
        }

        // product blob を直読みしたテスト用 DTO(ランタイムの ResMaterial が読む面と同じフィールド)。
        private sealed class ParsedMaterial
        {
            public string SourceHash = string.Empty;
            public uint ParamBlockChunk;
            public uint PixelShaderChunk;
            public uint ResolveShaderChunk;
            public uint ShadowShaderChunk;
            public uint ShadowDistanceShaderChunk;
            public uint VisBufferMaskShaderChunk;
            public byte BlendMode;
            public float OpacityMaskClipValue;
            public readonly System.Collections.Generic.List<ParsedTexture> Textures = new();
        }

        private sealed class ParsedTexture
        {
            public uint Offset;
            public ulong GuidLow;
            public ulong GuidHigh;
            public byte AddressOverride;
        }

        private ParsedMaterial CookGraph(MaterialGraph graph, out AssetFileHeader header)
        {
            var asset = new MaterialAsset { Graph = MaterialGraphDocument.FromGraph(graph) };

            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            File.WriteAllBytes(_mat, new AssetSerializer(types).Write(asset, AssetId.New(), editorMetadata: null));

            var cooker = new MaterialCooker(types);
            AssetCookResult result = cooker.Cook(new AssetCookContext { AssetFilePath = _mat, OutputPath = _cooked });
            Assert.True(result.Success, string.Join("; ", result.Errors));

            Assert.True(AssetFile.TryReadHeader(_cooked, out header));
            byte[] payload = AssetFile.ReadPayload(_cooked, header);
            return ParseProductBlob(payload);
        }

        /// <summary>
        /// payload は product blob('ZPRB'。AssetSystemV2 §5)。テストは C++ MaterialProduct のレイアウト
        /// (root 56B: sourceHash@0 / chunks@8,12,16 / textures span@20 / parameters span@28 /
        /// blendMode@36 / opacityMaskClipValue@40 / shadowShaderChunk@44 / shadowDistanceShaderChunk@48 /
        /// visBufferMaskShaderChunk@52、
        /// テクスチャ要素 56B: offset@0 / texture guid@8 / parameterId@24 / name@40 / addressOverride@48)を
        /// 直読みで検証する — レイアウトの契約自体は MaterialProductGoldenTests(golden fixture)が守る。
        /// </summary>
        private static ParsedMaterial ParseProductBlob(byte[] payload)
        {
            Assert.True(payload.Length > 16 + 36);
            Assert.Equal(0x42525A50u, BitConverter.ToUInt32(payload, 0)); // 'ZPRB'
            Assert.Equal(ZenEditor.Generated.Cpp.MaterialProductWriter.ProductVersion, BitConverter.ToUInt32(payload, 4));
            Assert.Equal((uint)payload.Length, BitConverter.ToUInt32(payload, 12));

            const int root = 16;
            uint hashOffset = BitConverter.ToUInt32(payload, root + 0);
            uint hashLength = BitConverter.ToUInt32(payload, root + 4);
            var cooked = new ParsedMaterial
            {
                SourceHash = System.Text.Encoding.UTF8.GetString(payload, (int)hashOffset, (int)hashLength),
                ParamBlockChunk = BitConverter.ToUInt32(payload, root + 8),
                PixelShaderChunk = BitConverter.ToUInt32(payload, root + 12),
                ResolveShaderChunk = BitConverter.ToUInt32(payload, root + 16),
                BlendMode = payload[root + 36],
                OpacityMaskClipValue = BitConverter.ToSingle(payload, root + 40),
                ShadowShaderChunk = BitConverter.ToUInt32(payload, root + 44),
                ShadowDistanceShaderChunk = BitConverter.ToUInt32(payload, root + 48),
                VisBufferMaskShaderChunk = BitConverter.ToUInt32(payload, root + 52),
            };
            uint texOffset = BitConverter.ToUInt32(payload, root + 20);
            uint texCount = BitConverter.ToUInt32(payload, root + 24);
            for (uint i = 0; i < texCount; ++i)
            {
                int element = (int)(texOffset + i * 56);
                cooked.Textures.Add(new ParsedTexture
                {
                    Offset = BitConverter.ToUInt32(payload, element),
                    GuidLow = BitConverter.ToUInt64(payload, element + 8),
                    GuidHigh = BitConverter.ToUInt64(payload, element + 16),
                    AddressOverride = payload[element + 48],
                });
            }
            return cooked;
        }

        private byte[] ReadBulk(AssetFileHeader header, int chunkIndex)
        {
            Assert.InRange(chunkIndex, 0, header.BulkChunks.Count - 1);
            BulkChunkRef chunk = header.BulkChunks[chunkIndex];
            using FileStream stream = File.OpenRead(_cooked);
            stream.Seek((long)chunk.Offset, SeekOrigin.Begin);
            byte[] bytes = new byte[chunk.Size];
            int read = stream.Read(bytes, 0, bytes.Length);
            Assert.Equal(bytes.Length, read);
            return bytes;
        }

        public void Dispose()
        {
            try { File.Delete(_mat); } catch { }
            try { File.Delete(_cooked); } catch { }
        }
    }
}
