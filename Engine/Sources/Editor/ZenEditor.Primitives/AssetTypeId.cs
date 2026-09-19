using System;
using System.Reflection;

namespace ZenEditor.Primitives
{
    /// <summary>
    /// アセット型の<b>正典型名</b>を宣言する属性(.znasset ヘッダの AssetTypeId はここから導出される)。
    /// C++ 側に対応する <c>Res*</c> がある型は、その <c>ZN_ASSET_TYPE</c> と<b>同じ文字列</b>を書くこと
    /// (両言語の単一真実はこの名前で、数値を人間が選ぶ場所は存在しない)。
    /// <para>
    /// 名前は ASCII のみ(C++ は UTF-8 バイト単位、C# は UTF-16 char 単位で畳むため、非 ASCII だと値がずれる)。
    /// <b>リネームは wire 互換を壊す</b>(既存 .znasset が別型に見える)ので、クラス名を変えてもここは追従させない。
    /// </para>
    /// 未指定の型は短い型名へフォールバックする(<see cref="AssetTypeId.Of"/>)。C++ に対応物が無い
    /// エディタ専用/プラグイン型は宣言しなくてもよい。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false)]
    public sealed class AssetTypeAttribute : Attribute
    {
        public AssetTypeAttribute(string canonicalName) => CanonicalName = canonicalName;

        public string CanonicalName { get; }
    }

    /// <summary>
    /// アセット型 identity(.znasset 封筒の assetTypeId)。C++ <c>zen::AssetTypeId</c> と同一レイアウト
    /// (u32 4B リトルエンディアン)で、**生 uint の流通を禁止**し他の 32bit ID との混線を型で防ぐ。
    /// <para>
    /// 値は<b>正典型名の FNV-1a 32bit</b>。名前は <see cref="AssetTypeAttribute"/>、無ければ短い型名
    /// (<see cref="MemberInfo.Name"/>)。導出式は C++ <c>zen::HashAssetTypeName</c> と一致させること
    /// (ZnAsset/AssetTypeNames.h)。短名衝突は避けること(実用上一意)。
    /// </para>
    /// wire へ出し入れするときだけ <see cref="Value"/> を経由する。
    /// </summary>
    public readonly record struct AssetTypeId(uint Value)
    {
        public static readonly AssetTypeId None = default;

        public bool IsValid => Value != 0u;

        /// <summary>CLR 型 → wire 型 ID。エディタ内は <see cref="Type"/> で扱い、これは境界だけで使う。</summary>
        public static AssetTypeId Of(Type type)
        {
            string name = type.GetCustomAttribute<AssetTypeAttribute>() is { } declared
                ? declared.CanonicalName
                : type.Name;
            return Hash(name);
        }

        /// <summary>正典型名 → wire 型 ID。C++ <c>zen::HashAssetTypeName</c> と同じ式(FNV-1a 32bit)。</summary>
        public static AssetTypeId Hash(string canonicalName)
        {
            uint hash = 2166136261u;
            foreach (char c in canonicalName)
            {
                // ASCII 前提(C++ は UTF-8 バイト単位で畳む)。非 ASCII は両言語で値がずれるため弾く。
                if (c > 0x7F)
                {
                    throw new ArgumentException(
                        $"アセット正典型名は ASCII のみ: '{canonicalName}'", nameof(canonicalName));
                }
                hash = (hash ^ c) * 16777619u;
            }
            return new AssetTypeId(hash);
        }

        public override string ToString() => $"0x{Value:X8}";
    }
}
