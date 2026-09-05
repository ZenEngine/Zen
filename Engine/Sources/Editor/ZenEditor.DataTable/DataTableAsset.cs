using System;
using System.Collections.Generic;
using System.Globalization;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.DataTable
{
    /// <summary>列の値型。セルは文字列で保持し、型は「妥当性検査と表示」を決める(UE の行構造体のプロパティ型に相当)。</summary>
    public enum DataTableColumnType : byte
    {
        String = 0,
        Int = 1,
        Float = 2,
        Bool = 3,
        /// <summary>アセット参照(AssetId の文字列形式)。</summary>
        Asset = 4,
    }

    /// <summary>列定義。名前は表内で一意(大文字小文字を区別する)。</summary>
    public sealed class DataTableColumn
    {
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public DataTableColumnType Type { get; set; }
        /// <summary>新規行に入る値(正規化済み文字列)。</summary>
        [ZnProperty] public string Default { get; set; } = string.Empty;

        public DataTableColumn Clone() => new() { Name = Name, Type = Type, Default = Default };
    }

    /// <summary>行。<see cref="Name"/> が行キー(UE の RowName)。<see cref="Values"/> は列順のセル文字列。</summary>
    public sealed class DataTableRow
    {
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public List<string> Values { get; set; } = new();

        public DataTableRow Clone() => new() { Name = Name, Values = new List<string>(Values) };
    }

    /// <summary>
    /// データテーブルの編集表現。列(スキーマ)を表自身が持つ「ゆるい表」で、UE の DataTable(C++ 行構造体で列が決まる)の
    /// 手前の段階。列を後から C++ 反射構造体へ束縛する拡張は、列名の一致で行える(列名=フィールド名)。
    /// <list type="bullet">
    ///   <item>セルは全て文字列。列の型は <see cref="TryNormalize"/> の検査に使う(保存形式は型に依存しない)。</item>
    ///   <item>行名は一意。<see cref="EnsureShape"/> がセル数を列数に揃える(読み込み直後・列変更後)。</item>
    /// </list>
    /// </summary>
    [AssetType(0x4C425444u)] // 'DTBL'。C++ kDataTableAssetTypeId と一致
    public sealed class DataTableAsset : Asset
    {
        /// <summary>
        /// 列の由来となる C++ 反射構造体の名前(schema.json の型名)。空 = 自由列(表が列を所有)。
        /// 束縛時は列名 = フィールド名で、エディタでは列の増減/改名/型変更を止める(UE の行構造体と同じ扱い)。
        /// </summary>
        [ZnProperty] public string RowStruct { get; set; } = string.Empty;

        [ZnProperty] public List<DataTableColumn> Columns { get; set; } = new();
        [ZnProperty] public List<DataTableRow> Rows { get; set; } = new();

        public bool IsBoundToStruct => !string.IsNullOrEmpty(RowStruct);

        public int IndexOfColumn(string name)
        {
            for (int i = 0; i < Columns.Count; i++)
            {
                if (string.Equals(Columns[i].Name, name, StringComparison.Ordinal)) { return i; }
            }
            return -1;
        }

        public int IndexOfRow(string name)
        {
            for (int i = 0; i < Rows.Count; i++)
            {
                if (string.Equals(Rows[i].Name, name, StringComparison.Ordinal)) { return i; }
            }
            return -1;
        }

        public DataTableRow? FindRow(string name)
        {
            int i = IndexOfRow(name);
            return i < 0 ? null : Rows[i];
        }

        /// <summary>全行のセル数を列数へ揃える(不足は列の既定値、余りは落とす)。</summary>
        public void EnsureShape()
        {
            foreach (DataTableRow row in Rows)
            {
                while (row.Values.Count < Columns.Count) { row.Values.Add(Columns[row.Values.Count].Default); }
                if (row.Values.Count > Columns.Count) { row.Values.RemoveRange(Columns.Count, row.Values.Count - Columns.Count); }
            }
        }

        /// <summary>候補名を基に、既存行と衝突しない行名を返す("Row", "Row_1", ...)。</summary>
        public string MakeUniqueRowName(string baseName) => MakeUnique(baseName, "Row", IndexOfRow);

        /// <summary>候補名を基に、既存列と衝突しない列名を返す。</summary>
        public string MakeUniqueColumnName(string baseName) => MakeUnique(baseName, "Column", IndexOfColumn);

        private static string MakeUnique(string baseName, string fallback, Func<string, int> indexOf)
        {
            if (string.IsNullOrWhiteSpace(baseName)) { baseName = fallback; }
            baseName = baseName.Trim();
            if (indexOf(baseName) < 0) { return baseName; }
            for (int n = 1; ; n++)
            {
                string candidate = baseName + "_" + n.ToString(CultureInfo.InvariantCulture);
                if (indexOf(candidate) < 0) { return candidate; }
            }
        }

        /// <summary>型ごとの既定セル値。</summary>
        public static string DefaultValueOf(DataTableColumnType type) => type switch
        {
            DataTableColumnType.Int => "0",
            DataTableColumnType.Float => "0",
            DataTableColumnType.Bool => "false",
            _ => string.Empty,
        };

        /// <summary>
        /// 入力文字列を列の型で検査し、正規化した文字列(不変カルチャ)を返す。空文字は全型で「既定値」として受理する。
        /// </summary>
        public static bool TryNormalize(DataTableColumnType type, string? text, out string normalized)
        {
            text = (text ?? string.Empty).Trim();
            switch (type)
            {
                case DataTableColumnType.Int:
                    if (text.Length == 0) { normalized = "0"; return true; }
                    if (long.TryParse(text, NumberStyles.Integer, CultureInfo.InvariantCulture, out long l))
                    {
                        normalized = l.ToString(CultureInfo.InvariantCulture);
                        return true;
                    }
                    break;
                case DataTableColumnType.Float:
                    if (text.Length == 0) { normalized = "0"; return true; }
                    if (double.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out double d) && double.IsFinite(d))
                    {
                        normalized = d.ToString("R", CultureInfo.InvariantCulture);
                        return true;
                    }
                    break;
                case DataTableColumnType.Bool:
                    if (text.Length == 0) { normalized = "false"; return true; }
                    if (bool.TryParse(text, out bool b)) { normalized = b ? "true" : "false"; return true; }
                    if (text == "1") { normalized = "true"; return true; }
                    if (text == "0") { normalized = "false"; return true; }
                    break;
                case DataTableColumnType.Asset:
                    if (text.Length == 0) { normalized = string.Empty; return true; }
                    if (AssetId.TryParse(text, out AssetId id)) { normalized = id.ToString(); return true; }
                    break;
                default:
                    normalized = text;
                    return true;
            }
            normalized = string.Empty;
            return false;
        }

        /// <summary>列・行の深いコピー(Undo スナップショット用)。</summary>
        public DataTableAsset CloneTable()
        {
            var copy = new DataTableAsset();
            copy.CopyTableFrom(this);
            return copy;
        }

        /// <summary>他の表の列・行をこの表へ写す(Undo の復元)。</summary>
        public void CopyTableFrom(DataTableAsset source)
        {
            Columns.Clear();
            Rows.Clear();
            foreach (DataTableColumn c in source.Columns) { Columns.Add(c.Clone()); }
            foreach (DataTableRow r in source.Rows) { Rows.Add(r.Clone()); }
        }
    }

    /// <summary>
    /// "New > Data Table" の作成オプション。エディタの行構造体ピッカー(<c>ZenEditor.DataTableEditor</c>)が
    /// <see cref="RowStruct"/> と、その構造体から写した <see cref="Columns"/> をその場で埋める
    /// (factory は反射スキーマを知らない=ヘッドレスでも同じ factory で作れる)。
    /// </summary>
    public sealed class DataTableCreateOptions
    {
        /// <summary>行構造体名。空 = 自由列。</summary>
        public string RowStruct { get; set; } = string.Empty;

        /// <summary>初期列。空なら String 列 "Value" 1 本。</summary>
        public List<DataTableColumn> Columns { get; } = new();
    }

    /// <summary>
    /// 行構造体ピッカーの契約(UI はエディタ側 <c>ZenEditor.DataTableEditor</c> が実装して DI 登録する)。
    /// options をその場で埋め、false = キャンセル。
    /// </summary>
    public interface IDataTableRowStructPicker
    {
        Task<bool> PickAsync(DataTableCreateOptions options, string targetFolderVirtual);
    }

    /// <summary>
    /// データテーブルを新規作成する。オプション無し = String 列 1 本・行なし。
    /// 作成時の対話(行構造体の選択)は factory 自身が持ち、UI 実装が無い構成では無対話で既定になる。
    /// </summary>
    public sealed class DataTableFactory : IAssetFactory
    {
        private readonly IDataTableRowStructPicker? _picker;

        public DataTableFactory(IDataTableRowStructPicker? picker = null) => _picker = picker;

        public object? CreateDefaultOptions() => new DataTableCreateOptions();

        public Task<bool> ConfigureAsync(object? options, string targetFolderVirtual) =>
            _picker != null && options is DataTableCreateOptions o
                ? _picker.PickAsync(o, targetFolderVirtual)
                : Task.FromResult(true);

        public Asset Create(object? options)
        {
            var asset = new DataTableAsset();
            if (options is DataTableCreateOptions o)
            {
                asset.RowStruct = o.RowStruct ?? string.Empty;
                foreach (DataTableColumn c in o.Columns) { asset.Columns.Add(c.Clone()); }
            }
            if (asset.Columns.Count == 0 && !asset.IsBoundToStruct)
            {
                asset.Columns.Add(new DataTableColumn { Name = "Value", Type = DataTableColumnType.String });
            }
            return asset;
        }
    }
}
