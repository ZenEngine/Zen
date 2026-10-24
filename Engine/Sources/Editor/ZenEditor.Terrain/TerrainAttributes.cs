using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;
using ZenEditor.Core;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;

namespace ZenEditor.Terrain
{
    /// <summary>
    /// 名前付きデータ層(属性)の型(Docs/Design/ProceduralLandscape.md §13.11)。値の意味とブラシの振る舞いを決める。
    /// 格納は WorldData のペイントスロット(u8 × 4 = GPU 行 10..13)で、型は「スロットをどう読むか」。
    /// </summary>
    public enum TerrainAttributeKind : byte
    {
        /// <summary>0..1 の重み(密度・摩耗・変化量など)。ブラシは足す / 引く(Decima の Placement_* / UE のレイヤー重み)。</summary>
        Weight = 0,
        /// <summary>カテゴリ ID(0..255。エコトープ / 表面種別)。ブラシは硬い縁で値を置く / 消す(0)。</summary>
        Id = 1,
        /// <summary>方向(XZ 単位ベクトル → RG8 = 2 スロット)。ブラシはストロークの向きを塗る(Decima の Water_Flow / Flow ブラシ)。</summary>
        Vector2 = 2,
    }

    /// <summary>1 つの属性(名前・型・スロット)。Vector2 は Slot と Slot+1 を占める。</summary>
    public sealed class TerrainAttribute
    {
        private Guid _id;

        /// <summary>
        /// Field の安定 ID(Docs/Design/TerrainFields.md §2。地形のスタックの行・参照はこれで持つ)。ファイルに無ければ名前から決定的に作り、
        /// 保存で固定される(以後は名前を変えても変わらない)。
        /// </summary>
        [Browsable(false)]
        public Guid Id
        {
            get => _id != Guid.Empty ? _id : NameGuid(Name);
            set => _id = value;
        }

        /// <summary>
        /// <see cref="Id"/> の保存形(プロジェクト設定 = TOML に残すため。Guid は設定の型に無いので文字列)。画面では読み取り専用。
        /// まだ決まっていない間は空(= 既定値)。空の既定値を持つので、設定画面で要素を足しても既定の ID が写らない
        /// (最初に名前が付いた時点で <see cref="Name"/> が決める)。
        /// </summary>
        [DisplayName("ID")]
        [Description("固定の ID(最初に名前を付けたときに決まり、名前を変えても変わらない。地形のスタックの行はこれで属性を指す)")]
        [ReadOnly(true)]
        [JsonIgnore]
        public string IdText
        {
            get => _id == Guid.Empty ? string.Empty : _id.ToString("D");
            set
            {
                if (Guid.TryParse(value, out Guid parsed))
                {
                    _id = parsed;
                }
            }
        }

        /// <summary>名前から決定的な Guid(ID を持たない表を読んだとき・既定表)。</summary>
        public static Guid NameGuid(string? name)
        {
            byte[] hash = System.Security.Cryptography.MD5.HashData(System.Text.Encoding.UTF8.GetBytes("zen.terrain.field:" + (name ?? string.Empty)));
            return new Guid(hash);
        }

        private string _name = string.Empty;

        /// <summary>名前。ID がまだ決まっていなければ、最初に付いた名前から決める(以後の改名では変えない)。</summary>
        [DisplayName("名前")]
        [Description("配置グラフ / ブラシが参照する名前(一意)")]
        public string Name
        {
            get => _name;
            set
            {
                _name = value ?? string.Empty;
                if (_id == Guid.Empty && !string.IsNullOrWhiteSpace(_name))
                {
                    _id = NameGuid(_name);
                }
            }
        }

        [DisplayName("型")]
        [Description("Weight = 0..1 の重み / Id = カテゴリ番号 / Vector2 = 方向(2 スロット)")]
        public TerrainAttributeKind Kind { get; set; } = TerrainAttributeKind.Weight;

        [DisplayName("スロット")]
        [Description("WorldData のペイントスロット 0..3(Vector2 は 2 つ使う)")]
        public int Slot { get; set; }

        [DisplayName("既定値")]
        [Description("塗られていない場所の値(0..255。Vector2 は両成分)")]
        public int Default { get; set; }

        [DisplayName("説明")]
        public string Description { get; set; } = string.Empty;

        [JsonIgnore]
        [Browsable(false)]
        public int SlotCount => Kind == TerrainAttributeKind.Vector2 ? 2 : 1;

