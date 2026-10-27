using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations.Hosting;
using ZenEditor.UndoRedo;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Primitives;
using ZenEditor.Terrain;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 地形 op 群(ProceduralLandscape.md §13.12)の headless ハンドラ: terrain.attributes(表の編集と検証)/ terrain.paint(定数・画像・
    /// 矩形・mode・Vector2 の成分)/ terrain.layers(一覧・追加・設定・削除)/ terrain.sample(cook して高さと属性を読む。DLL 無しは skip)。
    /// AI が「変えた → 確かめる」を op だけで完結できるかの門。
    /// </summary>
    [Collection("TerrainAttributes")] // プロジェクトの属性表(グローバル)を差し替えるテストと直列化
    public sealed class TerrainOperationsTests : IDisposable
    {
        private const int Side = 257; // 1 セクタ
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenTerrainOps_" + Guid.NewGuid().ToString("N"));
        private readonly IContentMount _mount;
        private readonly AssetSerializer _serializer;
        private readonly ContentDatabase _content;
        private readonly SingleThreadSynchronizationContext _ui = new("TerrainOpsTestMain"); // メインスレッド役(Undo の履歴の持ち主)
        private AssetEditing _editing = null!;
        private readonly OperationContext _context = new(CancellationToken.None);
        private const string AssetPath = "/Game/T_Ops.znasset";

        public TerrainOperationsTests()
        {
            Directory.CreateDirectory(_dir);
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
            _content = new ContentDatabase(_mount, new ManagedDirectoryEnumerator(), sync: null);
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            _serializer = new AssetSerializer(types);
            byte[] raw = new byte[Side * Side * 2];
            for (int i = 0; i < Side * Side; i++)
            {
                raw[i * 2] = 0x00; raw[i * 2 + 1] = 0x40; // 0.25 → 0.25 × 50 − 10 = 2.5 m
            }
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16,
                SourceWidth = Side,
                SourceHeight = Side,
                HeightScale = 50.0f,
                HeightOffset = -10.0f,
                SourceFile = new AssetBulkData(raw),
            };
            asset.AddPaintLayer("Sculpt");
            File.WriteAllBytes(Path.Combine(_dir, "T_Ops.znasset"), _serializer.Write(asset, AssetId.New(), editorMetadata: null));
            _content.ScanAsync().GetAwaiter().GetResult();
            // AssetManager と Undo の履歴はメインスレッド役の持ち物(zen.exe の MainThreadInvoker と同じ)。
            OnUi(() =>
            {
                var sessions = new AssetSessionRegistry();
                var assets = new AssetManager(_serializer, _content, _mount, _content, sessions);
                _editing = new AssetEditing(_mount, assets, new AssetEditGuard(assets, sessions, new AssetEditLocks()),
                    new AssetEditCommitter(assets, sessions, new UndoRedoHistory(), Array.Empty<IAssetEditObserver>()), new OperationHostName(OperationHosts.Headless));
                return Task.CompletedTask;
            }).GetAwaiter().GetResult();
            TerrainAttributes.Override(new TerrainAttributeTable
            {
                Attributes =
                {
                    new TerrainAttribute { Name = "Density", Slot = 0 },
                    new TerrainAttribute { Name = "Ecotope", Kind = TerrainAttributeKind.Id, Slot = 1 },
                    new TerrainAttribute { Name = "Flow", Kind = TerrainAttributeKind.Vector2, Slot = 2, Default = 128 },
                },
            });
        }

        private Task OnUi(Func<Task> body) => _ui.Run(async () => { await body(); return true; });

        private TerrainAsset Reload() => (TerrainAsset)_serializer.Read(Path.Combine(_dir, "T_Ops.znasset"))!;

        [Fact]
        public void Catalog_ExposesTerrainOperations()
        {
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationAttribute).Assembly);
            foreach (string name in new[] { "terrain.attributes", "terrain.biomes", "terrain.paint", "terrain.layers", "terrain.sample", "terrain.spline", "terrain.volume", "foliage.layer" })
            {
                Assert.True(catalog.TryGet(name, out _), name);
            }
            Assert.True(catalog.TryGet("terrain.paint", out OperationDescriptor paint) && paint.EditorOwnsWrites);
            Assert.True(catalog.TryGet("terrain.spline", out OperationDescriptor spline) && spline.Target == OperationTarget.Editor);
            Assert.True(catalog.TryGet("terrain.field-rows", out OperationDescriptor fieldRows) && !fieldRows.ReadOnly);
        }

        /// <summary>
        /// Field の値(手描きの行だけのとき)= 既定値 × (1 − 強さ) + 目標 × 強さ(Docs/Design/TerrainFields.md §3.2)。
        /// 成分 c の面。行が無ければ既定値。
        /// </summary>
        private static byte[] Evaluated(TerrainAsset asset, string attribute, int component = 0)
        {
            TerrainAttribute a = TerrainAttributes.Current.Find(attribute)!;
            int texels = asset.SourceWidth * asset.SourceHeight;
            var result = new byte[texels];
            Array.Fill(result, (byte)a.Default);
            int index = TerrainLayerStacks.PaintRowIndex(asset, a.Id);
            if (index < 0)
            {
                return result;
            }
            (AssetBulkData? target, AssetBulkData? strength) = asset.FieldRowBulks(index);
            byte[] t = target!.Load(), st = strength!.Load();
            for (int i = 0; i < texels; i++)
            {
                result[i] = (byte)((a.Default * (255 - st[i]) + t[component * texels + i] * st[i] + 127) / 255);
            }
            return result;
        }

        [Fact]
        public Task Paint_SetClearRectAndVector2Component() => OnUi(async () =>
        {
            var handler = new TerrainPaintHandler(_editing);
            TerrainPaintResponse r = await handler.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Density", Value = 0.5 }, _context);
            Assert.Equal(0, r.Slot);
            Assert.Equal(Side * Side, r.Touched);
            Assert.True(r.Saved);
            byte[] density = Evaluated(Reload(), "Density");
            Assert.Equal(128, density[0]);
            Assert.Equal(128, density[Side * Side - 1]);

            // set + rect: 矩形の中だけ 0.75 で上書き。
            r = await handler.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Density", Value = 0.75, Rect = new[] { 10, 20, 30, 40 } }, _context);
            Assert.Equal(20 * 20, r.Touched);
            density = Evaluated(Reload(), "Density");
            Assert.Equal(191, density[20 * Side + 10]);
            Assert.Equal(128, density[20 * Side + 9]);
            Assert.Equal(128, density[40 * Side + 10]);

            // clear = 手の修正をやめる(強さ 0)= 下の結果(ここでは既定値 0)に戻る。
            r = await handler.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Density", Mode = "clear", Rect = new[] { 10, 20, 30, 40 } }, _context);
            Assert.Equal(20 * 20, r.Touched);
            density = Evaluated(Reload(), "Density");
            Assert.Equal(0, density[20 * Side + 10]);
            Assert.Equal(128, density[20 * Side + 9]);
            Assert.Single(Reload().FieldRows); // 書き込み先は同じ 1 行

            // 旧来の add / max などは無い(手描きは上書き。§3.3)。
            OperationException mode = await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Density", Value = 0.25, Mode = "add" }, _context));
            Assert.Contains("mode", mode.Message);

            // Vector2 の y 成分 = slot 3。描いていない所は既定 128。
            r = await handler.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Flow", Component = "y", Value = 1.0, Rect = new[] { 0, 0, 4, 4 } }, _context);
            Assert.Equal(3, r.Slot);
            byte[] flowY = Evaluated(Reload(), "Flow", component: 1);
            Assert.Equal(255, flowY[0]);
            Assert.Equal(128, flowY[10 * Side + 10]);
            Assert.Equal(128, Evaluated(Reload(), "Flow", component: 0)[0]); // 書かない x 成分は既定値のまま(強さは成分で共有)

            // 無い属性はエラー(ヒント付き)。
            OperationException ex = await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Nope", Value = 1.0 }, _context));
            Assert.Contains("attribute", ex.Message);
        });

        /// <summary>terrain.field-rows(TerrainFields.md §3): 参照 / 手描きの行を足し、範囲を変え、並べ替え、消す。Vector2 への参照・無い行はエラー。</summary>
        [Fact]
        public Task FieldRows_AddReferenceSetMoveRemove() => OnUi(async () =>
        {
            var handler = new TerrainFieldRowsHandler(_editing);
            TerrainFieldRowsResponse r = await handler.HandleAsync(new TerrainFieldRowsRequest { AssetPath = AssetPath, Attribute = "Density", AddReference = "Slope" }, _context);
            Assert.True(r.Saved);
            TerrainFieldRowDto reference = Assert.Single(r.Rows);
            Assert.Equal(("Density", "Reference", "Slope", 30.0, 45.0), (reference.Field, reference.Kind, reference.Source, reference.InMin, reference.InMax));

            r = await handler.HandleAsync(new TerrainFieldRowsRequest { AssetPath = AssetPath, Attribute = "Density", AddPaint = true }, _context);
            Assert.Equal(new[] { "Reference", "Paint" }, r.Rows.Select(x => x.Kind));
            r = await handler.HandleAsync(new TerrainFieldRowsRequest { AssetPath = AssetPath, Set = reference.Id, InMin = 20, OutMin = 1, OutMax = 0 }, _context);
            TerrainFieldRow saved = Reload().FieldRows[0];
            Assert.Equal((20.0f, 45.0f, 1.0f, 0.0f), (saved.InMin, saved.InMax, saved.OutMin, saved.OutMax));

            r = await handler.HandleAsync(new TerrainFieldRowsRequest { AssetPath = AssetPath, Attribute = "Density", MoveUp = reference.Id }, _context);
            Assert.Equal(new[] { "Paint", "Reference" }, r.Rows.Select(x => x.Kind)); // 参照が上 = 後に適用
            r = await handler.HandleAsync(new TerrainFieldRowsRequest { AssetPath = AssetPath, Attribute = "Density", Remove = "手描き" }, _context);
            Assert.Single(r.Rows);
            Assert.Single(Reload().FieldRows);

            await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new TerrainFieldRowsRequest { AssetPath = AssetPath, Attribute = "Flow", AddReference = "Slope" }, _context));
            await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new TerrainFieldRowsRequest { AssetPath = AssetPath, Attribute = "Density", AddReference = "Nope" }, _context));
            await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new TerrainFieldRowsRequest { AssetPath = AssetPath, Remove = "nope" }, _context));
        });

        // バイオーム表(§5.1): 名前付きの空間の意味を Id 属性に ID で塗る。植生セットは名前で指す。
        [Fact]
        public Task Biomes_EditTable_AndPaintByName() => OnUi(async () =>
        {
            TerrainBiomes.Override(new TerrainBiomeTable());
            var biomes = new TerrainBiomesHandler();
            TerrainBiomesResponse set = await biomes.HandleAsync(new TerrainBiomesRequest { Attribute = "Ecotope", Add = "Forest", Color = "#3E7A3A" }, _context);
            Assert.True(set.Changed);
            Assert.Equal(11, set.StorageLayer); // Ecotope = slot 1 = Paint1 = GPU 行 11
            Assert.Equal(1, Assert.Single(set.Biomes).Id); // 空いている最小 ID
            TerrainBiomesResponse wet = await biomes.HandleAsync(new TerrainBiomesRequest { Add = "Wetland", Id = 7 }, _context);
            Assert.Equal(2, wet.Biomes.Count);
            Assert.Equal(new BiomeBinding(11, 7), TerrainBiomes.Current.Resolve("Wetland", TerrainAttributes.Current));
            Assert.Equal(BiomeBinding.Any, TerrainBiomes.Current.Resolve("", TerrainAttributes.Current));

            // 検証: ID の重複 / Weight 型の属性には入れない / 無い名前の削除
            await Assert.ThrowsAsync<OperationException>(() => biomes.HandleAsync(new TerrainBiomesRequest { Add = "Meadow", Id = 7 }, _context));
            await Assert.ThrowsAsync<OperationException>(() => biomes.HandleAsync(new TerrainBiomesRequest { Attribute = "Density" }, _context));
            await Assert.ThrowsAsync<OperationException>(() => biomes.HandleAsync(new TerrainBiomesRequest { Remove = "Nope" }, _context));
            Assert.Equal(2, TerrainBiomes.Current.Biomes.Count); // 失敗した編集は表を変えない

            // 塗り: --biome = その ID を格納属性へ(値の指定は不要)。格納属性以外を指したらエラー。
            var paint = new TerrainPaintHandler(_editing);
            await paint.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Ecotope", Biome = "Wetland", Rect = new[] { 0, 0, 64, 64 } }, _context);
            byte[] ids = Evaluated(Reload(), "Ecotope");
            Assert.Equal(7, ids[10 * Side + 10]);
            Assert.Equal(0, ids[100 * Side + 100]);
            await Assert.ThrowsAsync<OperationException>(() =>
                paint.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Density", Biome = "Wetland" }, _context));
            await Assert.ThrowsAsync<OperationException>(() =>
                paint.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Ecotope", Biome = "Nope" }, _context));
        });

        [Fact]
        public Task Paint_FromImage_StretchesToTerrainGrid() => OnUi(async () =>
        {
            // 2×2 のグレー画像(左上 255 / 右上 0 / 左下 0 / 右下 255)→ 257² へ最近傍で引き伸ばす。
            byte[] gray = { 255, 0, 0, 255 };
            string png = Path.Combine(_dir, "mask.png");
            File.WriteAllBytes(png, MakeGray8Png(gray, 2, 2));
            var handler = new TerrainPaintHandler(_editing);
            TerrainPaintResponse r = await handler.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Ecotope", Image = png }, _context);
            Assert.Equal(1, r.Slot);
            byte[] ids = Evaluated(Reload(), "Ecotope");
            Assert.Equal(255, ids[10 * Side + 10]);            // 左上
            Assert.Equal(0, ids[10 * Side + 200]);             // 右上
            Assert.Equal(255, ids[200 * Side + 200]);          // 右下
        });

        [Fact]
        public Task Layers_ListAddSetRemove() => OnUi(async () =>
        {
            var handler = new TerrainLayersHandler(_editing);
            TerrainLayersResponse list = await handler.HandleAsync(new TerrainLayersRequest { AssetPath = AssetPath }, _context);
            Assert.Single(list.Layers);
            Assert.Equal("Sculpt", list.Layers[0].Name);
            Assert.Empty(list.Changed);

            TerrainLayersResponse added = await handler.HandleAsync(new TerrainLayersRequest { AssetPath = AssetPath, AddPaint = "Detail" }, _context);
            Assert.Equal(2, added.Layers.Count);
            Assert.True(added.Saved);
            TerrainLayersResponse set = await handler.HandleAsync(new TerrainLayersRequest { AssetPath = AssetPath, Set = "Detail", Visible = false, Alpha = 0.5, Rename = "Detail2" }, _context);
            Assert.Contains("Detail.Visible", set.Changed);
            Assert.Contains("Detail.Name", set.Changed);
            TerrainAsset reloaded = Reload();
            Assert.False(reloaded.EditLayers[1].Visible);
            Assert.Equal(0.5f, reloaded.EditLayers[1].HeightAlpha);
            Assert.Equal("Detail2", reloaded.EditLayers[1].Name);
            TerrainLayersResponse removed = await handler.HandleAsync(new TerrainLayersRequest { AssetPath = AssetPath, Remove = "Detail2" }, _context);
            Assert.Single(removed.Layers);
            OperationException ex = await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new TerrainLayersRequest { AssetPath = AssetPath, Set = "Missing", Visible = true }, _context));
            Assert.Contains("not found", ex.Message);
        });

        [Fact]
        public void Attributes_EditValidatesAndReturnsTable()
        {
            var handler = new TerrainAttributesHandler();
            TerrainAttributesResponse list = handler.HandleAsync(new TerrainAttributesRequest(), _context).GetAwaiter().GetResult();
            Assert.Equal(3, list.Attributes.Count);
            Assert.False(list.Changed);
            // 重なり(slot 2 は Flow が 2 つ使う)は検証で落ちる = 保存されない。
            OperationException ex = Assert.Throws<OperationException>(() =>
                handler.HandleAsync(new TerrainAttributesRequest { Add = "Wear", Slot = 3 }, _context).GetAwaiter().GetResult());
            Assert.Contains("invalid", ex.Message);
            Assert.Equal(3, TerrainAttributes.Current.Attributes.Count);
            // 上書き(Flow を消して Wear を 2 へ)。
            TerrainAttributesResponse edited = handler.HandleAsync(new TerrainAttributesRequest { Remove = "Flow" }, _context).GetAwaiter().GetResult();
            Assert.Equal(2, edited.Attributes.Count);
            edited = handler.HandleAsync(new TerrainAttributesRequest { Add = "Wear", Slot = 2, Kind = "Weight" }, _context).GetAwaiter().GetResult();
            Assert.Contains(edited.Attributes, a => a.Name == "Wear" && a.Slot == 2);
        }

        [Fact]
        public Task Sample_ReadsCookedHeightAndAttributes() => OnUi(async () =>
        {
            if (!TerrainCookInProcess.IsAvailable(out _))
            {
                return;
            }
            var paint = new TerrainPaintHandler(_editing);
            await paint.HandleAsync(new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Density", Value = 1.0, Rect = new[] { 0, 0, 100, 100 } }, _context);
            var handler = new TerrainSampleHandler(_mount, _serializer);
            TerrainSampleResponse r = await handler.HandleAsync(new TerrainSampleRequest { AssetPath = AssetPath, Points = new[] { new[] { 10.0, 10.0 }, new[] { 120.0, 120.0 }, new[] { -5.0, 3.0 } }, Translation = new[] { 0.0, 7.0, 0.0 } }, _context);
            Assert.Equal(3, r.Samples.Count);
            Assert.NotNull(r.Samples[0].Height);
            Assert.InRange(r.Samples[0].Height!.Value, 2.5 + 7 - 0.01, 2.5 + 7 + 0.01); // 平坦 2.5 m + translation.y
            Assert.Equal(255, r.Samples[0].Attributes["Density"]);
            Assert.Equal(0, r.Samples[1].Attributes["Density"]);
            Assert.Equal(128, r.Samples[1].Attributes["Flow.x"]);   // 未確保 = 既定値
            Assert.Null(r.Samples[2].Height);                        // 範囲外
        });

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

        public void Dispose()
        {
            _ui.Dispose();
            _content.Dispose();
            TerrainAttributes.Override(null);
            TerrainBiomes.Override(null);
            try { Directory.Delete(_dir, recursive: true); } catch { }
        }
    }
}
