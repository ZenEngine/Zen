using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// CLR 型 → wire 用の安定 uint(.znasset ヘッダの AssetTypeId、C++ TypeInfo の TypeId に相当)。
    /// エディタ内は <see cref="Type"/> で型を扱い、この変換は<b>シリアライズ境界だけ</b>で使う。
    /// 短い型名(<see cref="System.Reflection.MemberInfo.Name"/>)の FNV-1a。名前空間移動には強いが、
    /// 短名衝突は避けること(実用上アセット型名は一意)。rename で変わるので、安定性が要るなら将来 [AssetType] 属性へ。
    /// </summary>
    public static class AssetTypeKey
    {
        public static uint Of(Type type)
        {
            uint hash = 2166136261u;
            foreach (char c in type.Name)
            {
                hash = (hash ^ c) * 16777619u;
            }
            return hash;
        }
    }
}