        [JsonIgnore]
        [Browsable(false)]
        public bool IsValid => !string.IsNullOrWhiteSpace(Name) && Slot >= 0 && Slot + SlotCount <= TerrainAttributeTable.PaintSlotCount;

        public TerrainAttribute Clone() => (TerrainAttribute)MemberwiseClone();

        /// <summary>名前から作った ID を実体化する(読み込み直後。以後の改名で ID が変わらないように)。</summary>
        public void FixId() => _id = Id;
    }

    /// <summary>
    /// 属性表 = プロジェクトで 1 つ(UE のレイヤー情報 / Decima のデータ層定義が全体で共有されるのと同じ)。
    /// 地形アセットはスロットの bulk だけを持ち、名前と型はここで解決する(配置グラフは名前で参照 → cook 時にスロットへ)。
    /// 既定 = Density / Wear / Variation / Custom(Weight × 4)= 従来の 4 枚と互換。
    /// </summary>
    public sealed class TerrainAttributeTable
    {
        /// <summary>WorldData のペイントスロット数(product の paint0..3 / GPU 行 10..13)。</summary>
        public const int PaintSlotCount = 4;
        /// <summary>ペイントスロット 0 の GPU 行(TerrainWorldDataSlot.Paint0 / PlacementWorldDataLayer.Paint0)。</summary>
        public const int GpuSlotBase = 10;

        public List<TerrainAttribute> Attributes { get; set; } = new();

        public static TerrainAttributeTable CreateDefault() => WithFixedIds(new()
        {
            Attributes =
            {
                new TerrainAttribute { Name = "Density", Slot = 0, Description = "植生の密度(配置の viability に乗る)" },
                new TerrainAttribute { Name = "Wear", Slot = 1, Description = "摩耗 / 踏み跡(地表の合成・草の抑制)" },
                new TerrainAttribute { Name = "Variation", Slot = 2, Description = "種のばらつき(色 / 種選択)" },
                new TerrainAttribute { Name = "Custom", Slot = 3, Description = "自由用途" },
            },
        });

        private static TerrainAttributeTable WithFixedIds(TerrainAttributeTable table)
        {
            table.FixIds();
            return table;
        }

        /// <summary>ID → 属性(無ければ null)。</summary>
        public TerrainAttribute? FindById(Guid id)
        {
            foreach (TerrainAttribute a in Attributes)
            {
                if (a.Id == id)
                {
                    return a;
                }
            }
            return null;
        }

        public TerrainAttribute? Find(string? name)
        {
            if (string.IsNullOrEmpty(name))
            {
                return null;
            }
            foreach (TerrainAttribute a in Attributes)
            {
                if (string.Equals(a.Name, name, StringComparison.Ordinal))
                {
                    return a;
                }
            }
            return null;
        }

        /// <summary>名前 → ペイントスロット(Vector2 は component 0 = x / 1 = y)。無ければ false。</summary>
        public bool TryResolveSlot(string? name, int component, out int paintSlot)
        {
            TerrainAttribute? a = Find(name);
            if (a == null || !a.IsValid)
            {
                paintSlot = -1;
                return false;
            }
            paintSlot = a.Slot + (a.Kind == TerrainAttributeKind.Vector2 ? Math.Clamp(component, 0, 1) : 0);
            return true;
        }

        /// <summary>名前 → GPU 行 / 配置グラフの層 index(Paint0 = 10 起点)。</summary>
        public bool TryResolveLayer(string? name, int component, out int layer)
        {
            bool ok = TryResolveSlot(name, component, out int slot);
            layer = ok ? GpuSlotBase + slot : -1;
            return ok;
        }

        /// <summary>スロットを占める属性(無ければ null)。Vector2 は 2 スロットとも同じ属性。</summary>
        public TerrainAttribute? AttributeOfSlot(int paintSlot)
        {
            foreach (TerrainAttribute a in Attributes)
            {
                if (a.IsValid && paintSlot >= a.Slot && paintSlot < a.Slot + a.SlotCount)
                {
                    return a;
                }
            }
            return null;
        }

        /// <summary>スロットの表示名(属性名。Vector2 は ".x" / ".y"、未割り当ては "Paint{n}")。</summary>
        public string SlotDisplayName(int paintSlot)
        {
            TerrainAttribute? a = AttributeOfSlot(paintSlot);
            if (a == null)
            {
                return $"Paint{paintSlot}";
            }
            return a.Kind == TerrainAttributeKind.Vector2 ? a.Name + (paintSlot == a.Slot ? ".x" : ".y") : a.Name;
        }

