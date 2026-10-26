using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.ScriptData;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// 読むために開いたアセット(<see cref="AssetReading.ReadAsync"/>)。<see cref="Document"/> はレベルのときだけ(<c>object</c> でエンティティを指せる)。
    /// <see cref="TypeName"/> = 型台帳の表示名(コンテンツブラウザと同じ)。
    /// </summary>
    public sealed record AssetView(Asset Asset, string VirtualPath, string TypeName, EntityDocument? Document, bool SwitchedLevel);

    /// <summary>
    /// アセットを型を問わず読む op(<c>assets.describe</c> / <c>assets.get</c>。Operations.md §6f.4)の入口。zen.exe とエディタで同じ 1 つ:
    /// レベルは <see cref="LevelEditing.ReadAsync"/>(開いている文書。無ければ開く)、他は <see cref="IAssetManager"/> の共有実体
    /// (タブが開いていればそれと同じもの)。ファイルを直接読まない。メインスレッドで呼ぶ。
    /// </summary>
    public sealed class AssetReading(IContentMount mount, IAssetManager assets, IAssetRegistry registry, IAssetTypeRegistry types, LevelEditing levels)
    {
        private static readonly AssetOpenOptions Options = new() { Kind = "The" };

        /// <summary>無い・型が登録されていない・読めない場合は <see cref="OperationException"/>。</summary>
        public async Task<AssetView> ReadAsync(string virtualPath, CancellationToken cancellation = default)
        {
            (string resolved, AssetFileHeader header, Type clrType) = ResolveType(mount, types, virtualPath);
            if (typeof(LevelAsset).IsAssignableFrom(clrType))
            {
                LevelView view = await levels.ReadAsync(virtualPath, cancellation).ConfigureAwait(true);
                return new AssetView(view.Document.Asset, view.VirtualPath, DisplayName(types, clrType), view.Document, view.SwitchedLevel);
            }
            AssetHandle<Asset> handle = await assets.LoadAssetAsync<Asset>(header.AssetId, cancellation).ConfigureAwait(true);
            if (!assets.TryGet(handle, out Asset asset))
            {
                throw new OperationException($"{virtualPath}: the asset could not be loaded") { Hint = "See the log for the deserialization error." };
            }
            return new AssetView(asset, IndexedPath(registry, header.AssetId, resolved), DisplayName(types, asset.GetType()), Document: null, SwitchedLevel: false);
        }

        /// <summary>仮想パス → ヘッダと CLR の型(読む・書くの前段。無い・型が登録されていなければ <see cref="OperationException"/>)。</summary>
        internal static (string Resolved, AssetFileHeader Header, Type ClrType) ResolveType(IContentMount mount, IAssetTypeRegistry types, string virtualPath)
        {
            (string resolved, _, AssetFileHeader header) = AssetEditPaths.Resolve(mount, virtualPath, typeof(Asset), Options);
            if (!types.TryGetTypeByWireId(header.AssetTypeId, out Type? clrType) || clrType == null)
            {
                throw new OperationException($"{virtualPath}: the asset type (id {header.AssetTypeId.Value}) is not registered in this host")
                    { Hint = "The module that owns this asset type is not loaded." };
            }
            return (resolved, header, clrType);
        }

        /// <summary>応答のパスは索引の形(`assets.find` が返す形)に揃える。</summary>
        internal static string IndexedPath(IAssetRegistry registry, AssetId id, string fallback) =>
            registry.TryGetAsset(id, out AssetRecord record) ? record.Path : fallback;

        internal static string DisplayName(IAssetTypeRegistry types, Type type) =>
            types.TryGetType(type, out AssetTypeDescriptor descriptor) ? descriptor.DisplayName : type.Name;
    }

    /// <summary>
    /// アセットの中の「読める 1 つ」(<c>object</c> の解決結果): 本体 / 本体のフィールド / エンティティ / コンポーネント / コンポーネントのフィールド。
    /// <see cref="Fields"/> + <see cref="Current"/> + <see cref="Defaults"/> = 項目の列(本体・コンポーネント)、<see cref="Field"/> + <see cref="FieldDefault"/> =
    /// 1 項目(フィールドの経路)、<see cref="Entity"/> = エンティティ(本体・本体のフィールド以外)。<see cref="Kind"/> は応答の <c>kind</c>。
    /// </summary>
    internal sealed record ReadableObject(
        ObjectTarget Target, string Kind, string Class, TypeRegistry? Registry,
        IReadOnlyList<Property> Fields, StructValue? Current, StructValue? Defaults,
        FieldPath? Field, PropertyValue? FieldDefault, Entity? Entity)
    {
        public const string KindAsset = "asset";
        public const string KindField = "field";
        public const string KindEntity = "entity";
        public const string KindComponent = "component";
    }

    /// <summary>
    /// 読むために開いたアセットの上で <c>object</c> を解決する。本体の「読める面」は型ごと: ScriptData = スクリプトのスキーマ(値は <c>Values</c> の復号)、
    /// それ以外 = <see cref="ConfigReflector"/>(詳細パネルと同じ集合: public 読み書き・<c>[Browsable(false)]</c> 除外・<c>[ReadOnly]</c>・<c>[Min]/[Max]</c>)。
    /// エンティティ・コンポーネントはレベルの文書の上だけ(Prefab は段 3)。
    /// </summary>
    internal static class AssetObjects
    {
        public static ReadableObject Resolve(AssetView view, TypeRegistry? schema, string? objectPath)
        {
            Surface body = BodySurface(view, schema);
            string[] names = body.Fields.Select(f => f.Name).ToArray();
            string? noEntities = view.Document != null ? null
                : view.Asset is EntityAsset ? "entities of a Prefab cannot be addressed yet (open it in the editor; #89 stage 3)"
                : $"a {view.TypeName} asset has no entities";
            ObjectTarget target = ObjectPath.Resolve(view.Document, schema, objectPath, names, noEntities);
            switch (target)
            {
                case AssetTarget:
                    return new ReadableObject(target, ReadableObject.KindAsset, body.Class, body.Registry, body.Fields, body.Current, body.Defaults, null, null, null);
                case AssetFieldTarget assetField:
                {
                    FieldPath field = ObjectPath.ResolveFields(body.Registry, body.Fields, body.Current, assetField.Segments);
                    return new ReadableObject(new AssetFieldTarget(field.Segments), ReadableObject.KindField, body.Class, body.Registry, [], null, null,
                        field, ObjectPath.ValueAt(body.Defaults, field.Segments), null);
                }
                case EntityTarget entity:
                    return new ReadableObject(target, ReadableObject.KindEntity, "Entity", null, [], null, null, null, null, entity.Entity);
                case ComponentTarget component:
                {
                    TypeRegistry registry = RequireSchema(schema);
                    return new ReadableObject(target, ReadableObject.KindComponent, component.Component.Type.Name, registry,
                        registry.GetAllFields(component.Component.Type), component.Component.Values as StructValue,
                        DefaultValues.ForClass(registry, component.Component.Type), null, null, component.Entity);
                }
                case FieldTarget field:
                {
                    TypeRegistry registry = RequireSchema(schema);
                    StructValue defaults = DefaultValues.ForClass(registry, field.Component.Type);
                    return new ReadableObject(target, ReadableObject.KindField, field.Component.Type.Name, registry, [], null, null,
                        field.Field, ObjectPath.ValueAt(defaults, field.Field.Segments), field.Entity);
                }
                default:
                    throw new InvalidOperationException($"unexpected object target {target.GetType().Name}");
            }
        }

        /// <summary>スキーマ(スクリプト・ネイティブの型)が無いとコンポーネントの値は読めない。</summary>
        public static TypeRegistry RequireSchema(TypeRegistry? schema) =>
            schema ?? throw new OperationException("the script schema is not available (reflection schema file missing)") { Hint = SchemaHint.Missing };

        private readonly record struct Surface(string Class, TypeRegistry Registry, IReadOnlyList<Property> Fields, StructValue Current, StructValue Defaults);

        private static Surface BodySurface(AssetView view, TypeRegistry? schema)
        {
            if (view.Asset is ScriptDataAsset script)
            {
                TypeRegistry registry = RequireSchema(schema);
                ZnClass cls = ScriptDataValueOperations.ResolveClass(registry, script.TypeName, out string error)
                    ?? throw new OperationException($"{view.VirtualPath}: {error}") { Hint = "Build the game scripts (Scripts.Build) so the class appears in the schema." };
                return new Surface(cls.Name, registry, registry.GetAllFields(cls), ScriptDataTypes.Decode(registry, cls, script.Values), DefaultValues.ForClass(registry, cls));
            }
            Type type = view.Asset.GetType();
            ConfigSchema config = ConfigReflector.BuildSchema(type);
            return new Surface(type.Name, config.Registry, config.Root.Fields, ConfigReflector.ReadValues(view.Asset), DefaultValues.ForClass(config.Registry, config.Root));
        }
    }
}
