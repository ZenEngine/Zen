using System;
using System.Reflection;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセット型の wire ID(.znasset ヘッダの AssetTypeId、C++ TypeInfo の TypeId 相当)を<b>明示</b>する属性。
    /// native(C++)が固定 ID を書く型(例: StaticMesh = <c>kStaticMeshAssetTypeId</c>)は、ここで同じ値を指定して
    /// C#/C++ の ID を一致させる。未指定の型は型名 FNV-1a にフォールバック(<see cref="AssetTypeKey.Of"/>)。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false)]
    public sealed class AssetTypeAttribute : Attribute
    {
        public AssetTypeAttribute(uint id) => Id = id;

        public uint Id { get; }
    }

    /// <summary>
    /// CLR 型 → wire 用の安定 uint(.znasset ヘッダの AssetTypeId、C++ TypeInfo の TypeId に相当)。
    /// エディタ内は <see cref="Type"/> で型を扱い、この変換は<b>シリアライズ境界だけ</b>で使う。
    /// <see cref="AssetTypeAttribute"/> があればその明示 ID(C++ と一致させる用途)。無ければ短い型名
    /// (<see cref="System.Reflection.MemberInfo.Name"/>)の FNV-1a。短名衝突は避けること(実用上一意)。
    /// </summary>
    public static class AssetTypeKey
    {
        public static uint Of(Type type)
        {
            // native と ID を合わせたい型は属性で明示(rename にも強い)。
            if (type.GetCustomAttribute<AssetTypeAttribute>() is { } explicitId)
            {
                return explicitId.Id;
            }

            uint hash = 2166136261u;
            foreach (char c in type.Name)
            {
                hash = (hash ^ c) * 16777619u;
            }
            return hash;
        }
    }
}