        /// <summary>矛盾の一覧(名前の重複・空・スロット範囲外・スロットの重なり)。空 = 正常。</summary>
        public List<string> Validate()
        {
            var errors = new List<string>();
            var names = new HashSet<string>(StringComparer.Ordinal);
            var ids = new HashSet<Guid>();
            var owner = new TerrainAttribute?[PaintSlotCount];
            foreach (TerrainAttribute a in Attributes)
            {
                if (!ids.Add(a.Id))
                {
                    errors.Add($"属性 \"{a.Name}\" の ID が他の属性と重複しています");
                }
                if (string.IsNullOrWhiteSpace(a.Name))
                {
                    errors.Add("名前が空の属性があります");
                    continue;
                }
                if (!names.Add(a.Name))
                {
                    errors.Add($"属性名 \"{a.Name}\" が重複しています");
                }
                if (a.Slot < 0 || a.Slot + a.SlotCount > PaintSlotCount)
                {
                    errors.Add($"属性 \"{a.Name}\" のスロット {a.Slot}(+{a.SlotCount - 1})が 0..{PaintSlotCount - 1} の外です");
                    continue;
                }
                for (int s = a.Slot; s < a.Slot + a.SlotCount; s++)
                {
                    if (owner[s] != null)
                    {
                        errors.Add($"スロット {s} を \"{owner[s]!.Name}\" と \"{a.Name}\" が取り合っています");
                    }
                    owner[s] = a;
                }
            }
            return errors;
        }

        /// <summary>全属性の ID を実体化する(<see cref="TerrainAttribute.FixId"/>)。</summary>
        public void FixIds()
        {
            foreach (TerrainAttribute a in Attributes)
            {
                a.FixId();
            }
        }

        public TerrainAttributeTable Clone()
        {
            var copy = new TerrainAttributeTable();
            foreach (TerrainAttribute a in Attributes)
            {
                copy.Attributes.Add(a.Clone());
            }
            return copy;
        }
    }

    /// <summary>
    /// 属性表のプロジェクト設定(<c>&lt;Project&gt;/Config/Terrain.toml</c>。ほかのプロジェクト設定と同じ仕組み = Project Settings の
    /// 「制作・cook」の見出しに「地形の属性」のページとして出る)。既定 = <see cref="TerrainAttributeTable.CreateDefault"/>。
    /// </summary>
    [SettingsFile(SettingsFileType.PerProject, FileName = FileName)]
    [SettingsUsage(SettingsUsage.Cook)] // cook が地形の Field の計画に使う(産物が変わる)。ゲームは読まない
    public sealed class TerrainAttributeSettings : ISettingsUIProvider
    {
        public const string FileName = "Terrain";
        public const string CategoryName = "ペイントスロット 0..3";

        public string SettingsTitle => "地形の属性";

        [Category(CategoryName)]
        [DisplayName("属性")]
        [TitleProperty(nameof(TerrainAttribute.Name))] // 要素見出し = [i] 名前
        [Description("全地形で共通。配置グラフの WorldData ノードと塗るブラシはこの名前で引く。名前 / 型(Weight = 重み, Id = カテゴリ, " +
            "Vector2 = 方向 2 スロット)/ スロット 0..3 / 既定値。名前は一意、スロットは重ならないこと(通らない表は使われず、Terrain パネルに理由が出る)")]
        public List<TerrainAttribute> Attributes { get; set; } = TerrainAttributeTable.CreateDefault().Attributes;
    }

    /// <summary>
    /// プロジェクトの属性表の窓口(読み手 = ブラシ・配置グラフの cook・パネル・CLI。プロセスで 1 つ)。
    /// 保存先は <see cref="TerrainAttributeSettings"/>(プロジェクト設定の TOML)。プロジェクトが無い / 表が無い = 既定表。
    /// </summary>
    public static class TerrainAttributes
    {
        private static readonly object Gate = new();
        private static readonly JsonSerializerOptions Json = new()
        {
            WriteIndented = true,
            Converters = { new JsonStringEnumConverter() },
        };
        private static TerrainAttributeTable? _current;
        private static string? _loadedFrom;
        private static string _loadError = string.Empty;

        /// <summary>表が差し替わった / 保存された。</summary>
        public static event Action? Changed;

        /// <summary>
        /// 設定の表が検証に通らなかったときの理由(空 = 正常)。通らない表は使わず、直前の表(初回なら既定表)を使い続ける。
        /// </summary>
        public static string LoadError
        {
            get
            {
                _ = Current;
                lock (Gate)
                {
                    return _loadError;
                }
            }
        }

