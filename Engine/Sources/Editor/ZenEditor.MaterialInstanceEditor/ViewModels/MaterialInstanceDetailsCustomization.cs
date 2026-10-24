using System;
using System.Collections.Generic;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.AssetTools.Controls;
using ZenEditor.Reflection;
using ZenEditor.Texture;

namespace ZenEditor.MaterialInstanceEditor.ViewModels
{
    /// <summary>
    /// Material Instance 詳細パネルの customization(クラス Id = <see cref="MaterialInstanceRows.ClassId"/> 限定)。
    /// メタ <see cref="MaterialInstanceRows.AssetPickerMeta"/> の付いたフィールド(親参照 / テクスチャ override)の
    /// 既定行を隠し、検索付きアセットピッカー(サムネ付き)の行に差し替える。
    /// DetailPanel 標準の AssetReferencePropertyEditor は単一型制約前提で「MATL または MATI」「循環除外」の
    /// 述語フィルタを表現できないため、共有 registry には入れずここで扱う。
    /// <para>
    /// 窓ごとの状態(自アセット id・親の同期解決)は <see cref="MaterialInstanceOverrideTarget"/> が運ぶので、
    /// この customization 自体は共有登録(Resolve ごとに生成)で足りる。
    /// </para>
    /// </summary>
    internal sealed class MaterialInstanceDetailsCustomization : IDetailCustomization
    {
        private static readonly AssetTypeId MaterialTypeId = AssetTypeId.Hash("Zen.Material");         // 'MATL'
        private static readonly AssetTypeId MaterialInstanceTypeId = AssetTypeId.Hash("Zen.MaterialInstance"); // 'MATI'

        private readonly IAssetRegistry _registry;
        private readonly IAssetTypeRegistry? _types;
        private readonly IThumbnailService? _thumbnails;

        public MaterialInstanceDetailsCustomization(IAssetRegistry registry, IAssetTypeRegistry? types, IThumbnailService? thumbnails)
        {
            _registry = registry;
            _types = types;
            _thumbnails = thumbnails;
        }

        /// <summary>
        /// 親ピッカーの候補: Material / Material Instance のみ・自分自身は不可・循環になる候補は除外。
        /// 循環判定は target の <see cref="MaterialInstanceOverrideTarget.ResolveParent"/>(ロード済みキャッシュ →
        /// .znasset ヘッダ)で親を同期に辿る(候補列挙は同期文脈なので非同期ロードは挟めない)。
        /// </summary>
        internal static Func<AssetRecord, bool> ParentFilter(MaterialInstanceOverrideTarget target)
        {
            Func<AssetId, AssetId> parentOf = target.ResolveParent ?? (_ => AssetId.Empty);
            return record =>
                (record.TypeId == MaterialTypeId || record.TypeId == MaterialInstanceTypeId)
                && record.AssetId != target.SelfId
                && !MaterialInstanceRows.WouldCreateCycle(record.AssetId, target.SelfId, parentOf);
        }

        /// <summary>テクスチャピッカー候補の絞り込み(Texture2D のみ)。</summary>
        internal static readonly Func<AssetRecord, bool> TextureFilter =
            record => record.TypeId == AssetTypeId.Of(typeof(Texture2DAsset));

        public void CustomizeDetails(IDetailLayoutBuilder builder)
        {
            MaterialInstanceOverrideTarget? target = builder.SelectedTargets.Count == 1
                ? builder.SelectedTargets[0] as MaterialInstanceOverrideTarget
                : null;
            if (target == null)
            {
                return; // 複数選択/別 target(このクラス Id は 1 窓 1 対象なので通常来ない)
            }

            IReadOnlyList<Property> properties = builder.Properties;
            for (int i = 0; i < properties.Count; i++)
            {
                Property p = properties[i];
                string? kind = p.GetMeta(MaterialInstanceRows.AssetPickerMeta);
                if (kind == null)
                {
                    continue;
                }
                PropertyHandle? handle = builder.GetProperty(p.Name);
                if (handle == null)
                {
                    continue;
                }
                builder.HideProperty(p.Name);

                var picker = new AssetPickerButton
                {
                    MinWidth = 220,
                    Registry = _registry,
                    Types = _types,
                    Thumbnails = _thumbnails,
                    Filter = kind == MaterialInstanceRows.ParentPicker ? ParentFilter(target) : TextureFilter,
                };

                bool syncing = false;
                void Sync()
                {
                    syncing = true;
                    picker.SelectedId = AssetId.TryParse(handle.GetString(), out AssetId id) ? id : AssetId.Empty;
                    syncing = false;
                }
                Sync();

                picker.PropertyChanged += (_, e) =>
                {
                    if (e.Property == AssetPickerButton.SelectedIdProperty && !syncing)
                    {
                        handle.SetString(picker.SelectedId.IsValid ? picker.SelectedId.ToString() : string.Empty);
                    }
                };
                handle.Changed += Sync; // 外部変更(Undo / Reset / ペースト)に追従

                string name = p.DisplayName ?? p.Name;
                builder.EditCategory(string.IsNullOrEmpty(p.Category) ? "General" : p.Category)
                    .AddCustomRow(p.Name)
                    .NameText(name)
                    .FilterString(name.ToLowerInvariant())
                    .SortOrder(i) // 既定行と同じ位置(宣言順)
                    .BoundTo(handle)
                    .ValueContent(picker);
            }
        }
    }

    /// <summary><see cref="MaterialInstanceRows.ClassId"/> への登録宣言(モジュールが DI へ入れる)。</summary>
    internal sealed class MaterialInstanceDetailsRegistration : IDetailCustomizationRegistration
    {
        private readonly IAssetRegistry _registry;
        private readonly IAssetTypeRegistry? _types;
        private readonly IThumbnailService? _thumbnails;

        public MaterialInstanceDetailsRegistration(IAssetRegistry registry, IAssetTypeRegistry? types, IThumbnailService? thumbnails)
        {
            _registry = registry;
            _types = types;
            _thumbnails = thumbnails;
        }

        public TypeId ClassId => MaterialInstanceRows.ClassId;

        public IDetailCustomization Create() => new MaterialInstanceDetailsCustomization(_registry, _types, _thumbnails);
    }
}
