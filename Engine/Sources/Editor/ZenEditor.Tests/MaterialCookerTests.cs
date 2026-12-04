using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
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
        // 専用ディレクトリに隔離する(CAS = cooked 隣接の cas/ を使うため、%TEMP% 直下だと
        // 並列テストと共有になりファイル数の検証がフレークする+ゴミが残る)。
        private readonly string _dir = Directory.CreateDirectory(
            Path.Combine(Path.GetTempPath(), "ZenMatCook_" + Guid.NewGuid().ToString("N"))).FullName;
        private readonly string _mat;
        private readonly string _cooked;

        public MaterialCookerTests()
        {
            _mat = Path.Combine(_dir, "source.znasset");
            _cooked = Path.Combine(_dir, "cooked.znasset");
        }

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
            Assert.Equal(4, header.BulkChunks.Count); // param / GBuffer PS / VisBuffer リゾルブ PS / RT の焼き CS(Opaque はシャドウ PS 無し)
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
                Texture = (HardAssetId<Texture2DAsset>)texId,
                SamplerOverride = TextureSamplerOverride.Clamp,
                SamplerOverrideV = TextureSamplerOverride.Mirror,
                SamplerFilter = TextureFilterOverride.Nearest,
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
            // V 軸(Field 7 @50)とフィルタ(Field 8 @51)も同じ表へ(glTF の wrapS ≠ wrapT / NEAREST)。
            Assert.Equal((byte)TextureSamplerOverride.Mirror, cooked.Textures[0].AddressOverrideV);
            Assert.Equal((byte)TextureFilterOverride.Nearest, cooked.Textures[0].FilterOverride);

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
            Assert.Equal(7, header.BulkChunks.Count); // + RT の焼き CS(末尾)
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
        public void Cook_PositionOffsetGraph_EmitsVertexShaderAndDistanceShader()
        {
            // WPO(Opaque): 生成 VS(MeshMaterialVertexStage<GeneratedMaterial>)と距離マップ PS が焼かれる
            // (シャドウ depth PS / VisBuffer マスク PS は Masked 専用のまま無し)。実コンパイルまで通す =
            // 「evalVertex 入り生成マテリアルが VS テンプレートでコンパイルできる」ことの保証。
            var graph = new MaterialGraph();
            var amp = new ScalarParameterNode { ParameterName = "Amp", Value = 0.25f };
            graph.Add(amp);
            graph.Connect(amp.Outputs[0], graph.Output.PositionOffset);

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            // bulk: param / PS / resolve + distance PS(3)+ VS(4)= 5 本。
            Assert.Equal(6, header.BulkChunks.Count); // + RT の焼き CS(末尾)
            Assert.Equal(0xFFFFFFFFu, cooked.ShadowShaderChunk);        // depth-only は PS 不要(Opaque)
            Assert.Equal(3u, cooked.ShadowDistanceShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.VisBufferMaskShaderChunk); // Masked 専用のまま
            Assert.Equal(4u, cooked.VertexShaderChunk);
            foreach (uint chunk in new[] { cooked.ShadowDistanceShaderChunk, cooked.VertexShaderChunk })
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
        public void Cook_CustomAndStaticSwitchGraph_CompilesAllTemplates()
        {
            // Custom の自由関数 + Static Switch を含む生成ソースが G-Buffer/VisBuffer リゾルブ両テンプレート
            // への差し込みで実コンパイルできる(自由関数と import 順の整合の保証)。
            var graph = new MaterialGraph();
            var custom = new ZenEditor.Material.Model.Nodes.CustomNode
            {
                InputsSpec = "UV:float2",
                OutputType = MaterialValueType.Float3,
                Code = "return float3(frac(UV * 8.0), 0.5);",
            };
            var sw = new ZenEditor.Material.Model.Nodes.StaticSwitchNode { Value = true };
            graph.Add(custom);
            graph.Add(sw);
            graph.Connect(custom.Outputs[0], sw.Inputs[0]);
            graph.Connect(sw.Outputs[0], graph.Output.BaseColor);

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.Equal(4, header.BulkChunks.Count); // Opaque・WPO 無し = 従来の 3 本 + RT の焼き CS
            byte[] dxil = ReadBulk(header, (int)cooked.PixelShaderChunk);
            Assert.True(dxil.Length > 64);
        }

        [Fact]
        public void Cook_ShaderChunks_AreContentAddressed_AndRecookAddsNothing()
        {
            // DXIL は CAS(cooked 隣接の cas/)へ置かれる: チャンク行は ContentHash 参照で、
            // param ブロック(chunk 0)だけがインライン。再 cook(同一ソース)は cas に何も足さない
            // (write-if-absent = インスタンスを何個焼いても同一 DXIL はディスク 1 部)。
            var graph = new MaterialGraph();
            var rough = new ScalarParameterNode { ParameterName = "R", Value = 0.5f };
            graph.Add(rough);
            graph.Connect(rough.Outputs[0], graph.Output.Roughness);

            CookGraph(graph, out AssetFileHeader header);

            Assert.Equal(BulkChunkKind.InlineOffset, header.BulkChunks[0].Kind); // param ブロック
            for (int i = 1; i < header.BulkChunks.Count; i++)
            {
                Assert.Equal(BulkChunkKind.ContentHash, header.BulkChunks[i].Kind); // DXIL は全て CAS
            }
            string casDir = Path.Combine(Path.GetDirectoryName(_cooked)!, AssetCas.DirectoryName);
            int filesAfterFirst = Directory.GetFiles(casDir).Length;
            Assert.True(filesAfterFirst > 0);

            // 同一グラフの再 cook(= 同じ切替値のインスタンスを追加で焼くのと同型)。
            CookGraph(graph, out AssetFileHeader again);
            Assert.Equal(filesAfterFirst, Directory.GetFiles(casDir).Length); // cas は増えない
            Assert.True(AssetFile.BulkChunksResolvable(_cooked, again));
        }

        [Fact]
        public void Cook_OpaqueWithoutPositionOffset_HasNoVertexShaderChunk()
        {
            // WPO 未接続の Opaque は従来どおり 3 本のまま(vertexShaderChunk = 不在)。
            var graph = new MaterialGraph();
            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);
            Assert.Equal(4, header.BulkChunks.Count); // + RT の焼き CS
            Assert.Equal(0xFFFFFFFFu, cooked.VertexShaderChunk);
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
        public void OutputNode_SubsurfaceThicknessPin_UsableOnlyWhenSubsurfaceAndGBufferMode()
        {
            // Subsurface Thickness ピンは Shading Model = Subsurface かつ G-Buffer に描くモード(Opaque/Masked)でだけ有効。
            var output = new MaterialOutputNode();
            Assert.False(output.IsInputUsable(output.SubsurfaceThickness)); // 既定 Default

            output.ShadingModel = MaterialShadingModel.Subsurface;
            Assert.True(output.IsInputUsable(output.SubsurfaceThickness));
            output.BlendMode = MaterialBlendMode.Masked;
            Assert.True(output.IsInputUsable(output.SubsurfaceThickness));
            output.BlendMode = MaterialBlendMode.Translucent;
            Assert.False(output.IsInputUsable(output.SubsurfaceThickness)); // 半透明は G-Buffer を経由しない
        }

        [Fact]
        public void SubsurfaceGraph_GeneratedSource_OverridesThicknessAndKeepsDefaultUnchanged()
        {
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            var defaultSource = compiler.Compile(new MaterialGraph()).Source;

            var graph = new MaterialGraph();
            graph.Output.ShadingModel = MaterialShadingModel.Subsurface;
            var compiled = compiler.Compile(graph);

            Assert.False(compiled.HasErrors);
            Assert.Equal(MaterialShadingModel.Subsurface, compiled.ShadingModel);
            Assert.Contains("public override float evalSubsurfaceThickness(SurfaceContext ctx, GeneratedMaterialParams params)", compiled.Source);
            Assert.Contains("return saturate(0.0", compiled.Source); // ピン既定 0.0(追加厚みなし = 幾何厚みのみ)
            // Default の生成ソースには Subsurface 関連が一切現れない = 既存マテリアルの SourceHash/PSO を動かさない。
            Assert.DoesNotContain("evalSubsurfaceThickness", defaultSource);
            Assert.Equal(defaultSource, compiler.Compile(new MaterialGraph()).Source);
        }

        [Fact]
        public void OutputNode_SubsurfaceProfilePins_ThicknessSharedAndScaleOnlyForProfileModel()
        {
            // SubsurfaceProfile は厚みピンを Subsurface と共有し、Subsurface Scale ピンは SubsurfaceProfile でだけ有効
            // (SubsurfaceScattering.md §8.1.1)。どちらも G-Buffer に描くモード(Opaque/Masked)だけ。
            var output = new MaterialOutputNode();
            Assert.False(output.IsInputUsable(output.SubsurfaceScale)); // 既定 Default

            output.ShadingModel = MaterialShadingModel.Subsurface;
            Assert.True(output.IsInputUsable(output.SubsurfaceThickness));
            Assert.False(output.IsInputUsable(output.SubsurfaceScale)); // 既存の Subsurface には Scale の欄が増えない

            output.ShadingModel = MaterialShadingModel.SubsurfaceProfile;
            Assert.True(output.IsInputUsable(output.SubsurfaceThickness));
            Assert.True(output.IsInputUsable(output.SubsurfaceScale));
            output.BlendMode = MaterialBlendMode.Masked;
            Assert.True(output.IsInputUsable(output.SubsurfaceScale));
            output.BlendMode = MaterialBlendMode.Translucent;
            Assert.False(output.IsInputUsable(output.SubsurfaceThickness)); // 半透明は G-Buffer を経由しない
            Assert.False(output.IsInputUsable(output.SubsurfaceScale));
        }

        [Fact]
        public void SubsurfaceProfileGraph_GeneratedSource_MatchesSubsurfaceUntilScaleIsUsed()
        {
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            var defaultSource = compiler.Compile(new MaterialGraph()).Source;

            var subsurface = new MaterialGraph();
            subsurface.Output.ShadingModel = MaterialShadingModel.Subsurface;
            var subsurfaceSource = compiler.Compile(subsurface).Source;
            // 既存の Subsurface のソースに Scale は現れない(v1 と同じ = SourceHash/PSO を動かさない)。
            Assert.DoesNotContain("evalSubsurfaceScale", subsurfaceSource);
            Assert.DoesNotContain("evalSubsurfaceScale", defaultSource);

            Assert.DoesNotContain("evalSubsurfaceProfile", subsurfaceSource);
            Assert.DoesNotContain("subsurfaceProfileSlot", subsurfaceSource);

            // SubsurfaceProfile: 枠番号の欄(uint subsurfaceProfileSlot)と evalSubsurfaceProfile が入る。分離の要求は立つ。
            // Scale が未接続・既定値(1)なら evalSubsurfaceScale は入らない。
            var profile = new MaterialGraph();
            profile.Output.ShadingModel = MaterialShadingModel.SubsurfaceProfile;
            var compiled = compiler.Compile(profile);
            Assert.False(compiled.HasErrors);
            Assert.Equal(MaterialShadingModel.SubsurfaceProfile, compiled.ShadingModel);
            Assert.True(compiled.UsesSubsurface);
            Assert.True(compiled.UsesSubsurfaceProfileSlot);
            Assert.Contains("public uint subsurfaceProfileSlot;", compiled.Source);
            Assert.Contains("public override float evalSubsurfaceProfile(SurfaceContext ctx, GeneratedMaterialParams params)", compiled.Source);
            Assert.DoesNotContain("evalSubsurfaceScale", compiled.Source);

            // プロファイル資産を差し替えてもソースは変わらない(資産の同一性はソースに現れない = SourceHash/PSO 不変)。
            profile.Output.SubsurfaceProfile = new HardAssetId<SubsurfaceProfileAsset>(AssetId.New());
            var withProfile = compiler.Compile(profile);
            Assert.Equal(compiled.Source, withProfile.Source);
            Assert.Equal(profile.Output.SubsurfaceProfile.Value, withProfile.SubsurfaceProfile);

            // Subsurface(プロファイル無し)では、プロファイルの指定が残っていても参照しない。
            subsurface.Output.SubsurfaceProfile = profile.Output.SubsurfaceProfile;
            var plain = compiler.Compile(subsurface);
            Assert.Equal(subsurfaceSource, plain.Source);
            Assert.False(plain.UsesSubsurfaceProfileSlot);
            Assert.False(plain.SubsurfaceProfile.IsValid);

            // 既定値以外: evalSubsurfaceScale の override が入る。
            profile.Output.SubsurfaceScale.DefaultValue = 0.5f;
            var scaled = compiler.Compile(profile);
            Assert.False(scaled.HasErrors);
            Assert.Contains("public override float evalSubsurfaceScale(SurfaceContext ctx, GeneratedMaterialParams params)", scaled.Source);
            Assert.Contains("evalSubsurfaceThickness", scaled.Source);

            // Subsurface(プロファイル無し)では、Scale ピンに値や配線が残っていても評価しない。
            subsurface.Output.SubsurfaceScale.DefaultValue = 0.25f;
            Assert.Equal(subsurfaceSource, compiler.Compile(subsurface).Source);

            // 半透明では SubsurfaceProfile も肌として扱わない。
            profile.Output.BlendMode = MaterialBlendMode.Translucent;
            var translucent = compiler.Compile(profile);
            Assert.False(translucent.UsesSubsurface);
            Assert.DoesNotContain("evalSubsurfaceScale", translucent.Source);
        }

        [Fact]
        public void Cook_SubsurfaceProfileGraphWithScale_CompilesBothGBufferTemplates()
        {
            // Subsurface Scale を接続した SubsurfaceProfile が、ラスタ(G-Buffer PS)と VisBuffer リゾルブの両テンプレートで
            // DXIL まで通ること(IMaterial の既定実装 evalSubsurfaceScale と override の型が合っている)。フラグも載る。
            var graph = new MaterialGraph();
            graph.Output.ShadingModel = MaterialShadingModel.SubsurfaceProfile;
            var scale = new ConstantNode { Value = 0.5f };
            var thickness = new ConstantNode { Value = 0.3f };
            graph.Add(scale);
            graph.Add(thickness);
            graph.Connect(scale.Outputs[0], graph.Output.SubsurfaceScale);
            graph.Connect(thickness.Outputs[0], graph.Output.SubsurfaceThickness);

            AssetId profileId = AssetId.New();
            graph.Output.SubsurfaceProfile = new HardAssetId<SubsurfaceProfileAsset>(profileId);

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);
            Assert.Equal(2 | 4, cooked.Flags); // UsesSubsurface | ResolveSrgbBaseColor
            // プロファイルは Hard import(閉包に入り、ランタイムの汎用ローダが先にロードする)。
            Assert.Contains(header.Imports, import => import.Id == profileId && import.Kind == AssetRefKind.Hard);
            foreach (int chunk in new[] { (int)cooked.PixelShaderChunk, (int)cooked.ResolveShaderChunk })
            {
                byte[] dxil = ReadBulk(header, chunk);
                Assert.True(dxil.Length > 64);
                Assert.Equal((byte)'D', dxil[0]);
                Assert.Equal((byte)'X', dxil[1]);
            }
        }

        [Fact]
        public void OutputNode_FoliageTranslucencyPin_UsableOnlyWhenFoliageAndGBufferMode()
        {
            var output = new MaterialOutputNode();
            Assert.False(output.IsInputUsable(output.FoliageTranslucency)); // 既定 Default

            output.ShadingModel = MaterialShadingModel.Foliage;
            Assert.True(output.IsInputUsable(output.FoliageTranslucency));
            output.BlendMode = MaterialBlendMode.Masked;
            Assert.True(output.IsInputUsable(output.FoliageTranslucency));
            output.BlendMode = MaterialBlendMode.Translucent;
            Assert.False(output.IsInputUsable(output.FoliageTranslucency)); // 半透明は G-Buffer を経由しない
        }

        [Fact]
        public void FoliageGraph_GeneratedSource_OverridesTranslucencyAndKeepsDefaultUnchanged()
        {
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            var defaultSource = compiler.Compile(new MaterialGraph()).Source;

            var graph = new MaterialGraph();
            graph.Output.ShadingModel = MaterialShadingModel.Foliage;
            var compiled = compiler.Compile(graph);

            Assert.False(compiled.HasErrors);
            Assert.Equal(MaterialShadingModel.Foliage, compiled.ShadingModel);
            Assert.Contains("public override float evalFoliageTranslucency(SurfaceContext ctx, GeneratedMaterialParams params)", compiled.Source);
            Assert.Contains("return saturate(0.5", compiled.Source); // ピン既定 0.5
            Assert.DoesNotContain("evalFoliageTranslucency", defaultSource);
            Assert.Equal(defaultSource, compiler.Compile(new MaterialGraph()).Source);
        }

        [Fact]
        public void OutputNode_ClearCoatPins_UsableOnlyWhenClearCoatAndGBufferMode()
        {
            var output = new MaterialOutputNode();
            Assert.False(output.IsInputUsable(output.ClearCoat)); // 既定 Default
            Assert.False(output.IsInputUsable(output.ClearCoatRoughness));

            output.ShadingModel = MaterialShadingModel.ClearCoat;
            Assert.True(output.IsInputUsable(output.ClearCoat));
            Assert.True(output.IsInputUsable(output.ClearCoatRoughness));
            output.BlendMode = MaterialBlendMode.Masked;
            Assert.True(output.IsInputUsable(output.ClearCoat));
            output.BlendMode = MaterialBlendMode.Translucent;
            Assert.False(output.IsInputUsable(output.ClearCoat)); // 半透明は G-Buffer を経由しない
            Assert.False(output.IsInputUsable(output.ClearCoatRoughness));
        }

        [Fact]
        public void ClearCoatGraph_GeneratedSource_OverridesClearCoatAndKeepsDefaultUnchanged()
        {
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            var defaultSource = compiler.Compile(new MaterialGraph()).Source;

            var graph = new MaterialGraph();
            graph.Output.ShadingModel = MaterialShadingModel.ClearCoat;
            var compiled = compiler.Compile(graph);

            Assert.False(compiled.HasErrors);
            Assert.Equal(MaterialShadingModel.ClearCoat, compiled.ShadingModel);
            Assert.Contains("public override float2 evalClearCoat(SurfaceContext ctx, GeneratedMaterialParams params)", compiled.Source);
            Assert.Contains("return float2(saturate(1.0", compiled.Source); // ピン既定: 量 1.0 / 粗さ 0.1
            Assert.DoesNotContain("evalClearCoat", defaultSource);
            Assert.Equal(defaultSource, compiler.Compile(new MaterialGraph()).Source);
        }

        [Fact]
        public void Cook_ClearCoatGraph_CompilesBothGBufferTemplates()
        {
            // Clear Coat: 量/粗さの定数を接続し、生成された evalClearCoat の override がラスタ(G-Buffer PS)と
            // VisBuffer リゾルブの両テンプレートで実際に DXIL まで通ることを確認する(ソース文字列の検査だけでは
            // IMaterial の既定実装との型不一致を拾えない)。
            var graph = new MaterialGraph();
            graph.Output.ShadingModel = MaterialShadingModel.ClearCoat;
            var coat = new ConstantNode { Value = 0.8f };
            var coatRoughness = new ConstantNode { Value = 0.2f };
            graph.Add(coat);
            graph.Add(coatRoughness);
            graph.Connect(coat.Outputs[0], graph.Output.ClearCoat);
            graph.Connect(coatRoughness.Outputs[0], graph.Output.ClearCoatRoughness);

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);
            foreach (int chunk in new[] { (int)cooked.PixelShaderChunk, (int)cooked.ResolveShaderChunk })
            {
                byte[] dxil = ReadBulk(header, chunk);
                Assert.True(dxil.Length > 64);
                Assert.Equal((byte)'D', dxil[0]);
                Assert.Equal((byte)'X', dxil[1]);
            }
        }

        [Fact]
        public void GraphDocument_RoundTripsEveryOutputNodeProperty()
        {
            // 出力ノードは MaterialGraph が所有し、文書からは「状態の写し」で戻す = 写し漏れたプロパティは保存で消える
            // (TwoSided が消えて glTF の doubleSided が効かなかった)。[ZnProperty] を全部既定以外にして往復させる。
            var graph = new MaterialGraph();
            graph.Output.BlendMode = MaterialBlendMode.Masked;
            graph.Output.ShadingModel = MaterialShadingModel.Foliage;
            graph.Output.OpacityMaskClipValue = 0.75f;
            graph.Output.TwoSided = true;
            graph.Output.SpecularAntiAliasing = true;
            graph.Output.CompositeAfterDepthOfField = true; // 分離半透明(TranslucencyPass.md §10。product flags bit3)
            graph.Output.SubsurfaceProfile = new HardAssetId<SubsurfaceProfileAsset>(AssetId.New());
            var defaults = new MaterialOutputNode();
            // 出力ノード自身が宣言したもの(基底の Id 等はノードの個体情報で、写しの対象ではない)。
            var properties = typeof(MaterialOutputNode)
                .GetProperties(System.Reflection.BindingFlags.Public | System.Reflection.BindingFlags.Instance
                    | System.Reflection.BindingFlags.DeclaredOnly)
                .Where(p => p.GetCustomAttributes(typeof(ZnPropertyAttribute), inherit: true).Length > 0)
                .ToList();
            Assert.NotEmpty(properties);
            foreach (var property in properties)
            {
                Assert.True(!Equals(property.GetValue(graph.Output), property.GetValue(defaults)),
                    $"{property.Name} を既定以外にしてから往復させること(テストの前提)");
            }

            MaterialGraph restored = MaterialGraphDocument.FromGraph(graph).ToGraph();
            foreach (var property in properties)
            {
                Assert.True(Equals(property.GetValue(graph.Output), property.GetValue(restored.Output)),
                    $"{property.Name} が文書の往復で失われた");
            }
        }

        // ===== マテリアル AO / Unlit(Docs/Design/GBufferEmissiveAoUnlit.md) =====

        [Fact]
        public void OutputNode_AmbientOcclusionAndUnlit_PinUsability()
        {
            var output = new MaterialOutputNode();
            Assert.True(output.IsInputUsable(output.AmbientOcclusion)); // Opaque・Default
            output.BlendMode = MaterialBlendMode.Translucent;
            Assert.True(output.IsInputUsable(output.AmbientOcclusion)); // 半透明も同じ式で照らす(環境光に掛ける)
            Assert.True(output.IsInputUsable(output.Roughness));
            Assert.True(output.IsInputUsable(output.Normal));
            output.BlendMode = MaterialBlendMode.SingleLayerWater;
            Assert.False(output.IsInputUsable(output.AmbientOcclusion)); // 水は使わない
            output.BlendMode = MaterialBlendMode.Masked;
            output.ShadingModel = MaterialShadingModel.Unlit;
            // Unlit: 色は Emissive だけ。ライティング入力と AO は使わない。Masked のマスクと WPO は有効。
            Assert.True(output.IsInputUsable(output.Emissive));
            Assert.True(output.IsInputUsable(output.OpacityMask));
            Assert.True(output.IsInputUsable(output.PositionOffset));
            Assert.False(output.IsInputUsable(output.BaseColor));
            Assert.False(output.IsInputUsable(output.Roughness));
            Assert.False(output.IsInputUsable(output.Normal));
            Assert.False(output.IsInputUsable(output.AmbientOcclusion));
            Assert.False(output.IsInputUsable(output.Alpha)); // G-Buffer の Unlit は不透明
            output.BlendMode = MaterialBlendMode.Translucent;
            Assert.True(output.IsInputUsable(output.Alpha));  // 半透明の Unlit は opacity を使う
            Assert.False(output.IsInputUsable(output.BaseColor));
        }

        [Fact]
        public void AmbientOcclusionPin_GeneratedOnlyWhenConnected_DefaultSourceUnchanged()
        {
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            var defaultSource = compiler.Compile(new MaterialGraph()).Source;
            Assert.DoesNotContain("evalAmbientOcclusion", defaultSource);
            Assert.DoesNotContain("isUnlit", defaultSource);

            var graph = new MaterialGraph();
            var ao = new ConstantNode { Value = 0.25f };
            graph.Add(ao);
            graph.Connect(ao.Outputs[0], graph.Output.AmbientOcclusion);
            var compiled = compiler.Compile(graph);
            Assert.False(compiled.HasErrors);
            Assert.Contains("public override float evalAmbientOcclusion(SurfaceContext ctx, GeneratedMaterialParams params)", compiled.Source);
            Assert.Contains("return saturate(0.25", compiled.Source);

            // 半透明も環境光に掛ける = 生成する。水は使わない = 生成しない。
            graph.Output.BlendMode = MaterialBlendMode.Translucent;
            Assert.Contains("evalAmbientOcclusion", compiler.Compile(graph).Source);
            graph.Output.BlendMode = MaterialBlendMode.SingleLayerWater;
            Assert.DoesNotContain("evalAmbientOcclusion", compiler.Compile(graph).Source);
        }

        [Fact]
        public void UnlitGraph_GeneratedSource_OverridesIsUnlitExceptWater()
        {
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            var graph = new MaterialGraph();
            graph.Output.ShadingModel = MaterialShadingModel.Unlit;
            var compiled = compiler.Compile(graph);
            Assert.False(compiled.HasErrors);
            Assert.Equal(MaterialShadingModel.Unlit, compiled.ShadingModel);
            Assert.Contains("public override bool isUnlit()", compiled.Source);

            graph.Output.BlendMode = MaterialBlendMode.Translucent; // 半透明の forward も isUnlit を見て emissive だけを出す
            var translucent = compiler.Compile(graph);
            Assert.Equal(MaterialShadingModel.Unlit, translucent.ShadingModel);
            Assert.Contains("public override bool isUnlit()", translucent.Source);

            graph.Output.BlendMode = MaterialBlendMode.SingleLayerWater; // 水は Unlit を持たない
            var water = compiler.Compile(graph);
            Assert.DoesNotContain("isUnlit", water.Source);
        }

        [Fact]
        public void SpecularAntiAliasing_OptInOverride_DefaultSourceUnchanged()
        {
            // 幾何スペキュラ AA は既定 Off(RenderPipeline.md §2-1-b)。Off のソースには override が無い = 従来とバイト同一。
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            var graph = new MaterialGraph();
            Assert.False(graph.Output.SpecularAntiAliasing);
            Assert.DoesNotContain("usesSpecularAntiAliasing", compiler.Compile(graph).Source);

            graph.Output.SpecularAntiAliasing = true;
            var compiled = compiler.Compile(graph);
            Assert.False(compiled.HasErrors);
            Assert.Contains("public override bool usesSpecularAntiAliasing()", compiled.Source);
            graph.Output.BlendMode = MaterialBlendMode.Translucent; // 半透明の forward も同じ判定を見る
            Assert.Contains("usesSpecularAntiAliasing", compiler.Compile(graph).Source);

            // 水は常に掛ける(WaterMaterial が自前で見る)・デカールと Unlit は対象外 = override を出さない。
            graph.Output.BlendMode = MaterialBlendMode.SingleLayerWater;
            Assert.DoesNotContain("usesSpecularAntiAliasing", compiler.Compile(graph).Source);
            graph.Output.BlendMode = MaterialBlendMode.Decal;
            Assert.DoesNotContain("usesSpecularAntiAliasing", compiler.Compile(graph).Source);
            graph.Output.BlendMode = MaterialBlendMode.Opaque;
            graph.Output.ShadingModel = MaterialShadingModel.Unlit;
            Assert.DoesNotContain("usesSpecularAntiAliasing", compiler.Compile(graph).Source);
        }

        [Fact]
        public void UnlitGraph_DoesNotLowerUnusedLightingInputs()
        {
            // Unlit で無効表示になった Base Color に壊れたノード(空コードの Custom)が繋がったままでも、生成ソースから外れて通る。
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            foreach (Func<MaterialOutputNode, NodePin> pin in new Func<MaterialOutputNode, NodePin>[]
                { o => o.BaseColor, o => o.Roughness, o => o.Metallic, o => o.Normal, o => o.Alpha })
            {
                var graph2 = new MaterialGraph();
                graph2.Output.ShadingModel = MaterialShadingModel.Unlit;
                var broken = new CustomNode { InputsSpec = "", Code = "" };
                graph2.Add(broken);
                graph2.Connect(broken.Outputs[0], pin(graph2.Output));
                Assert.False(compiler.Compile(graph2).HasErrors, pin(graph2.Output).Name);

                graph2.Output.ShadingModel = MaterialShadingModel.Default; // 前提: 使うモードでは同じノードがエラーになる
                Assert.True(compiler.Compile(graph2).HasErrors, pin(graph2.Output).Name);
            }
        }

        [Fact]
        public void Cook_UnlitAndAmbientOcclusionGraphs_CompileBothGBufferTemplates()
        {
            // evalAmbientOcclusion / isUnlit / usesSpecularAntiAliasing の override がラスタ(G-Buffer PS)と VisBuffer リゾルブの両テンプレートで
            // DXIL まで通ること(IMaterial の既定実装とのシグネチャ不一致はソース文字列の検査では拾えない)。
            var aoGraph = new MaterialGraph();
            var ao = new ConstantNode { Value = 0.5f };
            aoGraph.Add(ao);
            aoGraph.Connect(ao.Outputs[0], aoGraph.Output.AmbientOcclusion);
            var unlitGraph = new MaterialGraph();
            unlitGraph.Output.ShadingModel = MaterialShadingModel.Unlit;
            var color = new Vector3Node { X = 1.0f, Y = 0.5f, Z = 0.25f };
            unlitGraph.Add(color);
            unlitGraph.Connect(color.Outputs[0], unlitGraph.Output.Emissive);

            var specularAaGraph = new MaterialGraph();
            specularAaGraph.Output.SpecularAntiAliasing = true; // usesSpecularAntiAliasing の override

            foreach (MaterialGraph graph in new[] { aoGraph, unlitGraph, specularAaGraph })
            {
                ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);
                foreach (int chunk in new[] { (int)cooked.PixelShaderChunk, (int)cooked.ResolveShaderChunk })
                {
                    byte[] dxil = ReadBulk(header, chunk);
                    Assert.True(dxil.Length > 64);
                    Assert.Equal((byte)'D', dxil[0]);
                    Assert.Equal((byte)'X', dxil[1]);
                }
            }
        }

        // ===== Material Parameter Collection(Docs/Design/MaterialParameterCollection.md) =====

        [Fact]
        public void CollectionParameterNode_GeneratesUintFieldAndLoadCall_AndReportsBinding()
        {
            var collectionId = new AssetId(0xC011EC7100000001ul, 0x0000000000000002ul);
            var graph = new MaterialGraph();
            var node = new CollectionParameterNode
            {
                Collection = new HardAssetId<MaterialParameterCollectionAsset>(collectionId),
                ParameterName = "Wetness",
            };
            graph.Add(node);
            graph.Connect(node.Outputs[2], graph.Output.Roughness); // R(x 成分 = スカラ)

            var compiled = new ZenEditor.Material.Compiler.SlangMaterialCompiler().Compile(graph);
            Assert.False(compiled.HasErrors);
            Assert.Contains("    public uint c0;", compiled.Source);
            Assert.Contains("loadCollectionParameter(params.c0)", compiled.Source);
            Assert.DoesNotContain("Wetness", compiled.Source); // 名前はソースに出ない(SourceHash 不変)
            var binding = Assert.Single(compiled.Collections);
            Assert.Equal("c0", binding.Field);
            Assert.Equal(collectionId, binding.Collection);
            Assert.Equal("Wetness", binding.ParameterName);

            // 同じ(コレクション, 名前)の 2 個目は同じ欄へ集約される。
            var second = new CollectionParameterNode
            {
                Collection = new HardAssetId<MaterialParameterCollectionAsset>(collectionId),
                ParameterName = "Wetness",
            };
            graph.Add(second);
            graph.Connect(second.Outputs[2], graph.Output.Metallic);
            compiled = new ZenEditor.Material.Compiler.SlangMaterialCompiler().Compile(graph);
            Assert.Single(compiled.Collections);
        }

        [Fact]
        public void Cook_CollectionParameterGraph_DeclaresHardImportAndCompiles()
        {
            var collectionId = new AssetId(0xC011EC7100000001ul, 0x0000000000000002ul);
            var graph = new MaterialGraph();
            var node = new CollectionParameterNode
            {
                Collection = new HardAssetId<MaterialParameterCollectionAsset>(collectionId),
                ParameterName = "TeamColor",
            };
            graph.Add(node);
            graph.Connect(node.Outputs[1], graph.Output.BaseColor); // RGB

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);
            // 生成 PS は両テンプレートで DXIL まで通る(loadCollectionParameter が ZenMaterial.slang に居る)。
            foreach (int chunk in new[] { (int)cooked.PixelShaderChunk, (int)cooked.ResolveShaderChunk })
            {
                byte[] dxil = ReadBulk(header, chunk);
                Assert.True(dxil.Length > 64);
            }
            // コレクションは Hard import(閉包に入る = ランタイムの汎用ローダが先に読む)。
            AssetImport import = Assert.Single(header.Imports, i => i.Id == collectionId);
            Assert.Equal(AssetRefKind.Hard, import.Kind);
            // パラメータブロックは参照欄 4B(0xFFFFFFFF = 未解決)だけ。
            byte[] paramBlock = ReadBulk(header, (int)cooked.ParamBlockChunk);
            Assert.Equal(4, paramBlock.Length);
            Assert.Equal(0xFFFFFFFFu, BitConverter.ToUInt32(paramBlock, 0));
        }

        [Fact]
        public void MaterialParameterCollectionCooker_LaysOutOneRegisterPerParameter()
        {
            var asset = new MaterialParameterCollectionAsset();
            asset.ScalarParameters.Add(new CollectionScalarParameter { Name = "Wetness", DefaultValue = 0.25f });
            asset.ScalarParameters.Add(new CollectionScalarParameter { Name = "Wind", DefaultValue = 2.0f, ParameterId = Guid.Parse("11111111-2222-3333-4444-555555555555") });
            asset.VectorParameters.Add(new CollectionVectorParameter { Name = "TeamColor", DefaultValue = new ZenEditor.Mathematics.Vector4(1, 0.5f, 0, 1) });
            asset.VectorParameters.Add(new CollectionVectorParameter { Name = "Wetness" }); // 重複名 → 捨てて警告

            var warnings = new List<string>();
            var writer = ZenEditor.Material.MaterialParameterCollectionCooker.Build(asset, warnings);
            Assert.Single(warnings);
            Assert.Equal(3, writer.Parameters.Count);
            Assert.Equal(12, writer.Defaults.Count); // 3 レジスタ × float4
            Assert.Equal("Wetness", writer.Parameters[0].Name);
            Assert.Equal(0u, writer.Parameters[0].RegisterIndex);
            Assert.Equal(1u, writer.Parameters[0].ComponentCount);
            Assert.Equal(0.25f, writer.Defaults[0]);
            Assert.Equal("Wind", writer.Parameters[1].Name);
            Assert.Equal(1u, writer.Parameters[1].RegisterIndex);
            Assert.Equal(AssetId.FromGuid(Guid.Parse("11111111-2222-3333-4444-555555555555")), writer.Parameters[1].ParameterId);
            Assert.Equal("TeamColor", writer.Parameters[2].Name);
            Assert.Equal(2u, writer.Parameters[2].RegisterIndex);
            Assert.Equal(4u, writer.Parameters[2].ComponentCount);
            Assert.Equal(new[] { 1.0f, 0.5f, 0.0f, 1.0f }, writer.Defaults.GetRange(8, 4));
            // 未採番のスカラは名前から決定的に採番される(再 cook で揺れない)。
            Assert.True(writer.Parameters[0].ParameterId.IsValid);
            var again = ZenEditor.Material.MaterialParameterCollectionCooker.Build(asset, new List<string>());
            Assert.Equal(writer.Parameters[0].ParameterId, again.Parameters[0].ParameterId);
            // golden(C++ EngineTests の MaterialParameterCollectionProductTest が同じバイト列を読む)。
            try
            {
                System.IO.File.WriteAllText(
                    System.IO.Path.Combine(System.IO.Path.GetTempPath(), "ZenMaterialParameterCollectionGolden.actual.hex"),
                    Convert.ToHexString(writer.Build()));
            }
            catch (System.IO.IOException) { }
        }

        [Fact]
        public void TwoSided_DoesNotChangeGeneratedSource_ButSetsCompileFlag()
        {
            // TwoSided は product フラグ(cull None の PSO バリアント)であってソースには焼かれない = SourceHash/PSO 共有不変。
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            var defaultSource = compiler.Compile(new MaterialGraph()).Source;

            var graph = new MaterialGraph();
            graph.Output.TwoSided = true;
            var compiled = compiler.Compile(graph);
            Assert.True(compiled.TwoSided);
            Assert.Equal(defaultSource, compiled.Source);

            graph.Output.BlendMode = MaterialBlendMode.Translucent; // 半透明も両面(cull None + 裏面の法線反転。LitTranslucency.md §2.4)
            Assert.True(compiler.Compile(graph).TwoSided);
            graph.Output.BlendMode = MaterialBlendMode.SingleLayerWater; // 水は片面固定
            Assert.False(compiler.Compile(graph).TwoSided);
        }

        [Fact]
        public void UsesSubsurface_FollowsActiveSubsurfaceShadingModel()
        {
            // 肌の拡散の分離が要るか(product flags bit1)。Shading Model が Subsurface で、かつ G-Buffer に描くモードのときだけ立つ。
            // ランタイムはこのフラグを持つマテリアルが無いシーンで分離バッファも SSS パスも作らない(SubsurfaceScattering.md §8.2)。
            var compiler = new ZenEditor.Material.Compiler.SlangMaterialCompiler();
            Assert.False(compiler.Compile(new MaterialGraph()).UsesSubsurface);

            var graph = new MaterialGraph();
            graph.Output.ShadingModel = MaterialShadingModel.Subsurface;
            Assert.True(compiler.Compile(graph).UsesSubsurface);
            graph.Output.BlendMode = MaterialBlendMode.Masked;
            Assert.True(compiler.Compile(graph).UsesSubsurface);

            graph.Output.BlendMode = MaterialBlendMode.Translucent; // 半透明は G-Buffer を通らない = 肌として扱われない
            Assert.False(compiler.Compile(graph).UsesSubsurface);

            foreach (var model in new[] { MaterialShadingModel.Foliage, MaterialShadingModel.ClearCoat, MaterialShadingModel.Unlit })
            {
                var other = new MaterialGraph();
                other.Output.ShadingModel = model;
                Assert.False(compiler.Compile(other).UsesSubsurface);
            }
        }

        [Fact]
        public void Cook_WritesProductFlags_TwoSidedAndUsesSubsurface()
        {
            // cook 後の product(C++ の MaterialProduct::flags@64)にフラグが実際に載ること。
            // bit0 = TwoSided(kMaterialProductFlagTwoSided)/ bit1 = UsesSubsurface(kMaterialProductFlagUsesSubsurface)/
            // bit2 = ResolveSrgbBaseColor(kMaterialProductFlagResolveSrgbBaseColor。このビルドの cook は常に立てる)。
            const int srgb = 4;
            Assert.Equal(srgb, CookGraph(new MaterialGraph(), out _).Flags);

            var skin = new MaterialGraph();
            skin.Output.ShadingModel = MaterialShadingModel.Subsurface;
            Assert.Equal(2 | srgb, CookGraph(skin, out _).Flags);

            skin.Output.TwoSided = true;
            Assert.Equal(3 | srgb, CookGraph(skin, out _).Flags);

            var twoSided = new MaterialGraph();
            twoSided.Output.TwoSided = true;
            Assert.Equal(1 | srgb, CookGraph(twoSided, out _).Flags);

            // bit3 = TranslucencyAfterDof(kMaterialProductFlagTranslucencyAfterDof)。半透明のときだけ載る(不透明では無視)。
            var afterDof = new MaterialGraph();
            afterDof.Output.BlendMode = MaterialBlendMode.Translucent;
            afterDof.Output.CompositeAfterDepthOfField = true;
            Assert.Equal(8 | srgb, CookGraph(afterDof, out _).Flags);

            var opaqueAfterDof = new MaterialGraph();
            opaqueAfterDof.Output.CompositeAfterDepthOfField = true;
            Assert.Equal(srgb, CookGraph(opaqueAfterDof, out _).Flags);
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

        /// <summary>
        /// Particle Color ノード(EffectSystem.md §3-2): 半透明では粒用 PS が焼けて DXIL になる。Opaque のマテリアルに置いても
        /// コンパイルは通る(粒以外の段では白 = GetParticleInfo() は常に解決できる)。
        /// </summary>
        [Fact]
        public void Cook_ParticleColorNode_BakesParticleShader_AndCompilesInOpaque()
        {
            var graph = new MaterialGraph();
            var particle = new ParticleColorNode();
            graph.Add(particle);
            graph.Connect(particle.Outputs[0], graph.Output.Emissive); // Color
            graph.Connect(particle.Outputs[1], graph.Output.Alpha);    // Alpha
            graph.Output.BlendMode = MaterialBlendMode.Additive;
            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);
            Assert.NotEqual(0xFFFFFFFFu, cooked.ParticleShaderChunk);
            byte[] dxil = ReadBulk(header, (int)cooked.ParticleShaderChunk);
            Assert.True(dxil.Length > 64);
            Assert.Equal((byte)'D', dxil[0]);

            var opaque = new MaterialGraph();
            var color = new ParticleColorNode();
            opaque.Add(color);
            opaque.Connect(color.Outputs[0], opaque.Output.BaseColor);
            ParsedMaterial opaqueCooked = CookGraph(opaque, out _);
            Assert.NotEqual(0xFFFFFFFFu, opaqueCooked.PixelShaderChunk);
            Assert.Equal(0xFFFFFFFFu, opaqueCooked.ParticleShaderChunk); // 粒用 PS は半透明だけ
        }

        [Fact]
        public void Cook_LitAndUnlitTranslucentGraphs_CompileForwardShader()
        {
            // 半透明の forward PS(ForwardSurfaceRadiance・法線マップ・AO・Unlit 分岐・SV_IsFrontFace)が DXIL まで通ること。
            var lit = new MaterialGraph();
            lit.Output.BlendMode = MaterialBlendMode.Translucent;
            lit.Output.TwoSided = true;
            var rough = new ConstantNode { Value = 0.3f };
            var ao = new ConstantNode { Value = 0.5f };
            var normal = new Vector3Node { X = 0.5f, Y = 0.6f, Z = 1.0f };
            lit.Add(rough);
            lit.Add(ao);
            lit.Add(normal);
            lit.Connect(rough.Outputs[0], lit.Output.Roughness);
            lit.Connect(ao.Outputs[0], lit.Output.AmbientOcclusion);
            lit.Connect(normal.Outputs[0], lit.Output.Normal);
            var unlit = new MaterialGraph();
            unlit.Output.BlendMode = MaterialBlendMode.Additive;
            unlit.Output.ShadingModel = MaterialShadingModel.Unlit;
            foreach (MaterialGraph graph in new[] { lit, unlit })
            {
                ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);
                byte[] dxil = ReadBulk(header, (int)cooked.ForwardShaderChunk);
                Assert.True(dxil.Length > 64);
                Assert.Equal((byte)'D', dxil[0]);
                Assert.Equal((byte)'X', dxil[1]);
            }
        }

        [Fact]
        public void Cook_VertexColorAndUv1_CompileEveryStage()
        {
            // 頂点カラー / UV1 を読むグラフが全段(G-Buffer PS・VisBuffer リゾルブ・マスク・シャドウ)と半透明 forward の DXIL まで通る
            // (SurfaceContext の新しい欄をすべての組み立て経路が埋めている。VertexColorUv1.md §3.2)。
            MaterialGraph Make(MaterialBlendMode mode)
            {
                var graph = new MaterialGraph();
                graph.Output.BlendMode = mode;
                var color = new VertexColorNode();
                var uv1 = new TextureCoordinateNode { CoordinateIndex = TextureCoordinateIndex.UV1 };
                var tex = new TextureSampleNode { ParameterName = "Tex" };
                var multiply = new MultiplyNode();
                graph.Add(color);
                graph.Add(uv1);
                graph.Add(tex);
                graph.Add(multiply);
                graph.Connect(uv1.Outputs[0], tex.Inputs.Single(p => p.Name == "UV"));
                graph.Connect(tex.Outputs.Single(p => p.Name == "RGB"), multiply.Inputs[0]);
                graph.Connect(color.Outputs.Single(p => p.Name == "RGB"), multiply.Inputs[1]);
                graph.Connect(multiply.Outputs[0], graph.Output.BaseColor);
                if (mode == MaterialBlendMode.Masked)
                {
                    graph.Connect(color.Outputs.Single(p => p.Name == "A"), graph.Output.OpacityMask);
                }
                if (mode == MaterialBlendMode.Translucent)
                {
                    graph.Connect(color.Outputs.Single(p => p.Name == "A"), graph.Output.Alpha);
                }
                return graph;
            }

            foreach (MaterialBlendMode mode in new[] { MaterialBlendMode.Opaque, MaterialBlendMode.Masked, MaterialBlendMode.Translucent })
            {
                ParsedMaterial cooked = CookGraph(Make(mode), out AssetFileHeader header);
                Assert.True(header.BulkChunks.Count >= 2, mode.ToString());
                for (int chunk = 1; chunk < header.BulkChunks.Count; ++chunk)
                {
                    byte[] dxil = ReadBulk(header, chunk);
                    Assert.True(dxil.Length > 64, $"{mode} chunk {chunk}");
                    Assert.Equal((byte)'D', dxil[0]);
                }
            }
        }

        /// <summary>
        /// レイトレのヒット面を焼く CS(Docs/Design/RtSurfaceBake.md)は全モードで焼かれ、bulk の末尾に DXIL が入る。
        /// グラフが読む画素の文脈は印(surfaceContextReads)に入る(焼きでは中立の値 = 近似になる)。
        /// </summary>
        [Fact]
        public void Cook_BakesSurfaceBakeShader_AndRecordsContextReads()
        {
            var graph = new MaterialGraph();
            var position = new WorldPositionNode();
            var time = new TimeNode();
            var frac = new FracNode();
            var mul = new MultiplyNode();
            graph.Add(position);
            graph.Add(time);
            graph.Add(frac);
            graph.Add(mul);
            graph.Connect(position.Outputs[0], frac.Inputs[0]);
            graph.Connect(frac.Outputs[0], mul.Inputs[0]);
            graph.Connect(time.Outputs[0], mul.Inputs[1]);
            graph.Connect(mul.Outputs[0], graph.Output.BaseColor);

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.Equal((uint)(header.BulkChunks.Count - 1), cooked.SurfaceBakeShaderChunk); // 末尾
            byte[] dxil = ReadBulk(header, (int)cooked.SurfaceBakeShaderChunk);
            Assert.True(dxil.Length > 64);
            Assert.Equal((byte)'D', dxil[0]);
            Assert.Equal((byte)'X', dxil[1]);
            Assert.Equal((byte)ZenEditor.Material.Compiler.SurfaceContextReads.Time, (byte)(cooked.SurfaceContextReads & (byte)ZenEditor.Material.Compiler.SurfaceContextReads.Time));
            Assert.Equal((byte)ZenEditor.Material.Compiler.SurfaceContextReads.WorldPosition,
                (byte)(cooked.SurfaceContextReads & (byte)ZenEditor.Material.Compiler.SurfaceContextReads.WorldPosition));
            Assert.Equal(0, cooked.SurfaceContextReads & (byte)ZenEditor.Material.Compiler.SurfaceContextReads.ViewDirection);
        }

        /// <summary>
        /// キューブ欄(TextureCube Sample)は product のテクスチャ表に次元 = 1(Cube)で載り、2D の欄は 0 のまま。
        /// ランタイムはこの値で資源の型と既定テクスチャ(キューブ)を選ぶ。
        /// </summary>
        [Fact]
        public void Cook_TextureCubeSample_RecordsCubeDimension()
        {
            var cubeId = new AssetId(0x0102030405060708UL, 0x1112131415161718UL);
            var texId = new AssetId(0x2122232425262728UL, 0x3132333435363738UL);
            var graph = new MaterialGraph();
            var cube = new TextureCubeSampleNode { Texture = (HardAssetId<TextureCubeAsset>)cubeId, ParameterId = Guid.NewGuid() };
            var sample = new TextureSampleNode { Texture = (HardAssetId<Texture2DAsset>)texId, ParameterId = Guid.NewGuid() };
            var mul = new MultiplyNode();
            graph.Add(cube);
            graph.Add(sample);
            graph.Add(mul);
            graph.Connect(cube.Outputs[1], mul.Inputs[0]);   // RGB
            graph.Connect(sample.Outputs[1], mul.Inputs[1]); // RGB
            graph.Connect(mul.Outputs[0], graph.Output.BaseColor);

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader _);

            Assert.Equal(2, cooked.Textures.Count);
            ParsedTexture cubeRow = Assert.Single(cooked.Textures, t => t.GuidLow == cubeId.Low);
            ParsedTexture texRow = Assert.Single(cooked.Textures, t => t.GuidLow == texId.Low);
            Assert.Equal((byte)1, cubeRow.Dimension);
            Assert.Equal((byte)0, texRow.Dimension);
        }

        [Fact]
        public void Cook_TranslucentGraph_EmitsForwardShaderOnly()
        {
            // 半透明: forward PS だけが焼かれ、G-Buffer/リゾルブ/シャドウ系 chunk は不在
            // (モード別ロード契約 = ランタイム ResMaterial は forward を必須検証し pixel を読まない)。
            var graph = new MaterialGraph();
            var color = new Vector3Node { X = 1.0f, Y = 0.5f, Z = 0.25f };
            var opacity = new ConstantNode { Value = 0.5f };
            graph.Add(color);
            graph.Add(opacity);
            graph.Connect(color.Outputs[0], graph.Output.BaseColor);
            graph.Connect(opacity.Outputs[0], graph.Output.Alpha);
            graph.Output.BlendMode = MaterialBlendMode.Translucent;

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.Equal(4, header.BulkChunks.Count); // param / forward PS / 粒用 PS / RT の焼き CS
            Assert.Equal(2, cooked.BlendMode);
            Assert.Equal(0xFFFFFFFFu, cooked.PixelShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.ResolveShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.ShadowShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.ShadowDistanceShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.VisBufferMaskShaderChunk);
            Assert.Equal(1u, cooked.ForwardShaderChunk);
            Assert.Equal(2u, cooked.ParticleShaderChunk); // エフェクトの粒用(EffectSystem.md §3-2)

            // forward PS は実コンパイル済みの DXIL コンテナ('DXBC')。
            byte[] dxil = ReadBulk(header, (int)cooked.ForwardShaderChunk);
            Assert.True(dxil.Length > 64);
            Assert.Equal((byte)'D', dxil[0]);
            Assert.Equal((byte)'X', dxil[1]);
            Assert.Equal((byte)'B', dxil[2]);
            Assert.Equal((byte)'C', dxil[3]);
        }

        [Fact]
        public void Cook_DecalGraph_EmitsDecalShaderOnly()
        {
            // Decal(Docs/Design/Decal.md §3.3): デカールのテンプレート(DecalMaterialPixelStage<GeneratedMaterial>)の PS だけが
            // forward chunk に焼かれる(実コンパイル = 生成マテリアルとテンプレートの整合を保証)。メッシュの経路・影・RT の焼きは無い。
            var graph = new MaterialGraph();
            var color = new Vector3Node { X = 0.1f, Y = 0.08f, Z = 0.05f };
            var rough = new ConstantNode { Value = 0.9f };
            var alpha = new ConstantNode { Value = 0.6f };
            graph.Add(color);
            graph.Add(rough);
            graph.Add(alpha);
            graph.Connect(color.Outputs[0], graph.Output.BaseColor);
            graph.Connect(rough.Outputs[0], graph.Output.Roughness);
            graph.Connect(alpha.Outputs[0], graph.Output.Alpha);
            graph.Output.BlendMode = MaterialBlendMode.Decal;

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.Equal(2, header.BulkChunks.Count); // param / decal(forward chunk)のみ
            Assert.Equal(5, cooked.BlendMode);
            Assert.Equal(0xFFFFFFFFu, cooked.PixelShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.ResolveShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.ShadowShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.VertexShaderChunk);
            Assert.Equal(1u, cooked.ForwardShaderChunk);

            byte[] dxil = ReadBulk(header, (int)cooked.ForwardShaderChunk);
            Assert.True(dxil.Length > 64);
            Assert.Equal((byte)'D', dxil[0]);
            Assert.Equal((byte)'X', dxil[1]);
            Assert.Equal((byte)'B', dxil[2]);
            Assert.Equal((byte)'C', dxil[3]);
        }

        [Fact]
        public void Cook_SingleLayerWaterGraph_EmitsWaterForwardShader()
        {
            // SingleLayerWater: 水テンプレート(OceanWaterPixelStage<GeneratedMaterial>)の PS だけが
            // forward chunk に焼かれる(実コンパイル = 生成 IWaterMaterial とテンプレートの整合を保証)。
            var graph = new MaterialGraph();
            var scatter = new Vector3Node { X = 0.005f, Y = 0.03f, Z = 0.06f };
            var absorption = new Vector3Node { X = 0.32f, Y = 0.09f, Z = 0.06f };
            var rough = new ConstantNode { Value = 0.05f };
            graph.Add(scatter);
            graph.Add(absorption);
            graph.Add(rough);
            graph.Connect(scatter.Outputs[0], graph.Output.BaseColor);
            graph.Connect(absorption.Outputs[0], graph.Output.Absorption);
            graph.Connect(rough.Outputs[0], graph.Output.Roughness);
            graph.Output.BlendMode = MaterialBlendMode.SingleLayerWater;

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.Equal(2, header.BulkChunks.Count); // param / water(forward chunk)のみ
            Assert.Equal(4, cooked.BlendMode);
            Assert.Equal(0xFFFFFFFFu, cooked.PixelShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.ResolveShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.ShadowShaderChunk);
            Assert.Equal(0xFFFFFFFFu, cooked.VertexShaderChunk);
            Assert.Equal(1u, cooked.ForwardShaderChunk);

            byte[] dxil = ReadBulk(header, (int)cooked.ForwardShaderChunk);
            Assert.True(dxil.Length > 64);
            Assert.Equal((byte)'D', dxil[0]);
            Assert.Equal((byte)'X', dxil[1]);
            Assert.Equal((byte)'B', dxil[2]);
            Assert.Equal((byte)'C', dxil[3]);
        }

        [Fact]
        public void Cook_SingleLayerWaterGraph_WithWaterInfoAndArtPins_Compiles()
        {
            // アート制御: Water Info(深さ/泡/太陽高度)をグラフで読み、深さで散乱色をグラデーション、
            // Foam Mask / Specular Scale / Scatter Intensity を接続した水マテリアルが実コンパイルできること
            // (生成 evalWaterExtras と WaterMaterialExtras / GetWaterInfo の整合を保証)。
            var graph = new MaterialGraph();
            var info = new WaterInfoNode();
            var shallow = new Vector3Node { X = 0.05f, Y = 0.25f, Z = 0.2f };
            var deep = new Vector3Node { X = 0.005f, Y = 0.03f, Z = 0.06f };
            var depthScale = new ConstantNode { Value = 0.1f };
            var depthT = new MultiplyNode();
            var depthSat = new SaturateNode();
            var gradient = new LerpNode();
            var foamMaskScale = new ConstantNode { Value = 0.8f };
            var foamMask = new MultiplyNode();
            var specular = new ConstantNode { Value = 1.2f };
            var scatter = new AddNode();
            var scatterBase = new ConstantNode { Value = 0.5f };
            foreach (MaterialNode node in new MaterialNode[] { info, shallow, deep, depthScale, depthT, depthSat, gradient,
                foamMaskScale, foamMask, specular, scatter, scatterBase })
            {
                graph.Add(node);
            }
            // depth → saturate(depth × 0.1) → lerp(shallow, deep) → Base Color
            graph.Connect(info.Outputs[0], depthT.Inputs[0]);
            graph.Connect(depthScale.Outputs[0], depthT.Inputs[1]);
            graph.Connect(depthT.Outputs[0], depthSat.Inputs[0]);
            graph.Connect(shallow.Outputs[0], gradient.Inputs[0]);
            graph.Connect(deep.Outputs[0], gradient.Inputs[1]);
            graph.Connect(depthSat.Outputs[0], gradient.Inputs[2]);
            graph.Connect(gradient.Outputs[0], graph.Output.BaseColor);
            // foam × 0.8 → Foam Mask
            graph.Connect(info.Outputs[1], foamMask.Inputs[0]);
            graph.Connect(foamMaskScale.Outputs[0], foamMask.Inputs[1]);
            graph.Connect(foamMask.Outputs[0], graph.Output.FoamMask);
            // Specular Scale 定数、Scatter Intensity = 0.5 + sun elevation(時刻で散乱を変える)
            graph.Connect(specular.Outputs[0], graph.Output.SpecularScale);
            graph.Connect(scatterBase.Outputs[0], scatter.Inputs[0]);
            graph.Connect(info.Outputs[4], scatter.Inputs[1]);
            graph.Connect(scatter.Outputs[0], graph.Output.ScatterIntensity);
            graph.Output.BlendMode = MaterialBlendMode.SingleLayerWater;

            ParsedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.Equal(4, cooked.BlendMode);
            Assert.Equal(1u, cooked.ForwardShaderChunk);
            byte[] dxil = ReadBulk(header, (int)cooked.ForwardShaderChunk);
            Assert.True(dxil.Length > 64);
            Assert.Equal((byte)'D', dxil[0]);
        }

        [Fact]
        public void Cook_WaterInfoNode_OutsideSingleLayerWater_Fails()
        {
            // Water Info はエンジンの水テンプレートが充填する = 他モードでは cook が失敗すること。
            var graph = new MaterialGraph();
            var info = new WaterInfoNode();
            graph.Add(info);
            graph.Connect(info.Outputs[0], graph.Output.Roughness);
            graph.Output.BlendMode = MaterialBlendMode.Opaque;

            Assert.ThrowsAny<Exception>(() => CookGraph(graph, out _));
        }

        [Fact]
        public void Cook_AdditiveGraph_HasDistinctSourceHash()
        {
            // 同一グラフの Translucent と Additive は SourceHash が分かれること。
            // (差は forward エントリの alpha 出力だけ = ソースへモードを焼かないと hash 衝突し、
            //  ランタイム PSO キャッシュ(hash × path)が PS を取り違える。)
            static MaterialGraph Build(MaterialBlendMode mode)
            {
                var graph = new MaterialGraph();
                var color = new Vector3Node { X = 0.2f, Y = 0.9f, Z = 0.4f };
                graph.Add(color);
                graph.Connect(color.Outputs[0], graph.Output.BaseColor);
                graph.Output.BlendMode = mode;
                return graph;
            }

            ParsedMaterial translucent = CookGraph(Build(MaterialBlendMode.Translucent), out _);
            ParsedMaterial additive = CookGraph(Build(MaterialBlendMode.Additive), out AssetFileHeader header);

            Assert.Equal(3, additive.BlendMode);
            Assert.Equal(1u, additive.ForwardShaderChunk);
            Assert.NotEqual(translucent.SourceHash, additive.SourceHash);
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
            public uint VertexShaderChunk;
            public uint ForwardShaderChunk;
            public uint ParticleShaderChunk;
            public uint SurfaceBakeShaderChunk; // RT のヒット面の焼き CS(RtSurfaceBake.md)
            public byte SurfaceContextReads;    // kMaterialSurfaceRead*
            public byte BlendMode;
            public byte Flags; // MaterialProduct::flags(bit0 = TwoSided / bit1 = UsesSubsurface)
            public float OpacityMaskClipValue;
            public readonly System.Collections.Generic.List<ParsedTexture> Textures = new();
        }

        private sealed class ParsedTexture
        {
            public uint Offset;
            public ulong GuidLow;
            public ulong GuidHigh;
            public byte AddressOverride;
            public byte AddressOverrideV;
            public byte FilterOverride;
            public byte Dimension; // @52(0 = 2D / 1 = キューブ)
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
        /// visBufferMaskShaderChunk@52 / vertexShaderChunk@56、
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
                VertexShaderChunk = BitConverter.ToUInt32(payload, root + 56),
                ForwardShaderChunk = BitConverter.ToUInt32(payload, root + 60),
                Flags = payload[root + 64],
                ParticleShaderChunk = BitConverter.ToUInt32(payload, root + 68), // flags(u8)@64 の後の 4B 境界
                SurfaceBakeShaderChunk = BitConverter.ToUInt32(payload, root + 140), // Field 23(Engine.schema.json の offset)
                SurfaceContextReads = payload[root + 144],                         // Field 24
            };
            uint texOffset = BitConverter.ToUInt32(payload, root + 20);
            uint texCount = BitConverter.ToUInt32(payload, root + 24);
            for (uint i = 0; i < texCount; ++i)
            {
                int element = (int)(texOffset + i * 64);
                cooked.Textures.Add(new ParsedTexture
                {
                    Offset = BitConverter.ToUInt32(payload, element),
                    GuidLow = BitConverter.ToUInt64(payload, element + 8),
                    GuidHigh = BitConverter.ToUInt64(payload, element + 16),
                    AddressOverride = payload[element + 48],
                    AddressOverrideV = payload[element + 50],
                    FilterOverride = payload[element + 51],
                    Dimension = payload[element + 52],
                });
            }
            return cooked;
        }

        private byte[] ReadBulk(AssetFileHeader header, int chunkIndex)
        {
            Assert.InRange(chunkIndex, 0, header.BulkChunks.Count - 1);
            // AssetFile.ReadBulkChunk はインライン/CAS(DXIL は内容アドレス共有ストア)の両方を解決する。
            return AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[chunkIndex]);
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch { }
        }
    }
}
