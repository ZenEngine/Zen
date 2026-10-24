using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Sequence;
using ZenEditor.Sequence.Cook;

namespace ZenEditor.Tests
{
    /// <summary>
    /// SequenceAsset(編集表現)の往復と cook: ZTFS で全トラック種が保存・復元されること、cook が平坦な SequenceProduct
    /// (ZPRB)を書き、schema.json のレイアウトで読み戻せること(バインディング→slot・名前→FNV-1a・キー正規化・重なり詰め・Import)。
    /// </summary>
    public class SequenceAssetTests
    {
        private static AssetSerializer MakeSerializer(out AssetTypeRegistry types)
        {
            types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(SequenceAsset), DisplayName = "Sequence" });
            return new AssetSerializer(types);
        }

        internal static SequenceAsset MakeSample(out SequenceBinding hero, out SequenceBinding cam)
        {
            var asset = new SequenceAsset { RateNumerator = 30, RateDenominator = 1, Duration = 120 };
            hero = new SequenceBinding { Id = Guid.NewGuid(), Kind = SequenceBindingKind.Possessable, BindingGuid = Guid.NewGuid(), EntityHint = 7, Name = "Hero" };
            cam = new SequenceBinding { Id = Guid.NewGuid(), Kind = SequenceBindingKind.Possessable, BindingGuid = Guid.NewGuid(), Name = "Cam" };
            var spawn = new SequenceBinding { Id = Guid.NewGuid(), Kind = SequenceBindingKind.Spawnable, Name = "Fx", Prefab = new AssetId(11, 22) };
            asset.Bindings.AddRange(new[] { hero, cam, spawn });
            asset.CameraCuts.Add(new SequenceCameraCut { Start = 0, End = 60, Binding = cam.Id });
            asset.CameraCuts.Add(new SequenceCameraCut { Start = 50, End = 120, Binding = cam.Id }); // 重なり → 60 へ詰められる
            var transform = new SequenceTransformTrack { Binding = hero.Id };
            transform.EnsureChannels();
            transform.Channels[0].Keys.Add(new SequenceKey { Tick = 30, Value = 1, Interpolation = SequenceInterpolation.Linear });
            transform.Channels[0].Keys.Add(new SequenceKey { Tick = 0, Value = 0 });
            transform.Channels[0].Keys.Add(new SequenceKey { Tick = 30, Value = 2 }); // 同時刻 → 後勝ち
            asset.TransformTracks.Add(transform);
            var prop = new SequencePropertyTrack { Binding = hero.Id, ComponentType = "PointLightComponent", Field = "_intensity", Kind = SequenceValueKind.Float };
            prop.EnsureChannels();
            prop.Channels[0].Keys.Add(new SequenceKey { Tick = 10, Value = 5, InSlope = 1, OutSlope = -1, TangentMode = SequenceTangentMode.Broken });
            prop.Channels[0].PostExtrapolation = SequenceExtrapolation.Cycle;
            asset.PropertyTracks.Add(prop);
            asset.AnimClipTracks.Add(new SequenceAnimClipTrack
            {
                Binding = hero.Id,
                Sections = { new SequenceAnimClipSection { Start = 10, End = 70, Clip = new AssetId(33, 44), ClipStartTick = 5, Rate = 1.5f, Loop = true } },
            });
            asset.EventTracks.Add(new SequenceEventTrack { Binding = Guid.Empty, Keys = { new SequenceEventKey { Tick = 90, Name = "Flash" } } });
            asset.EventTracks.Add(new SequenceEventTrack { Binding = hero.Id, Keys = { new SequenceEventKey { Tick = 20, Name = "Step" } } });
            asset.VisibilityTracks.Add(new SequenceVisibilityTrack { Binding = hero.Id, Sections = { new SequenceVisibilitySection { Start = 0, End = 100 } } });
            return asset;
        }

        [Fact]
        public void Serialize_RoundTrips_AllTrackKinds()
        {
            AssetSerializer serializer = MakeSerializer(out _);
            SequenceAsset asset = MakeSample(out SequenceBinding hero, out _);
            string path = Path.Combine(Path.GetTempPath(), "ZenSeq_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                File.WriteAllBytes(path, serializer.Write(asset, AssetId.New(), editorMetadata: null));
                var loaded = serializer.Read(path) as SequenceAsset;
                Assert.NotNull(loaded);
                Assert.Equal(120, loaded!.Duration);
                Assert.Equal(3, loaded.Bindings.Count);
                Assert.Equal(hero.BindingGuid, loaded.Bindings[0].BindingGuid);
                Assert.Equal(7ul, loaded.Bindings[0].EntityHint);
                Assert.Equal(new AssetId(11, 22), loaded.Bindings[2].Prefab);
                Assert.Equal(2, loaded.CameraCuts.Count);
                Assert.Equal(9, loaded.TransformTracks[0].Channels.Count);
                Assert.Equal(3, loaded.TransformTracks[0].Channels[0].Keys.Count);
                Assert.Equal(SequenceInterpolation.Linear, loaded.TransformTracks[0].Channels[0].Keys[0].Interpolation);
                Assert.Equal("PointLightComponent._intensity", loaded.PropertyTracks[0].Path);
                Assert.Equal(SequenceTangentMode.Broken, loaded.PropertyTracks[0].Channels[0].Keys[0].TangentMode);
                Assert.Equal(SequenceExtrapolation.Cycle, loaded.PropertyTracks[0].Channels[0].PostExtrapolation);
                Assert.Equal(1.5f, loaded.AnimClipTracks[0].Sections[0].Rate);
                Assert.True(loaded.AnimClipTracks[0].Sections[0].Loop);
                Assert.Equal("Flash", loaded.EventTracks[0].Keys[0].Name);
                Assert.Equal(Guid.Empty, loaded.EventTracks[0].Binding);
                Assert.Equal(100, loaded.VisibilityTracks[0].Sections[0].End);
            }
            finally
            {
                if (File.Exists(path)) { File.Delete(path); }
            }
        }

        [Fact]
        public void Fnv1a_MatchesReferenceValues()
        {
            Assert.Equal(2166136261u, SequenceCooker.Fnv1a(string.Empty));
            Assert.Equal(0xE40C292Cu, SequenceCooker.Fnv1a("a")); // FNV-1a 32bit の既知値
        }

        [Fact]
        public void Build_FlattensTracks_ResolvesSlotsAndHashes_NormalizesKeys()
        {
            SequenceAsset asset = MakeSample(out SequenceBinding hero, out SequenceBinding cam);
            var warnings = new List<string>();
            var w = SequenceCooker.Build(asset, warnings, out List<AssetId> imports);

            Assert.Equal(3, w.Bindings.Count);
            Assert.Equal("Hero", w.Bindings[0].Name);
            Assert.Equal((byte)1, w.Bindings[2].Kind);
            Assert.Equal(new AssetId(11, 22), w.Bindings[2].Prefab);

            // カメラカット: cam = slot 1。2 本目は 60 へ詰められる(警告 1 件)。
            Assert.Equal(2, w.CameraCuts.Count);
            Assert.Equal((ushort)1, w.CameraCuts[0].Slot);
            Assert.Equal((60L, 120L), (w.CameraCuts[1].Start, w.CameraCuts[1].End));
            Assert.Contains(warnings, m => m.Contains("重なって"));

            // Transform: 9 カーブ。X は 2 キー(0, 30。同時刻は後勝ち = 値 2)。
            Assert.Single(w.TransformTracks);
            Assert.Equal((ushort)0, w.TransformTracks[0].Slot);
            uint cs = w.TransformTracks[0].CurveStart;
            Assert.Equal(2u, w.Curves[(int)cs].KeyCount);
            Assert.Equal(0L, w.Keys[(int)w.Curves[(int)cs].KeyStart].Tick);
            Assert.Equal(2f, w.Keys[(int)w.Curves[(int)cs].KeyStart + 1].Value);
            Assert.Equal(9 + 1, w.Curves.Count);

            // Property: 名前 → FNV-1a、kind、経路文字列。
            var p = w.PropertyTracks[0];
            Assert.Equal(SequenceCooker.Fnv1a("PointLightComponent"), p.ComponentTypeId);
            Assert.Equal(SequenceCooker.Fnv1a("_intensity"), p.FieldId);
            Assert.Equal((byte)SequenceValueKind.Float, p.ValueKind);
            Assert.Equal(1u, p.CurveCount);
            Assert.Equal("PointLightComponent._intensity", p.Path);
            Assert.Equal((byte)SequenceExtrapolation.Cycle, w.Curves[(int)p.CurveStart].PostExtrapolation);
            Assert.Equal(1f, w.Keys[(int)w.Curves[(int)p.CurveStart].KeyStart].TanIn);

            // AnimClip / Event(tick 昇順・シーケンス全体は slot 0xFFFF)/ Visibility
            Assert.Single(w.AnimClipSections);
            Assert.Equal(new AssetId(33, 44), w.AnimClipSections[0].Clip);
            Assert.Equal((byte)1, w.AnimClipSections[0].Loop);
            Assert.Equal(new long[] { 20, 90 }, w.Events.Select(e => e.Tick));
            Assert.Equal((ushort)0, w.Events[0].Slot);
            Assert.Equal(SequenceCooker.NoSlot, w.Events[1].Slot);
            Assert.Equal(SequenceCooker.Fnv1a("Flash"), w.Events[1].NameHash);
            Assert.Single(w.VisibilitySections);

            // 書き込み先マニフェスト: field / transform / visibility / animation / camera
            Assert.Contains(w.WriteTargets, t => t.Kind == 0 && t.FieldId == p.FieldId && t.Slot == 0);
            Assert.Contains(w.WriteTargets, t => t.Kind == 1 && t.Slot == 0);
            Assert.Contains(w.WriteTargets, t => t.Kind == 2 && t.Slot == 0);
            Assert.Contains(w.WriteTargets, t => t.Kind == 3 && t.Slot == 0);
            Assert.Contains(w.WriteTargets, t => t.Kind == 4);

            // Import: Prefab + Clip
            Assert.Contains(new AssetId(11, 22), imports);
            Assert.Contains(new AssetId(33, 44), imports);
        }

        [Fact]
        public void Build_DropsTracksWithUnknownBinding_WithWarning()
        {
            var asset = new SequenceAsset();
            asset.TransformTracks.Add(new SequenceTransformTrack { Binding = Guid.NewGuid() });
            var warnings = new List<string>();
            var w = SequenceCooker.Build(asset, warnings, out _);
            Assert.Empty(w.TransformTracks);
            Assert.Contains(warnings, m => m.Contains("存在しないバインディング"));
        }

        [Fact]
        public void Cook_WritesProductEnvelope_ReadableByLayout()
        {
            AssetSerializer serializer = MakeSerializer(out AssetTypeRegistry types);
            SequenceAsset asset = MakeSample(out _, out _);
            AssetId id = AssetId.New();
            string src = Path.Combine(Path.GetTempPath(), "ZenSeqSrc_" + Guid.NewGuid().ToString("N") + ".znasset");
            string dst = Path.Combine(Path.GetTempPath(), "ZenSeqCooked_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                File.WriteAllBytes(src, serializer.Write(asset, id, editorMetadata: null));
                var cooker = new SequenceCooker(types);
                AssetCookResult result = cooker.Cook(new AssetCookContext { AssetFilePath = src, OutputPath = dst });
                Assert.True(result.Success, string.Join("\n", result.Errors));

                Assert.True(AssetFile.TryReadHeader(dst, out AssetFileHeader header));
                Assert.True(header.IsProduct);
                Assert.Equal(id, header.AssetId);
                Assert.Equal(AssetTypeId.Hash("Zen.Sequence"), header.AssetTypeId);
                Assert.Equal(ZenEditor.Generated.Cpp.SequenceProductWriter.ProductVersion, header.SchemaVersion);
                Assert.Equal(2, header.Imports.Count);

                // payload を schema.json(HeaderTool 出力 = レイアウトの単一真実)で読み戻す。
                byte[] payload = AssetFile.ReadPayload(dst, header);
                Assert.Equal(0x42525A50u, BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(0, 4)));
                Assert.Equal(ZenEditor.Generated.Cpp.SequenceProductWriter.ProductVersion, BinaryPrimitives.ReadUInt32LittleEndian(payload.AsSpan(4, 4)));
                ProductLayout layout = ProductLayout.Load("zen::SequenceProduct");
                if (layout.IsAvailable)
                {
                    Assert.Equal(30u, layout.ReadU32(payload, "rateNumerator"));
                    Assert.Equal(120L, layout.ReadI64(payload, "duration"));
                    Assert.Equal(3u, layout.SpanCount(payload, "bindings"));
                    Assert.Equal(2u, layout.SpanCount(payload, "cameraCuts"));
                    Assert.Equal(10u, layout.SpanCount(payload, "curves"));
                    Assert.Equal(2u, layout.SpanCount(payload, "events"));
                }
            }
            finally
            {
                if (File.Exists(src)) { File.Delete(src); }
                if (File.Exists(dst)) { File.Delete(dst); }
            }
        }

        /// <summary>schema.json の product レイアウト(root のフィールド offset)で ZPRB を読む最小リーダ。</summary>
        internal sealed class ProductLayout
        {
            private readonly Dictionary<string, int> _offsets = new();

            public bool IsAvailable => _offsets.Count > 0;

            public static ProductLayout Load(string productName)
            {
                var layout = new ProductLayout();
                string? dir = AppContext.BaseDirectory;
                string? schema = null;
                while (dir != null)
                {
                    string candidate = Path.Combine(dir, "Engine", "Intermediate", "Generated", "Schema", "Engine.schema.json");
                    if (File.Exists(candidate)) { schema = candidate; break; }
                    dir = Path.GetDirectoryName(dir);
                }
                if (schema == null) { return layout; }
                using JsonDocument doc = JsonDocument.Parse(File.ReadAllText(schema));
                foreach (JsonElement p in doc.RootElement.GetProperty("products").EnumerateArray())
                {
                    if (p.GetProperty("name").GetString() != productName) { continue; }
                    foreach (JsonElement f in p.GetProperty("fields").EnumerateArray())
                    {
                        layout._offsets[f.GetProperty("name").GetString()!] = f.GetProperty("offset").GetInt32();
                    }
                }
                return layout;
            }

            private int Root(string field) => 16 + _offsets[field];
            public uint ReadU32(byte[] blob, string field) => BinaryPrimitives.ReadUInt32LittleEndian(blob.AsSpan(Root(field), 4));
            public long ReadI64(byte[] blob, string field) => BinaryPrimitives.ReadInt64LittleEndian(blob.AsSpan(Root(field), 8));
            public uint SpanCount(byte[] blob, string field) => BinaryPrimitives.ReadUInt32LittleEndian(blob.AsSpan(Root(field) + 4, 4));
        }
    }
}
