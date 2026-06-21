using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アセット型・作成器・インポータの中央レジストリ。型メタは <see cref="AssetTypeDescriptor"/> に集約し、
    /// インポータは拡張子横断なので別管理(1 ソースが複数型を生む/1 型が複数ソースから来るため)。
    /// インポータ解決は曖昧さを残さず単一勝者(後勝ち)。
    /// </summary>
    public interface IAssetTypeRegistry
    {
        // ---- 型メタ ----
        void RegisterType(AssetTypeDescriptor descriptor);
        bool TryGetType(Type type, out AssetTypeDescriptor descriptor);

        /// <summary>ヘッダの wire ID(<see cref="AssetTypeKey"/>)から CLR 型を逆引きする(読み込み/振り分け用)。</summary>
        bool TryGetTypeByWireId(uint wireId, out Type? type);

        IReadOnlyCollection<AssetTypeDescriptor> Types { get; }

        /// <summary>新規作成可能な型("New" メニュー用。DisplayName + Factory を持つ記述子)。</summary>
        IEnumerable<AssetTypeDescriptor> CreatableTypes { get; }

        // ---- インポータ ----
        void RegisterImporter(IAssetImporter importer);
        IReadOnlyList<IAssetImporter> Importers { get; }

        /// <summary>ファイルを扱える単一勝者インポータを返す(Priority 最大、同値は後勝ち)。無ければ null。</summary>
        IAssetImporter? FindImporter(string filePath);
    }
}
