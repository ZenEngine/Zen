using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 外部地形クッカー(Zen-TerrainCooker.exe)の統合検証。エディタが書いた TerrainAsset source .znasset
    /// (payload = ZTFS v2 のパラメータ、bulk[0] = .r16)をツールに焼かせ、cooked が (a) guid を引き継ぎ
    /// (b) 'TRRN' 型 ID (c) ZPRB product (d) ノード数ぶんの bulk(+物理)を持つことを確認する。
    /// exe が未ビルドなら skip 相当。
    /// </summary>
    public sealed class TerrainCookToolTests : IDisposable
    {
        private readonly string _src = Path.Combine(Path.GetTempPath(), "ZenTerrainSrc_" + Guid.NewGuid().ToString("N") + ".znasset");
        private readonly string _cooked = Path.Combine(Path.GetTempPath(), "ZenTerrainCooked_" + Guid.NewGuid().ToString("N") + ".znasset");

        [Fact]
        public void Cook_R16Source_ProducesQuadtreeProduct()
        {
            string? exe = FindTool("Zen-TerrainCooker.exe");
            if (exe == null)
            {
                return;
            }

            // 513×513 の .r16(2×2 セクタ)。
            const int side = 513;
            byte[] raw = new byte[side * side * 2];
            for (int z = 0; z < side; z++)
            {
                for (int x = 0; x < side; x++)
                {
                    double v = 0.5 + 0.25 * Math.Sin(x * 0.03) * Math.Cos(z * 0.025);
                    ushort u = (ushort)Math.Clamp((int)(v * 65535.0), 0, 65535);
                    int i = (z * side + x) * 2;
                    raw[i] = (byte)(u & 0xFF);
                    raw[i + 1] = (byte)(u >> 8);
                }
            }
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16,
                SourceWidth = side,
                SourceHeight = side,
                SectorsX = 0, // 自動(513 → 2)
                SectorsZ = 0,
                HeightScale = 50.0f,
                HeightOffset = -10.0f,
                SourceFile = new AssetBulkData(raw),
            };
            asset.Layers.Add(new TerrainLayer { TilingMeters = 8.0f });
            AssetId id = AssetId.New();
            File.WriteAllBytes(_src, new AssetSerializer(types).Write(asset, id, editorMetadata: null));

            int exit = RunTool(exe, "--in", _src, "--out", _cooked);
            Assert.Equal(0, exit);
            Assert.True(File.Exists(_cooked));

            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            Assert.Equal(id, header.AssetId);
            Assert.Equal(AssetTypeId.Hash("Zen.Terrain"), header.AssetTypeId); // 'TRRN'(kTerrainAssetTypeId)
            // 2×2 セクタ・5 段 = LOD0:4 + LOD1:1 + LOD2:1 + LOD3:1 + LOD4:1 = 8 ノード
            // → ノードごとに 高さ + WorldData(Slope, Curvature, Flow, Occlusion, Relief, SunExposure = 高さだけから常に派生)の 7 bulk = 56
            //   + 物理 1(ProceduralLandscape.md §4 L0/L6/L7。距離場/ペイント/バイオームは入力が無いので chunk なし)。
            Assert.Equal(57, header.BulkChunks.Count);
            Assert.Equal(257 * 257 * 2, AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[0]).Length);
            for (int k = 1; k <= 6; k++)
            {
                Assert.Equal(257 * 257, AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[k]).Length);
            }
            Assert.Equal(4 * 257 * 257 * 4, AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[56]).Length);

            byte[] payload = AssetFile.ReadPayload(_cooked, header);
            Assert.Equal(0x42525A50u, BitConverter.ToUInt32(payload, 0)); // 'ZPRB'
        }

        /// <summary>
        /// 穴(ProceduralLandscape.md §3.4): MaterialID 255 のサンプルは物理高さが float.MaxValue(非衝突)。
        /// 描画用の高さ chunk は有限値のまま(頂点生成が穴の三角形を退化させる)。
        /// </summary>
        [Fact]
        public void Cook_WithHoleMaterialId_WritesNoCollisionPhysicsSamples()
        {
            string? exe = FindTool("Zen-TerrainCooker.exe");
            if (exe == null)
            {
                return;
            }
            const int side = 257; // 1×1 セクタ
            byte[] raw = new byte[side * side * 2];
            for (int i = 0; i < side * side; i++)
            {
                raw[i * 2] = 0x00; raw[i * 2 + 1] = 0x40; // 0.25 → 25 m
            }
            byte[] ids = new byte[side * side];
            for (int z = 100; z < 140; z++)
            {
                for (int x = 60; x < 90; x++)
                {
                    ids[z * side + x] = 255;
                }
            }
            byte[] png = MakeGray8Png(ids, side, side);
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16,
                SourceWidth = side,
                SourceHeight = side,
                HeightScale = 100.0f,
                HeightOffset = 0.0f,
                SourceFile = new AssetBulkData(raw),
                MaterialIdFile = new AssetBulkData(png),
            };
            AssetId id = AssetId.New();
            File.WriteAllBytes(_src, new AssetSerializer(types).Write(asset, id, editorMetadata: null));

            int exit = RunTool(exe, "--in", _src, "--out", _cooked);
            Assert.Equal(0, exit);
            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            // 物理 chunk は最後(ノード chunk の後ろ)。
            byte[] physics = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[header.BulkChunks.Count - 1]);
            Assert.Equal(side * side * 4, physics.Length);
            int holeIndex = 120 * side + 70;
            int solidIndex = 10 * side + 10;
            Assert.Equal(float.MaxValue, BitConverter.ToSingle(physics, holeIndex * 4));
            Assert.Equal(25.0f, BitConverter.ToSingle(physics, solidIndex * 4), 1);
            // 描画用の高さ(ノード 4 = LOD0 の [32] = 4 × 8(高さ + ID + 6 層))は穴でも周囲と同じ有限値。
            byte[] nodeHeights = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[32]);
            Assert.Equal(BitConverter.ToUInt16(nodeHeights, solidIndex * 2), BitConverter.ToUInt16(nodeHeights, holeIndex * 2));
            // ノード 4 の ID([33])は穴 = 255。
            byte[] nodeIds = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[33]);
            Assert.Equal(255, nodeIds[holeIndex]);
        }

        /// <summary>
        /// 編集レイヤー(ProceduralLandscape.md §3 L1)+ マテリアル ID マップ。bulk は C# が宣言パスの ordinal 順で
        /// 並べる("EditLayer..." < "MaterialIdFile" < "SourceFile")ので、cooker が名前解決していないと高さと ID が
        /// 入れ替わる(旧バグの回帰)。合成結果は物理 chunk(LOD0 float32)で検証する。
        /// </summary>
        [Fact]
        public void Cook_WithEditLayerAndMaterialIds_ComposesLayersAndResolvesBulksByName()
        {
            string? exe = FindTool("Zen-TerrainCooker.exe");
            if (exe == null)
            {
                return;
            }
            const int side = 257; // 1×1 セクタ
            byte[] raw = new byte[side * side * 2];
            for (int i = 0; i < side * side; i++)
            {
                raw[i * 2] = 0x00; raw[i * 2 + 1] = 0x80; // 0.5 → 高さ = 0 + 0.5 × 100 = 50 m
            }
            // ID マップ = 8bit PNG(全テクセル ID 3)。
            byte[] ids = new byte[side * side];
            Array.Fill(ids, (byte)3);
            byte[] png = MakeGray8Png(ids, side, side);
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16,
                SourceWidth = side,
                SourceHeight = side,
                HeightScale = 100.0f,
                HeightOffset = 0.0f,
                SourceFile = new AssetBulkData(raw),
                MaterialIdFile = new AssetBulkData(png),
            };
            // 層 0: 中央 (128,128) を +250 単位(1 cm)= +2.5 m、ID 7 を重み 255 で塗る。層 1: 非表示(効かない)。
            TerrainEditLayer? layer0 = asset.AddPaintLayer("bump");
            Assert.NotNull(layer0);
            byte[] delta = new byte[side * side * 2];
            int center = 128 * side + 128;
            delta[center * 2] = 250; delta[center * 2 + 1] = 0;
            byte[] layerIds = new byte[side * side];
            byte[] weights = new byte[side * side];
            layerIds[center] = 7; weights[center] = 255;
            asset.EditLayerHeightDeltas[0] = new AssetBulkData(delta);
            asset.EditLayerMaterialIds[0] = new AssetBulkData(layerIds);
            asset.EditLayerMaterialWeights[0] = new AssetBulkData(weights);
            TerrainEditLayer? layer1 = asset.AddPaintLayer("hidden");
            Assert.NotNull(layer1);
            layer1!.Visible = false;
            byte[] delta1 = new byte[side * side * 2];
            Array.Fill(delta1, (byte)0x10);
            asset.EditLayerHeightDeltas[1] = new AssetBulkData(delta1);

            AssetId id = AssetId.New();
            File.WriteAllBytes(_src, new AssetSerializer(types).Write(asset, id, editorMetadata: null));
            Assert.True(AssetFile.TryReadHeader(_src, out AssetFileHeader srcHeader));
            Assert.Equal("EditLayerHeightDeltas[000]", srcHeader.BulkNames[0]); // ordinal 順 = 位置 [0] は高さソースではない

            int exit = RunTool(exe, "--in", _src, "--out", _cooked);
            Assert.Equal(0, exit);
            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            // 1 セクタ・5 段 = 5 ノード × (高さ + ID + Slope + Curvature + Flow + Occlusion + Relief + SunExposure) = 40 + 物理 1。
            Assert.Equal(41, header.BulkChunks.Count);
            byte[] physics = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[40]);
            Assert.Equal(side * side * 4, physics.Length);
            float centerHeight = BitConverter.ToSingle(physics, center * 4);
            float cornerHeight = BitConverter.ToSingle(physics, 0);
            Assert.Equal(52.5f, centerHeight, 2); // 50 + 250 × 0.01(非表示層は寄与しない)。R16 ベースの量子化 0.8mm は許容
            Assert.Equal(50.0f, cornerHeight, 2);
            // ノード 4(LOD0 唯一)= 高さ [32], ID [33]: 中央は層 0 の ID 7、他は ID マップの 3(名前解決が効いている)。
            byte[] nodeIds = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[33]);
            Assert.Equal(side * side, nodeIds.Length);
            Assert.Equal(7, nodeIds[center]);
            Assert.Equal(3, nodeIds[0]);
        }

        /// <summary>
        /// 生成層(ProceduralLandscape.md §3.1 / §9 L6): Kind = Splines / Patches の層は cook がパッチ/スプラインから焼く。
        /// 道路スプライン(Road)は高さを平らにし DistanceRoad 層の種になる。円パッチは高さ 60 m・ID 5 を塗る。
        /// cooked のノード chunk 並び = 高さ, ID, Slope, Curvature, Flow, Occlusion, DistanceRoad(record の enum 順)。
        /// </summary>
        [Fact]
        public void Cook_WithRoadSplineAndPatch_WritesWorldDataChunksAndFlattensRoad()
        {
            string? exe = FindTool("Zen-TerrainCooker.exe");
            if (exe == null)
            {
                return;
            }
            const int side = 257; // 1×1 セクタ(128 m)。0.5 m 格子
            // 高さ = 25 + 50 × x / 256(x 方向の斜面)。
            byte[] raw = new byte[side * side * 2];
            for (int z = 0; z < side; z++)
            {
                for (int x = 0; x < side; x++)
                {
                    double v = 0.25 + 0.5 * x / 256.0;
                    ushort u = (ushort)Math.Clamp((int)Math.Round(v * 65535.0), 0, 65535);
                    int i = (z * side + x) * 2;
                    raw[i] = (byte)(u & 0xFF);
                    raw[i + 1] = (byte)(u >> 8);
                }
            }
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16,
                SourceWidth = side,
                SourceHeight = side,
                HeightScale = 100.0f,
                HeightOffset = 0.0f,
                SourceFile = new AssetBulkData(raw),
                RoadDistanceRange = 64.0f,
            };
            // 道路: x = 96 m(テクセル 192)を z 方向へ貫く(高さ 40 m・半幅 4 m・法肩 2 m)。
            var road = new TerrainSpline { Kind = TerrainSplineKind.Road };
            road.Points.Add(new TerrainSplinePoint { X = 96.0f, Z = -4.0f, HalfWidth = 4.0f, Height = 40.0f, Shoulder = 2.0f });
            road.Points.Add(new TerrainSplinePoint { X = 96.0f, Z = 132.0f, HalfWidth = 4.0f, Height = 40.0f, Shoulder = 2.0f });
            asset.Splines.Add(road);
            // 円パッチ: 中心 (32, 32) m・半径 8 m・目標高さ 60 m・ID 5。
            asset.Patches.Add(new TerrainPatch
            {
                Shape = TerrainPatchShape.Circle, CenterX = 32.0f, CenterZ = 32.0f, HalfSizeX = 8.0f, HalfSizeZ = 8.0f,
                Falloff = 0.25f, Blend = TerrainPatchBlend.Alpha, HeightValue = 60.0f, MaterialId = 5,
            });
            TerrainEditLayer? roads = asset.AddGeneratedLayer(TerrainEditLayerKind.Splines, "roads");
            TerrainEditLayer? patches = asset.AddGeneratedLayer(TerrainEditLayerKind.Patches, "patches");
            Assert.NotNull(roads);
            Assert.NotNull(patches);
            Assert.Equal(TerrainEditLayerKind.Splines, roads.Kind);
            Assert.Equal(TerrainEditLayerKind.Patches, patches.Kind);
            Assert.Equal(2, asset.EditLayerHeightDeltas.Count); // 並列 bulk は index を揃える(空)

            AssetId id = AssetId.New();
            File.WriteAllBytes(_src, new AssetSerializer(types).Write(asset, id, editorMetadata: null));
            int exit = RunTool(exe, "--in", _src, "--out", _cooked);
            Assert.Equal(0, exit);
            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            // 5 ノード × (高さ + ID + Slope + Curvature + Flow + Occlusion + DistanceRoad + Relief + SunExposure) = 45 + 物理 1。
            Assert.Equal(46, header.BulkChunks.Count);
            const int perNode = 9;
            const int lod0 = 4; // record は粗→細(LOD4..LOD1 が 1 個ずつ、LOD0 が最後)
            byte[] physics = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[45]);
            Assert.Equal(side * side * 4, physics.Length);
            float HeightAt(int x, int z) => BitConverter.ToSingle(physics, (z * side + x) * 4);
            // 道路の下は平ら(半幅 4 m = 8 テクセル以内はどこでも 40 m)。
            Assert.Equal(40.0f, HeightAt(192, 128), 1);
            Assert.Equal(40.0f, HeightAt(192 - 6, 40), 1);
            Assert.Equal(40.0f, HeightAt(192 + 6, 200), 1);
            // 道路から離れた斜面はそのまま(x = 32 テクセル → 25 + 50 × 32/256 = 31.25。R16 量子化 0.8 mm を許容)。
            Assert.InRange(HeightAt(32, 200), 31.2f, 31.3f);
            // パッチ中心 (64, 64) テクセルは 60 m。
            Assert.Equal(60.0f, HeightAt(64, 64), 1);
            // LOD0 ノードの ID chunk: パッチ中心は ID 5、遠方は 0。
            byte[] ids = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[lod0 * perNode + 1]);
            Assert.Equal(side * side, ids.Length);
            Assert.Equal(5, ids[64 * side + 64]);
            Assert.Equal(0, ids[200 * side + 200]);
            // WorldData chunk はすべて 257² u8。DistanceRoad: 道路中心 = 0、離れるほど単調増加、64 m 以遠 = 255。
            for (int k = 2; k < perNode; k++)
            {
                Assert.Equal(side * side, AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[lod0 * perNode + k]).Length);
            }
            byte[] distRoad = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[lod0 * perNode + 6]);
            Assert.Equal(0, distRoad[128 * side + 192]);
            byte near = distRoad[128 * side + 204];   // 6 m
            byte far = distRoad[128 * side + 120];    // 32 m(道路縁 184 まで)
            Assert.True(near > 0 && near < far && far < 255, $"near={near} far={far}");
            Assert.Equal(255, distRoad[128 * side + 0]); // 92 m > R = 64 m で打ち切り
            // Occlusion: 道路の切り通し(斜面を 40 m へ削った側)は遮蔽が正、平坦部より大きい。
            byte[] occlusion = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[lod0 * perNode + 5]);
            Assert.True(occlusion[128 * side + 192] > occlusion[128 * side + 32], "road cut should be more occluded than the open slope");
            // Relief(§13.19): 60 m のパッチの中心は周りより高い(128 超)、道路の切り通し(40 m へ削った溝)は周りより低い(128 未満)。
            byte[] relief = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[lod0 * perNode + 7]);
            Assert.True(relief[64 * side + 64] > 128, $"patch top relief={relief[64 * side + 64]}");
            Assert.True(relief[128 * side + 192] < 128, $"road cut relief={relief[128 * side + 192]}");
            // SunExposure(§13.19): 全テクセル 257² u8(値の妥当性は TerrainCookTests Topography.* が固定)。
            Assert.Equal(side * side, AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[lod0 * perNode + 8]).Length);
        }

        /// <summary>
        /// Field のスタック(Docs/Design/TerrainFields.md §3)を実 cook で評価する(計画 = 「--fields」の側入力)。
        /// 地形 = 左半分が平ら(0°)・右半分が 45° の斜面。
        /// Rock(スロット 0)= 参照(Slope 30〜45° → 0〜1)→ 手描き(斜面の一角を 0 で上書き)= 平地 0・斜面 ≈ 1・消した所 0(下の生成に依らない)。
        /// Soil(スロット 1)= 手描き(全体 100)を非表示 + 暗黙のボリューム(中央に 255)= 中央 255・他は 0(非表示の行は入らない)。
        /// マテリアル = 取り込み ID マップ(全 3)を非表示 + 層 "hidden"(中央 ID 7)のマテリアルだけ非表示 + 層 "shown"(200,200 に ID 9)。
        /// </summary>
        [Fact]
        public void Cook_FieldStack_ReferenceHandOverwriteAndHiddenRows()
        {
            string? exe = FindTool("Zen-TerrainCooker.exe");
            if (exe == null)
            {
                return;
            }
            const int side = 257;
            byte[] raw = new byte[side * side * 2];
            for (int z = 0; z < side; z++)
            {
                for (int x = 0; x < side; x++)
                {
                    double h = 20.0 + Math.Max(0, x - 128) * 0.5; // 右半分は 1 m 進むごとに 1 m 上がる = 45°
                    ushort u = (ushort)Math.Clamp((int)Math.Round(h / 100.0 * 65535.0), 0, 65535);
                    raw[(z * side + x) * 2] = (byte)(u & 0xFF);
                    raw[(z * side + x) * 2 + 1] = (byte)(u >> 8);
                }
            }
            byte[] baseIds = new byte[side * side];
            Array.Fill(baseIds, (byte)3);
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16,
                SourceWidth = side,
                SourceHeight = side,
                HeightScale = 100.0f,
                SourceFile = new AssetBulkData(raw),
                MaterialIdFile = new AssetBulkData(MakeGray8Png(baseIds, side, side)),
                MaterialBaseVisible = false,
            };
            var table = new Terrain.TerrainAttributeTable();
            table.Attributes.Add(new Terrain.TerrainAttribute { Name = "Rock", Slot = 0 });
            table.Attributes.Add(new Terrain.TerrainAttribute { Name = "Soil", Slot = 1 });
            table.FixIds();
            Guid rock = table.Attributes[0].Id, soil = table.Attributes[1].Id;
            int texels = side * side;
            int center = 128 * side + 128, far = 200 * side + 200, flat = 128 * side + 40, steep = 60 * side + 240, erased = 105 * side + 205;

            asset.InsertFieldRow(-1, new TerrainFieldRow { FieldId = rock, Kind = TerrainFieldRowKind.Reference, Source = Terrain.TerrainFieldSources.Slope, InMin = 30, InMax = 45 });
            int rockPaint = Terrain.TerrainLayerStacks.EnsurePaintRow(asset, rock, out _);
            byte[] rockStrength = new byte[texels];
            for (int z = 100; z < 111; z++)
            {
                for (int x = 200; x < 211; x++)
                {
                    rockStrength[z * side + x] = 255; // 目標 0 = 「ここは岩にしない」
                }
            }
            asset.SetFieldRowBulks(rockPaint, new AssetBulkData(new byte[texels]), new AssetBulkData(rockStrength));

            int soilPaint = Terrain.TerrainLayerStacks.EnsurePaintRow(asset, soil, out _);
            byte[] soilTarget = new byte[texels], soilStrength = new byte[texels];
            Array.Fill(soilTarget, (byte)100);
            Array.Fill(soilStrength, (byte)255);
            asset.SetFieldRowBulks(soilPaint, new AssetBulkData(soilTarget), new AssetBulkData(soilStrength));
            asset.FieldRows[soilPaint].Visible = false;
            asset.Patches.Add(new TerrainPatch
            {
                Shape = TerrainPatchShape.Circle, CenterX = 64.0f, CenterZ = 64.0f, HalfSizeX = 8.0f, HalfSizeZ = 8.0f,
                Falloff = 0.0f, PaintSlot = 1, PaintValue = 255,
            });

            TerrainEditLayer hidden = asset.AddPaintLayer("hidden")!;
            byte[] hiddenIds = new byte[texels], hiddenWeights = new byte[texels];
            hiddenIds[center] = 7; hiddenWeights[center] = 255;
            asset.EditLayerMaterialIds[0] = new AssetBulkData(hiddenIds);
            asset.EditLayerMaterialWeights[0] = new AssetBulkData(hiddenWeights);
            hidden.MaterialVisible = false;
            asset.AddPaintLayer("shown");
            byte[] shownIds = new byte[texels], shownWeights = new byte[texels];
            shownIds[far] = 9; shownWeights[far] = 255;
            asset.EditLayerMaterialIds[1] = new AssetBulkData(shownIds);
            asset.EditLayerMaterialWeights[1] = new AssetBulkData(shownWeights);

            File.WriteAllBytes(_src, new AssetSerializer(types).Write(asset, AssetId.New(), editorMetadata: null));
            string? fields = Terrain.TerrainFieldPlan.WriteSideInput(_src, table);
            Assert.NotNull(fields);
            Assert.Equal(0, RunTool(exe, "--in", _src, "--fields", fields!, "--out", _cooked));
            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            // 5 ノード × (高さ + ID + Slope + Curvature + Flow + Occlusion + Paint0 + Paint1 + Relief + SunExposure) = 50 + 物理 1。
            Assert.Equal(51, header.BulkChunks.Count);
            const int perNode = 10;
            const int lod0 = 4;
            byte[] rockField = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[lod0 * perNode + 6]);
            Assert.Equal(0, rockField[flat]);                    // 平地 = 0°
            Assert.InRange(rockField[steep], (byte)245, (byte)255); // 45° の斜面 ≈ 1
            Assert.Equal(0, rockField[erased]);                  // 手で消した所 = 0(下の生成は ≈ 1)
            byte[] soilField = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[lod0 * perNode + 7]);
            Assert.Equal(255, soilField[center]); // 暗黙のボリューム
            Assert.Equal(0, soilField[0]);        // 非表示の手描き(100)は入らない
            byte[] ids = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[lod0 * perNode + 1]);
            Assert.Equal(0, ids[center]); // 層 "hidden" のマテリアルは非表示
            Assert.Equal(0, ids[0]);      // 取り込み ID マップ(3)は非表示
            Assert.Equal(9, ids[far]);

            // 計画なし = Field の層を作らない(8 chunk / ノード)。
            Assert.Equal(0, RunTool(exe, "--in", _src, "--out", _cooked));
            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader bare));
            Assert.Equal(41, bare.BulkChunks.Count);
        }

        /// <summary>
        /// スプラインの層束縛(ProceduralLandscape.md §13.2): LayerId で束縛したスプラインはその Splines 層にだけ描かれる。
        /// 層 A(表示)の道は平らに、非表示の層 B に束縛した道は描かれない(束縛を無視すると A にも描かれて平らになる)。
        /// 束縛なしのスプラインは従来どおり全 Splines 層に描かれる。
        /// </summary>
        [Fact]
        public void Cook_WithLayerBoundSplines_DrawsEachSplineOnlyOnItsLayer()
        {
            string? exe = FindTool("Zen-TerrainCooker.exe");
            if (exe == null)
            {
                return;
            }
            const int side = 257;
            byte[] raw = new byte[side * side * 2];
            for (int z = 0; z < side; z++)
            {
                for (int x = 0; x < side; x++)
                {
                    double v = 0.25 + 0.5 * x / 256.0; // 25 + 50 × x / 256
                    ushort u = (ushort)Math.Clamp((int)Math.Round(v * 65535.0), 0, 65535);
                    int i = (z * side + x) * 2;
                    raw[i] = (byte)(u & 0xFF);
                    raw[i + 1] = (byte)(u >> 8);
                }
            }
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16, SourceWidth = side, SourceHeight = side, HeightScale = 100.0f, SourceFile = new AssetBulkData(raw),
            };
            TerrainEditLayer a = asset.AddGeneratedLayer(TerrainEditLayerKind.Splines, "A")!;
            TerrainEditLayer b = asset.AddGeneratedLayer(TerrainEditLayerKind.Splines, "B")!;
            b.Visible = false;
            TerrainSpline Road(float x, float height, Guid layer)
            {
                var road = new TerrainSpline { Kind = TerrainSplineKind.Road, LayerId = layer, Tag = "spline:1/1" };
                road.Points.Add(new TerrainSplinePoint { X = x, Z = -4.0f, HalfWidth = 4.0f, Height = height, Shoulder = 2.0f });
                road.Points.Add(new TerrainSplinePoint { X = x, Z = 132.0f, HalfWidth = 4.0f, Height = height, Shoulder = 2.0f });
                return road;
            }
            asset.Splines.Add(Road(96.0f, 40.0f, a.Id));   // 層 A(表示)→ 平ら
            asset.Splines.Add(Road(32.0f, 60.0f, b.Id));   // 層 B(非表示)→ 描かれない
            asset.Splines.Add(Road(64.0f, 45.0f, Guid.Empty)); // 束縛なし → 全 Splines 層(A で平らになる)

            AssetId id = AssetId.New();
            File.WriteAllBytes(_src, new AssetSerializer(types).Write(asset, id, editorMetadata: null));
            Assert.Equal(0, RunTool(exe, "--in", _src, "--out", _cooked));
            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            byte[] physics = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[header.BulkChunks.Count - 1]);
            Assert.Equal(side * side * 4, physics.Length);
            float HeightAt(int x, int z) => BitConverter.ToSingle(physics, (z * side + x) * 4);
            Assert.Equal(40.0f, HeightAt(192, 128), 1);  // A の道(x = 96 m = テクセル 192)
            Assert.Equal(45.0f, HeightAt(128, 128), 1);  // 束縛なしの道(x = 64 m)
            Assert.InRange(HeightAt(64, 128), 37.4f, 37.6f); // B の道(x = 32 m)は描かれない = 斜面のまま 25 + 50 × 64/256 = 37.5
        }

        /// <summary>
        /// 地形に沿うスプライン(§13.8): FollowTerrain の点の Height はオフセットで、cooker がその場所の高さを足す。
        /// 斜面(25 + 50 x/256)に X 方向の川(depth −2)を通すと、中心線は斜面の高さ − 2 で斜面に沿い(横に均すだけ)、帯の外は不変。
        /// </summary>
        [Fact]
        public void Cook_WithFollowTerrainSpline_CarvesRelativeToLocalHeight()
        {
            string? exe = FindTool("Zen-TerrainCooker.exe");
            if (exe == null)
            {
                return;
            }
            const int side = 257;
            byte[] raw = new byte[side * side * 2];
            for (int z = 0; z < side; z++)
            {
                for (int x = 0; x < side; x++)
                {
                    double v = 0.25 + 0.5 * x / 256.0;
                    ushort u = (ushort)Math.Clamp((int)Math.Round(v * 65535.0), 0, 65535);
                    int i = (z * side + x) * 2;
                    raw[i] = (byte)(u & 0xFF);
                    raw[i + 1] = (byte)(u >> 8);
                }
            }
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16, SourceWidth = side, SourceHeight = side, HeightScale = 100.0f, SourceFile = new AssetBulkData(raw),
            };
            TerrainEditLayer layer = asset.AddGeneratedLayer(TerrainEditLayerKind.Splines, "River")!;
            var river = new TerrainSpline { Kind = TerrainSplineKind.Water, Blend = TerrainPatchBlend.Min, FollowTerrain = true, LayerId = layer.Id };
            for (int k = 0; k <= 8; k++)
            {
                river.Points.Add(new TerrainSplinePoint { X = k * 16.0f, Z = 64.0f, HalfWidth = 3.0f, Height = -2.0f, Shoulder = 2.0f, EmbankmentDrop = 2.0f });
            }
            asset.Splines.Add(river);

            AssetId id = AssetId.New();
            File.WriteAllBytes(_src, new AssetSerializer(types).Write(asset, id, editorMetadata: null));
            Assert.Equal(0, RunTool(exe, "--in", _src, "--out", _cooked));
            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            byte[] physics = AssetFile.ReadBulkChunk(_cooked, header.BulkChunks[header.BulkChunks.Count - 1]);
            float HeightAt(int x, int z) => BitConverter.ToSingle(physics, (z * side + x) * 4);
            // 中心線(z = 64 m = テクセル 128): 斜面の高さ − 2 = 25 + 50 x/256 − 2。
            Assert.Equal(25.0f + 50.0f * 64 / 256 - 2.0f, HeightAt(64, 128), 1);
            Assert.Equal(25.0f + 50.0f * 192 / 256 - 2.0f, HeightAt(192, 128), 1);
            // 帯の外(z = 64 ± 10 m)は不変。
            Assert.InRange(HeightAt(128, 128 + 20), 49.9f, 50.1f);
            Assert.InRange(HeightAt(128, 128 - 20), 49.9f, 50.1f);
        }

        /// <summary>8bit グレー PNG(フィルタ 0・単一 IDAT・CRC あり)。</summary>
        private static byte[] MakeGray8Png(byte[] gray, int width, int height)
        {
            var raw = new List<byte>(height * (width + 1));
            for (int y = 0; y < height; y++)
            {
                raw.Add(0);
                for (int x = 0; x < width; x++) raw.Add(gray[y * width + x]);
            }
            using var deflated = new MemoryStream();
            using (var zlib = new ZLibStream(deflated, CompressionLevel.Fastest, leaveOpen: true))
            {
                zlib.Write(raw.ToArray(), 0, raw.Count);
            }
            var png = new List<byte> { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
            var ihdr = new List<byte>();
            ihdr.AddRange(BigEndian(width)); ihdr.AddRange(BigEndian(height));
            ihdr.Add(8); ihdr.Add(0); ihdr.AddRange(new byte[] { 0, 0, 0 });
            png.AddRange(Chunk("IHDR", ihdr.ToArray()));
            png.AddRange(Chunk("IDAT", deflated.ToArray()));
            png.AddRange(Chunk("IEND", Array.Empty<byte>()));
            return png.ToArray();
        }

        private static byte[] Chunk(string type, byte[] data)
        {
            var chunk = new List<byte>();
            chunk.AddRange(BigEndian(data.Length));
            var crcInput = new List<byte>();
            foreach (char c in type) { crcInput.Add((byte)c); }
            crcInput.AddRange(data);
            chunk.AddRange(crcInput);
            chunk.AddRange(BigEndian((int)Crc32(crcInput.ToArray())));
            return chunk.ToArray();
        }

        private static uint Crc32(byte[] bytes)
        {
            uint crc = 0xFFFFFFFFu;
            foreach (byte b in bytes)
            {
                crc ^= b;
                for (int k = 0; k < 8; k++) crc = (crc & 1) != 0 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
            }
            return ~crc;
        }

        private static byte[] BigEndian(int value) =>
            new[] { (byte)(value >> 24), (byte)(value >> 16), (byte)(value >> 8), (byte)value };

        private static int RunTool(string exe, params string[] args)
        {
            var psi = new ProcessStartInfo(exe) { UseShellExecute = false, CreateNoWindow = true };
            foreach (string a in args) { psi.ArgumentList.Add(a); }
            using Process? p = Process.Start(psi);
            Assert.NotNull(p);
            Assert.True(p!.WaitForExit(120_000), "terraincook did not exit in time");
            return p.ExitCode;
        }

        private static string? FindTool(string fileName)
        {
            string? env = Environment.GetEnvironmentVariable("ZEN_ENGINE_TOOLS_DIR");
            if (!string.IsNullOrEmpty(env) && File.Exists(Path.Combine(env, fileName)))
            {
                return Path.Combine(env, fileName);
            }
            for (DirectoryInfo? dir = new(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string candidate = Path.Combine(dir.FullName, "binaries", "tools", fileName);
                if (File.Exists(candidate)) { return candidate; }
            }
            return null;
        }

        public void Dispose()
        {
            try { File.Delete(_src); } catch { }
            try { File.Delete(_cooked); } catch { }
        }
    }
}
