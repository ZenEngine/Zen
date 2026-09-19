using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.WorldPartition.Model;

namespace ZenEditor.WorldPartition.Scene
{
    /// <summary>
    /// レベルのエンティティ木を歩き、ワールド XZ 位置(+あれば footprint)へ落とす。
    /// 各エンティティのローカル TRS は最初の transform コンポーネント(<c>_translation/_rotation/_scale</c>)、
    /// ワールドは親エンティティのワールド TRS との合成(子 = <see cref="Entity.Children"/>)。
    /// transform を持たないエンティティは親の位置を継ぐ(描画しない)。
    /// </summary>
    public static class EntityMapCollector
    {
        internal readonly record struct Trs(Vector3 T, Quaternion R, Vector3 S)
        {
            public static readonly Trs Identity = new(Vector3.Zero, Quaternion.Identity, Vector3.One);

            public Trs Compose(in Trs local) => new(
                T + R.RotateVector(S * local.T),
                (R * local.R).Normalized(),
                S * local.S);

            public Vector3 Apply(Vector3 p) => T + R.RotateVector(S * p);
        }

        public static List<EntityMapItem> Collect(EntityAsset level, IEntityFootprintProvider footprints)
        {
            var result = new List<EntityMapItem>();
            foreach (Entity root in level.Entities)
            {
                Visit(root, Trs.Identity, footprints, result);
            }
            return result;
        }

        private static void Visit(Entity entity, in Trs parent, IEntityFootprintProvider footprints, List<EntityMapItem> result)
        {
            Trs world = parent;
            if (TryReadLocal(entity, out Trs local))
            {
                world = parent.Compose(local);
                result.Add(Build(entity, world, footprints));
            }
            foreach (Entity child in entity.Children)
            {
                Visit(child, world, footprints, result);
            }
        }

        private static EntityMapItem Build(Entity entity, in Trs world, IEntityFootprintProvider footprints)
        {
            if (!footprints.TryGetLocalBounds(entity, out Vector3 min, out Vector3 max))
            {
                return EntityMapItem.Point(entity.Id, entity.Name, world.T.X, world.T.Z);
            }
            // 8 隅をワールドへ写し XZ で包む(回転・非一様スケール込み)。
            double minX = double.PositiveInfinity, minZ = double.PositiveInfinity;
            double maxX = double.NegativeInfinity, maxZ = double.NegativeInfinity;
            for (int i = 0; i < 8; i++)
            {
                var corner = new Vector3(
                    (i & 1) == 0 ? min.X : max.X,
                    (i & 2) == 0 ? min.Y : max.Y,
                    (i & 4) == 0 ? min.Z : max.Z);
                Vector3 p = world.Apply(corner);
                minX = Math.Min(minX, p.X);
                maxX = Math.Max(maxX, p.X);
                minZ = Math.Min(minZ, p.Z);
                maxZ = Math.Max(maxZ, p.Z);
            }
            return new EntityMapItem(entity.Id, entity.Name, world.T.X, world.T.Z, true, minX, minZ, maxX, maxZ);
        }

        /// <summary>最初の transform コンポーネントからローカル TRS を読む。無ければ false。</summary>
        internal static bool TryReadLocal(Entity entity, out Trs local)
        {
            foreach (ComponentInstance component in entity.Components)
            {
                if (!component.IsTransform)
                {
                    continue;
                }
                StructValue values = component.Values;
                Vector3 t = ReadVector3(values.Field("_translation"), Vector3.Zero);
                Quaternion r = ReadQuaternion(values.Field("_rotation"));
                Vector3 s = ReadVector3(values.Field("_scale"), Vector3.One);
                local = new Trs(t, r, s);
                return true;
            }
            local = Trs.Identity;
            return false;
        }

        private static Vector3 ReadVector3(PropertyValue? value, Vector3 fallback)
        {
            if (value is not StructValue sv)
            {
                return fallback;
            }
            return new Vector3(
                ReadFloat(sv.Field("_x"), fallback.X),
                ReadFloat(sv.Field("_y"), fallback.Y),
                ReadFloat(sv.Field("_z"), fallback.Z));
        }

        private static Quaternion ReadQuaternion(PropertyValue? value)
        {
            if (value is not StructValue sv)
            {
                return Quaternion.Identity;
            }
            var q = new Quaternion(
                ReadFloat(sv.Field("_x"), 0f),
                ReadFloat(sv.Field("_y"), 0f),
                ReadFloat(sv.Field("_z"), 0f),
                ReadFloat(sv.Field("_w"), 1f));
            return q.Length() > 1e-6f ? q.Normalized() : Quaternion.Identity;
        }

        private static float ReadFloat(PropertyValue? value, float fallback) =>
            value is ScalarValue s && s.Boxed != null ? (float)s.AsDouble() : fallback;
    }
}