        /// <summary>プロジェクトの属性表(初回アクセスで読む。無ければ既定)。</summary>
        public static TerrainAttributeTable Current
        {
            get
            {
                lock (Gate)
                {
                    string? configDir = ConfigDir;
                    if (_current == null || !string.Equals(_loadedFrom, configDir, StringComparison.OrdinalIgnoreCase))
                    {
                        TerrainAttributeTable loaded = Load(configDir, out string error);
                        _loadError = error;
                        _current = error.Length == 0 ? loaded : _current ?? TerrainAttributeTable.CreateDefault();
                        _loadedFrom = configDir;
                    }
                    return _current;
                }
            }
        }

        /// <summary>表のファイル(<c>Config/Terrain.toml</c>)。cook が依存として記録する / 操作(op)の応答に出す。プロジェクト無しは null。</summary>
        public static string? SourceFilePath =>
            ConfigDir is { } configDir ? ConfigService.ProjectFileOf(configDir, typeof(TerrainAttributeSettings)) : null;

        /// <summary>プロジェクトの Config ディレクトリ(プロジェクト無しは null = 既定表のみ)。</summary>
        public static string? ConfigDir =>
            EditorPaths.HasProject ? PathHelper.Combine(EditorPaths.ProjectDir, "Config") : null;

        /// <summary>表を差し替えて保存する(検証に通らなければ例外)。テストはプロジェクト無しで <see cref="Override"/> を使う。</summary>
        public static void Save(TerrainAttributeTable table)
        {
            List<string> errors = table.Validate();
            if (errors.Count > 0)
            {
                throw new InvalidOperationException(string.Join("; ", errors));
            }
            string? configDir = ConfigDir;
            lock (Gate)
            {
                if (configDir != null)
                {
                    table.FixIds();
                    ConfigFor(configDir).Save(new TerrainAttributeSettings { Attributes = table.Clone().Attributes });
                }
                _current = table;
                _loadedFrom = configDir;
                _loadError = string.Empty;
            }
            Changed?.Invoke();
        }

        /// <summary>テスト / 一時的な差し替え(ファイルには書かない)。null = 次のアクセスで読み直す。</summary>
        public static void Override(TerrainAttributeTable? table)
        {
            lock (Gate)
            {
                _current = table;
                _loadedFrom = table != null ? ConfigDir : null;
                _loadError = string.Empty;
            }
            Changed?.Invoke();
        }

        /// <summary>
        /// 設定から読み直す(設定ウィンドウで保存されたとき等)。通らない表なら直前の表を使い続け、<see cref="LoadError"/> に理由。
        /// </summary>
        public static void Reload()
        {
            lock (Gate)
            {
                _loadedFrom = "\0reload"; // 次のアクセスで読み直す(直前の表は通らなかったときの控えとして残す)
            }
            _ = Current;
            Changed?.Invoke();
        }

        /// <summary>Config ディレクトリの表を読む(設定の TOML。無ければ既定表)。</summary>
        public static TerrainAttributeTable Load(string? configDir, out string error)
        {
            error = string.Empty;
            if (configDir == null)
            {
                return TerrainAttributeTable.CreateDefault();
            }
            var table = new TerrainAttributeTable { Attributes = ConfigFor(configDir).Load<TerrainAttributeSettings>().Attributes };
            if (table.Attributes.Count == 0)
            {
                table = TerrainAttributeTable.CreateDefault();
            }
            table.FixIds();
            List<string> errors = table.Validate();
            if (errors.Count > 0)
            {
                error = string.Join(" / ", errors);
            }
            return table;
        }

        // プロジェクト単位の設定だけを読み書きする設定サービス(ユーザー層は使わない = PerProject は Config の TOML が書き込み先)。
        private static ConfigService ConfigFor(string configDir) =>
            new(ConfigService.ProjectFileOf(configDir, typeof(TerrainAttributeSettings)), projectConfigDir: configDir);

        public static string Serialize(TerrainAttributeTable table) => JsonSerializer.Serialize(table, Json);

        public static TerrainAttributeTable? Deserialize(string json)
        {
            try
            {
                TerrainAttributeTable? table = JsonSerializer.Deserialize<TerrainAttributeTable>(json, Json);
                table?.FixIds();
                return table;
            }
            catch (JsonException)
            {
                return null;
            }
        }
    }
}
