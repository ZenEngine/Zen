using System;
using System.Collections.Generic;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// <c>AssetId</c> / <c>AssetId&lt;T&gt;</c> を PropertyGrid 上で Guid 文字列スカラとして扱う型アダプタ。
    /// 併せて <c>meta["AssetType"]</c>(参照先型の FullName)を付け、DetailPanel のアセットピッカーを起動させる。
    /// 基盤(Reflection)は AssetId を知らず、Core がこのアダプタを <see cref="ConfigReflector.RegisterAdapter"/> で登録する
    /// (依存は Core → Reflection の下向きのみ)。
    /// </summary>
    public sealed class AssetIdTypeAdapter : ITypeAdapter
    {
        public bool Handles(Type type) =>
            type == typeof(AssetId)
            || (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(AssetId<>));

        public ZnTypeRef TypeRef(Type type) => ZnTypeRef.String;

        public IReadOnlyDictionary<string, string> Meta(Type type)
        {
            // AssetId<T> は参照先 T の FullName、無印 AssetId は空(=任意型)。
            string target = type.IsGenericType ? type.GetGenericArguments()[0].FullName ?? string.Empty : string.Empty;
            return new Dictionary<string, string> { ["AssetType"] = target };
        }

        public PropertyValue ToValue(Type type, object? instance) =>
            new ScalarValue(instance?.ToString() ?? string.Empty);

        public object? FromValue(Type type, PropertyValue value, object? current)
        {
            string text = (value as ScalarValue)?.AsString() ?? string.Empty;
            AssetId.TryParse(text, out AssetId id); // 無効なら Empty
            if (type == typeof(AssetId))
            {
                return id;
            }
            // AssetId<T> は AssetId を取る ctor(record struct の位置引数)で復元。
            return Activator.CreateInstance(type, id);
        }
    }
}
