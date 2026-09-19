using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Controls.Tracks;
using ZenEditor.Reflection;
using ZenEditor.Sequence;
using ZenEditor.Sequence.Cook;
using ZenEditor.SequenceEditor.Document;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Property トラックの名前解決: alias(旧名)→ 現行名への書き換え、欠落(コンポーネント / フィールド)、型不一致。
    /// 純関数 SequencePropertyResolver と、それを共有する cook(警告・脱落・現行名でのハッシュ)とドキュメント(行の状態・付け替え)。
    /// </summary>
    public class SequencePropertyResolverTests
    {
        /// <summary>LightComponent { _intensity: float(旧名 _brightness), _castShadows: bool, _color: LinearColor(旧 float) }</summary>
        private static TypeRegistry MakeSchema()
        {
            var light = new ZnClass
            {
                Id = "LightComponent",
                Name = "LightComponent",
                Fields = new[]
                {
                    new Property { Name = "_intensity", Type = new ZnTypeRef { Kind = TypeKind.Float }, Aliases = new[] { "_brightness" } },
                    new Property { Name = "_castShadows", Type = new ZnTypeRef { Kind = TypeKind.Bool } },
                    new Property { Name = "_color", Type = ZnTypeRef.Struct("LinearColor") },
                    new Property { Name = "_mesh", Type = ZnTypeRef.ResourceRef(new AssetTypeId(1)) },
                },
            };
            return new TypeRegistry("test", new ZnType[] { light });
        }

        [Fact]
        public void Resolve_Ok_Renamed_Missing_Mismatch()
        {
            TypeRegistry schema = MakeSchema();
            SequencePropertyResolution ok = SequencePropertyResolver.Resolve(schema, "LightComponent", "_intensity", SequenceValueKind.Float);
            Assert.Equal(SequencePropertyStatus.Ok, ok.Status);

            SequencePropertyResolution renamed = SequencePropertyResolver.Resolve(schema, "LightComponent", "_brightness", SequenceValueKind.Float);
            Assert.Equal(SequencePropertyStatus.Renamed, renamed.Status);
            Assert.Equal("_intensity", renamed.Field);
            Assert.True(renamed.IsUsable);

            Assert.Equal(SequencePropertyStatus.ComponentMissing, SequencePropertyResolver.Resolve(schema, "Nope", "_x", SequenceValueKind.Float).Status);
            Assert.Equal(SequencePropertyStatus.FieldMissing, SequencePropertyResolver.Resolve(schema, "LightComponent", "_gone", SequenceValueKind.Float).Status);

            SequencePropertyResolution mismatch = SequencePropertyResolver.Resolve(schema, "LightComponent", "_color", SequenceValueKind.Float);
            Assert.Equal(SequencePropertyStatus.KindMismatch, mismatch.Status);
            Assert.Equal(SequenceValueKind.Color, mismatch.Kind); // 実際の型を返す
            Assert.False(mismatch.IsUsable);
            // シーケンスで書けない型(アセット参照)も不一致扱い
            Assert.Equal(SequencePropertyStatus.KindMismatch, SequencePropertyResolver.Resolve(schema, "LightComponent", "_mesh", SequenceValueKind.Float).Status);
        }

        [Fact]
        public void Cook_RenamesViaAlias_WarnsMissing_DropsMismatch()
        {
            TypeRegistry schema = MakeSchema();
            var asset = new SequenceAsset();
            var b = new SequenceBinding { Id = Guid.NewGuid(), Name = "Lamp", BindingGuid = Guid.NewGuid() };
            asset.Bindings.Add(b);
            asset.PropertyTracks.Add(new SequencePropertyTrack { Binding = b.Id, ComponentType = "LightComponent", Field = "_brightness", Kind = SequenceValueKind.Float });
            asset.PropertyTracks.Add(new SequencePropertyTrack { Binding = b.Id, ComponentType = "LightComponent", Field = "_gone", Kind = SequenceValueKind.Float });
            asset.PropertyTracks.Add(new SequencePropertyTrack { Binding = b.Id, ComponentType = "LightComponent", Field = "_color", Kind = SequenceValueKind.Float });
            var warnings = new List<string>();
            var w = SequenceCooker.Build(asset, warnings, out _, schema);

            Assert.Equal(2, w.PropertyTracks.Count); // 型不一致は落ちる
            Assert.Equal(SequenceCooker.Fnv1a("_intensity"), w.PropertyTracks[0].FieldId); // alias → 現行名でハッシュ
            Assert.Equal("LightComponent._intensity", w.PropertyTracks[0].Path);
            Assert.Equal(SequenceCooker.Fnv1a("_gone"), w.PropertyTracks[1].FieldId); // 欠落は焼く(実行時 no-op)
            Assert.Contains(warnings, m => m.Contains("_gone") && m.Contains("no-op"));
            Assert.Contains(warnings, m => m.Contains("_color") && m.Contains("落としました"));

            // スキーマ無しなら従来どおり名前をそのまま焼く
            var raw = SequenceCooker.Build(asset, new List<string>(), out _);
            Assert.Equal(3, raw.PropertyTracks.Count);
        }

        [Fact]
        public void Document_SetsRowStatus_RewritesAlias_AndRetargets()
        {
            TypeRegistry schema = MakeSchema();
            var asset = new SequenceAsset();
            var b = new SequenceBinding { Id = Guid.NewGuid(), Name = "Lamp", BindingGuid = Guid.NewGuid() };
            asset.Bindings.Add(b);
            var renamed = new SequencePropertyTrack { Binding = b.Id, ComponentType = "LightComponent", Field = "_brightness", Kind = SequenceValueKind.Float };
            var missing = new SequencePropertyTrack { Binding = b.Id, ComponentType = "LightComponent", Field = "_gone", Kind = SequenceValueKind.Float };
            var mismatch = new SequencePropertyTrack { Binding = b.Id, ComponentType = "LightComponent", Field = "_color", Kind = SequenceValueKind.Float };
            asset.PropertyTracks.AddRange(new[] { renamed, missing, mismatch });

            var doc = new SequenceDocument(asset);
            int renames = 0;
            doc.RenamesResolved += () => renames++;
            doc.Schema = schema;
            doc.Rebuild();

            Assert.Equal(1, renames);
            Assert.Equal("_intensity", renamed.Field); // ロード時に現行名へ
            TrackRow lamp = doc.Tracks.Rows.First(r => r.Tag is BindingRowTag);
            TrackRow rowRenamed = lamp.Children[0], rowMissing = lamp.Children[1], rowMismatch = lamp.Children[2];
            Assert.Equal("LightComponent._intensity", rowRenamed.Name);
            Assert.Equal(TrackRowStatus.Normal, rowRenamed.Status);
            Assert.Equal(TrackRowStatus.Error, rowMissing.Status);
            Assert.Contains("_gone", rowMissing.StatusText);
            Assert.Equal(TrackRowStatus.Warning, rowMismatch.Status);
            Assert.False(doc.ResolutionOf(rowMissing)!.Value.IsResolved);

            // 付け替え: キーは保持、型が変わればチャンネル数を揃える
            ((CurveRowTag)rowMissing.Tag!).Curves[0].AddKey(5, 2); // 編集の真実は行のカーブ(Asset のリストは Capture で写される)
            doc.RetargetPropertyTrack(missing, "LightComponent", "_color", SequenceValueKind.Color);
            Assert.Equal("_color", missing.Field);
            Assert.Equal(4, missing.Channels.Count);
            Assert.Single(missing.Channels[0].Keys);
            TrackRow retargeted = doc.Tracks.Rows.First(r => r.Tag is BindingRowTag).Children[1];
            Assert.Equal(TrackRowStatus.Normal, retargeted.Status);
            Assert.Equal(1, renames); // Rebuild を重ねても再通知しない(既に現行名)
        }
    }
}
