using System;
using System.Collections.Generic;
using System.Runtime.CompilerServices;
using Avalonia.Media;
using Avalonia.Media.Immutable;
using ZenEditor.Core.Assets;

namespace ZenEditor.AssetTools
{
    /// <summary>
    /// アセット型 → 型識別色(<see cref="AssetTypeDescriptor.AccentColor"/>)の**唯一の**対応表。
    /// コンテンツブラウザのタイル、詳細パネルの参照欄、ピッカーの候補行がすべてここを引くので、
    /// 同じ型は場所を問わず同じ色で出る(UE の AssetDefinition::GetAssetColor と同じ役割)。
    /// 未登録型 / 色未指定は null(呼び側が中立色にするか非表示にするか決める)。
    /// レジストリ毎に typeId → ブラシをキャッシュする(型登録は起動時に済み、色は不変)。
    /// </summary>
    public static class AssetTypeColors
    {
        private static readonly ConditionalWeakTable<IAssetTypeRegistry, Dictionary<AssetTypeId, IBrush?>> s_cache = new();

        public static IBrush? Resolve(IAssetTypeRegistry types, AssetTypeId typeId)
        {
            Dictionary<AssetTypeId, IBrush?> cache = s_cache.GetValue(types, _ => new Dictionary<AssetTypeId, IBrush?>());
            lock (cache)
            {
                if (cache.TryGetValue(typeId, out IBrush? cached))
                {
                    return cached;
                }
            }
            IBrush? brush = null;
            if (types.TryGetTypeByWireId(typeId, out Type? type) && type != null
                && types.TryGetType(type, out AssetTypeDescriptor descriptor)
                && descriptor.AccentColor != null
                && Color.TryParse(descriptor.AccentColor, out Color color))
            {
                brush = new ImmutableSolidColorBrush(color);
            }
            // 未登録型は後から登録される可能性があるので null はキャッシュしない。
            if (brush != null)
            {
                lock (cache)
                {
                    cache[typeId] = brush;
                }
            }
            return brush;
        }
    }
}
