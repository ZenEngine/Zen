using System;
using System.IO;
using ZenEditor.Core.Assets;

namespace ZenEditor.AssetTools.Controls
{
    /// <summary>
    /// <see cref="AssetListView"/> の 1 行/1 タイル(表示用 DTO・不変)。<see cref="AssetRecord"/> から機械的に
    /// 作れる最小限(id / 名前 / パス / 型)だけを持ち、画像・型色・サムネは行側の <see cref="AssetThumbnail"/> が
    /// id からサービス経由で解く(item 自身は Bitmap を握らない)。
    /// 「(None)」のようなアセットでない行は <see cref="IsPlaceholder"/>(id = Empty・アイコン無し)。
    /// </summary>
    public sealed class AssetListItem
    {
        public AssetListItem(AssetId id, string name, string virtualPath, AssetTypeId typeId, string? typeName = null)
        {
            Id = id;
            Name = name;
            VirtualPath = virtualPath;
            TypeId = typeId;
            TypeName = typeName;
            DisplayPath = DisplayPathOf(virtualPath);
        }

        /// <summary>安定 id(Empty = プレースホルダ行)。</summary>
        public AssetId Id { get; }

        /// <summary>表示名(拡張子なし)。</summary>
        public string Name { get; }

        /// <summary>仮想パス(/Game/Foo/Bar.znasset)。プレースホルダは空。</summary>
        public string VirtualPath { get; }

        /// <summary>ツールチップ/行表示用のパス(拡張子なし)。</summary>
        public string DisplayPath { get; }

        /// <summary>アセット型 ID(.znasset ヘッダ由来。0 = 不明)。</summary>
        public AssetTypeId TypeId { get; }

        /// <summary>型の表示名(レジストリで解けたときだけ。行表示の補助列)。</summary>
        public string? TypeName { get; }

        /// <summary>アセットでない行("(None)" 等)。アイコン・パスを出さない。</summary>
        public bool IsPlaceholder => !Id.IsValid;

        /// <summary>アイコン(サムネ/グリフ)を出すか(= プレースホルダでない)。</summary>
        public bool HasIcon => Id.IsValid;

        /// <summary>サムネが無いときのフォールバックグリフ。</summary>
        public string Glyph => "📄";

        /// <summary>置き場所のフォルダ(表示パスの親。例: /Game/Hoge)。プレースホルダは空。</summary>
        public string Location
        {
            get
            {
                int slash = DisplayPath.LastIndexOf('/');
                return slash > 0 ? DisplayPath.Substring(0, slash) : string.Empty;
            }
        }

        /// <summary>行表示の 2 行目(型 · 場所。<see cref="AssetRow.FormatSubtitle"/> の書式)。</summary>
        public string RowSubtitle => IsPlaceholder ? string.Empty : AssetRow.FormatSubtitle(TypeName, Location);

        /// <summary>ツールチップ(パス + 型)。プレースホルダは null(出さない)。</summary>
        public string? Tooltip => IsPlaceholder ? null
            : TypeName != null ? $"{DisplayPath}\n{TypeName}" : DisplayPath;

        /// <summary>索引レコードから作る。型名は <paramref name="types"/> で解けたときだけ付く。</summary>
        public static AssetListItem FromRecord(AssetRecord record, IAssetTypeRegistry? types = null)
        {
            string? typeName = null;
            if (types != null && types.TryGetTypeByWireId(record.TypeId, out Type? type) && type != null
                && types.TryGetType(type, out AssetTypeDescriptor descriptor))
            {
                typeName = descriptor.DisplayName;
            }
            return new AssetListItem(
                record.AssetId, Path.GetFileNameWithoutExtension(record.Path), record.Path, record.TypeId, typeName);
        }

        /// <summary>プレースホルダ行(id なし・アイコンなし)。ピッカーの "(None)" 等。</summary>
        public static AssetListItem Placeholder(string name) => new(AssetId.Empty, name, string.Empty, AssetTypeId.None);

        /// <summary>表示パス(拡張子なし。区切りは '/')。例: /Game/Hoge/Foo</summary>
        public static string DisplayPathOf(string virtualPath)
        {
            string path = virtualPath.Replace('\\', '/');
            int dot = path.LastIndexOf('.');
            int slash = path.LastIndexOf('/');
            return dot > slash ? path.Substring(0, dot) : path;
        }

        public override string ToString() => Name;
    }
}
