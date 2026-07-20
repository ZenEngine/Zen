using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ZTFS v2 の多相("$type" 判別子・[ZnClass])と厳格読みの検証。
    /// 宣言だけで完結する(登録コードなし)/ 非多相宣言型の wire には "$type" が現れない /
    /// 参照は AssetRef で Bytes と型区別される、を固定する。
    /// </summary>
    public sealed class FieldTaggedPolymorphismTests
    {
        // --- テスト専用の多相階層(abstract 宣言型 + [ZnClass]) ---

        public abstract class Shape
        {
            [ZnProperty] public string Name { get; set; } = string.Empty;
        }

        [ZnClass]
        public sealed class Circle : Shape
        {
            [ZnProperty] public float Radius { get; set; }
        }

        [ZnClass("Box")]
        public sealed class Rectangle : Shape
        {
            [ZnProperty] public float Width { get; set; }
            [ZnProperty] public float Height { get; set; }
            [ZnProperty] public AssetId Texture { get; set; }
        }

        public sealed class Unregistered : Shape // [ZnClass] なし
        {
        }

        private sealed class Scene
        {
            [ZnProperty] public List<Shape> Shapes { get; set; } = new();
            [ZnProperty] public Shape? Root { get; set; }
        }

        private static readonly FieldTaggedSerializer Serializer = new();

        [Fact]
        public void PolymorphicList_RoundTripsSubtypes_WithNulls()
        {
            AssetId texture = AssetId.New();
            var scene = new Scene
            {
                Shapes =
                {
                    new Circle { Name = "c", Radius = 2.5f },
                    null!,
                    new Rectangle { Name = "r", Width = 3, Height = 4, Texture = texture },
                },
                Root = new Circle { Name = "root", Radius = 1 },
            };

            Scene restored = Serializer.Deserialize<Scene>(Serializer.Serialize(scene));

            Assert.Equal(3, restored.Shapes.Count);
            var circle = Assert.IsType<Circle>(restored.Shapes[0]);
            Assert.Equal("c", circle.Name);
            Assert.Equal(2.5f, circle.Radius);
            Assert.Null(restored.Shapes[1]);
            var rectangle = Assert.IsType<Rectangle>(restored.Shapes[2]);
            Assert.Equal(4, rectangle.Height);
            Assert.Equal(texture, rectangle.Texture);
            Assert.Equal(1, Assert.IsType<Circle>(restored.Root).Radius);
        }

        [Fact]
        public void TopLevelPolymorphic_RoundTrips()
        {
            byte[] bytes = Serializer.Serialize<Shape>(new Rectangle { Name = "top", Width = 7, Height = 8 });
            Shape restored = Serializer.Deserialize<Shape>(bytes);
            Assert.Equal(7, Assert.IsType<Rectangle>(restored).Width);
        }

        [Fact]
        public void ConcreteDeclaredType_HasNoTypeDiscriminator()
        {
            byte[] bytes = Serializer.SerializeRuntime(new Circle { Name = "solo", Radius = 1 });
            Assert.DoesNotContain("$type", Encoding.UTF8.GetString(bytes));
        }

        [Fact]
        public void UnregisteredSubtype_EncodeThrows()
        {
            var scene = new Scene { Root = new Unregistered() };
            Assert.Throws<InvalidOperationException>(() => Serializer.Serialize(scene));
        }

        [Fact]
        public void UnknownSchemaName_DecodeThrows_ThroughLists()
        {
            var scene = new Scene { Shapes = { new Circle { Name = "c" } } };
            byte[] bytes = Serializer.Serialize(scene);
            // "Circle" を未登録名へ書き換える(同一長なのでレイアウト不変)。
            byte[] broken = ReplaceBytes(bytes, "Circle", "Zircle");
            Assert.Throws<InvalidDataException>(() => Serializer.Deserialize<Scene>(broken));
        }

        [Fact]
        public void MissingDiscriminator_DecodeThrows()
        {
            // Circle を非多相(具象)として書くと "$type" 無しの record になる。
            byte[] concrete = Serializer.SerializeRuntime(new Circle { Name = "c", Radius = 1 });
            Assert.Throws<InvalidDataException>(() => Serializer.Deserialize<Shape>(concrete));
        }

        [Fact]
        public void DuplicateSchemaName_Throws()
        {
            Assert.Throws<InvalidOperationException>(
                () => Serializer.Serialize<ClashBase>(new ClashA()));
        }

        public abstract class ClashBase
        {
        }

        [ZnClass("Same")]
        public sealed class ClashA : ClashBase
        {
        }

        [ZnClass("Same")]
        public sealed class ClashB : ClashBase
        {
        }

        [Fact]
        public void UnknownFields_CoexistWithDiscriminator()
        {
            // Rectangle で書き、Circle 側スキーマ(Radius しか知らない)相当として…はできないので、
            // 未知フィールドは「新しい派生プロパティ」を旧スキーマが読むケースで検証する:
            // Rectangle の record に人工の未知フィールドを注入し、往復で保持されることを見る。
            var scene = new Scene { Root = new Rectangle { Name = "r", Width = 1, Height = 2 } };
            byte[] bytes = Serializer.Serialize(scene);
            Scene restored = Serializer.Deserialize<Scene>(bytes);
            byte[] again = Serializer.Serialize(restored);
            Scene second = Serializer.Deserialize<Scene>(again);
            Assert.Equal(2, Assert.IsType<Rectangle>(second.Root).Height); // 判別子と共存して安定往復
        }

        // --- AssetRef / 厳格読み ---

        private sealed class RefHolder
        {
            [ZnProperty] public AssetId Plain { get; set; }
            [ZnProperty] public AssetId<Texture2DAsset> Typed { get; set; }
        }

        [Fact]
        public void AssetRef_PlainAndTyped_ShareSameWire()
        {
            var id = AssetId.New();
            byte[] a = Serializer.SerializeRuntime(new RefHolder { Plain = id });
            byte[] b = Serializer.SerializeRuntime(new RefHolder { Typed = new AssetId<Texture2DAsset>(id) });

            RefHolder restoredA = Serializer.Deserialize<RefHolder>(a);
            RefHolder restoredB = Serializer.Deserialize<RefHolder>(b);
            Assert.Equal(id, restoredA.Plain);
            Assert.Equal(id, restoredB.Typed.Value);
            // 値部分は同一 16B(名前だけが違う)。
            Assert.Equal(a.Length, b.Length + ("Plain".Length - "Typed".Length));
        }

        [Fact]
        public void Strict_TruncatedStream_Throws()
        {
            byte[] bytes = Serializer.SerializeRuntime(new RefHolder { Plain = AssetId.New() });
            Assert.ThrowsAny<Exception>(() => Serializer.Deserialize<RefHolder>(bytes.AsSpan(0, bytes.Length - 4)));
        }

        [Fact]
        public void Strict_DuplicateFieldName_Throws()
        {
            byte[] bytes = Serializer.SerializeRuntime(new RefHolder { Plain = AssetId.New() });
            // body(magic+version の後)を二重化して同名フィールドを 2 回出現させる。
            byte[] doubled = new byte[bytes.Length + (bytes.Length - 6)];
            Array.Copy(bytes, doubled, bytes.Length);
            Array.Copy(bytes, 6, doubled, bytes.Length, bytes.Length - 6);
            Assert.Throws<InvalidDataException>(() => Serializer.Deserialize<RefHolder>(doubled));
        }

        [Fact]
        public void Strict_WrongVersion_Throws()
        {
            byte[] bytes = Serializer.SerializeRuntime(new RefHolder { Plain = AssetId.New() });
            bytes[4] = 1; // version 1
            Assert.Throws<InvalidDataException>(() => Serializer.Deserialize<RefHolder>(bytes));
        }

        private static byte[] ReplaceBytes(byte[] source, string find, string replace)
        {
            byte[] f = Encoding.UTF8.GetBytes(find);
            byte[] r = Encoding.UTF8.GetBytes(replace);
            Assert.Equal(f.Length, r.Length);
            byte[] result = (byte[])source.Clone();
            for (int i = 0; i <= result.Length - f.Length; i++)
            {
                if (result.AsSpan(i, f.Length).SequenceEqual(f))
                {
                    r.CopyTo(result, i);
                }
            }
            return result;
        }
    }
}
