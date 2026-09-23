using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;

namespace ZenEditor.ScriptData
{
    /// <summary>
    /// ScriptData 資産の編集表現(Docs/Design/ScriptData.md §4)。「どのクラスか」(<see cref="TypeName"/> = C# の完全名)と
    /// 「値」(<see cref="Values"/> = [ZnProperty] フィールドの ZTFS v2)の組。クラスはランタイムだけが読み込み、エディタは
    /// スクリプト型 schema から形を知って値を編集する。
    /// <list type="bullet">
    ///   <item>値が空 = すべてクラスの既定値(C# の初期化子)。</item>
    ///   <item>値の中のアセット参照は <see cref="References"/> に写しておく(ZTFS のバイト列は保存時の依存収集に乗らないため。
    ///     参照の追跡・置換・cook の依存がこれを見る)。値を変えるときは <see cref="SetValues"/> を通す。</item>
    ///   <item>型は作成時に決め、後から変えない(別の型にしたいなら作り直す)。</item>
    /// </list>
    /// </summary>
    [AssetType("Zen.ScriptData")]
    public sealed class ScriptDataAsset : Asset
    {
        /// <summary>C# ScriptData の基底の完全名(schema の型名)。</summary>
        public const string BaseTypeName = "ZenManaged.ScriptData";

        /// <summary>クラスの正典名(C# の完全名)。</summary>
        [ZnProperty] public string TypeName { get; set; } = string.Empty;

        /// <summary>[ZnProperty] フィールドの値(ZTFS v2。空 = 全部既定値)。</summary>
        [ZnProperty] public byte[] Values { get; set; } = Array.Empty<byte>();

        /// <summary>値が参照するアセット(<see cref="Values"/> から抽出した写し)。</summary>
        [ZnProperty] public List<AssetId> References { get; set; } = new();

        /// <summary>値を差し替え、参照の写しを取り直す。</summary>
        public void SetValues(byte[] values)
        {
            Values = values ?? Array.Empty<byte>();
            References = Values.Length == 0
                ? new List<AssetId>()
                : AssetReferenceScanner.ScanPayload(Values).OrderBy(static id => id.ToString(), StringComparer.Ordinal).ToList();
        }
    }

    /// <summary>ScriptData のクラスの列挙と値の読み書き(schema = スクリプト型の型レジストリ)。</summary>
    public static class ScriptDataTypes
    {
        /// <summary>作れる ScriptData のクラス(作成メニューのあるものを先に、次に名前順)。</summary>
        public static IReadOnlyList<ZnClass> Candidates(TypeRegistry registry)
            => TypeReferences.Candidates(registry, ScriptDataAsset.BaseTypeName)
                .Where(static c => c.Name != ScriptDataAsset.BaseTypeName)
                .OrderBy(static c => c.CreateMenu == null ? 1 : 0)
                .ThenBy(static c => c.CreateMenu ?? c.Name, StringComparer.Ordinal)
                .ToList();

        /// <summary>asset のクラスを引く(旧名も引ける。見つからない・ScriptData の派生でない = null)。</summary>
        public static ZnClass? ResolveClass(TypeRegistry registry, string typeName)
            => registry.FindClass(typeName) is { } cls && TypeReferences.DerivesFrom(registry, cls, ScriptDataAsset.BaseTypeName)
                ? cls
                : null;

        /// <summary>値を編集用の <see cref="StructValue"/> へ起こす(既定値 → 保存値の順に重ねる)。</summary>
        public static StructValue Decode(TypeRegistry registry, ZnClass cls, byte[] values)
        {
            StructValue document = DefaultValues.ForClass(registry, cls);
            if (values.Length > 0)
            {
                StructValueTaggedCodec.Decode(values, cls, document, registry);
            }
            return document;
        }

        /// <summary>編集結果を ZTFS へ(schema にあるフィールドだけ)。</summary>
        public static byte[] Encode(TypeRegistry registry, ZnClass cls, StructValue document)
            => StructValueTaggedCodec.Encode(cls, document, registry);
    }

    /// <summary>"New > Script Data" の作成オプション。型の選択画面(<see cref="IScriptDataTypePicker"/>)が埋める。</summary>
    public sealed class ScriptDataCreateOptions
    {
        /// <summary>作るクラスの正典名。空なら作らない(選択を取り消した)。</summary>
        public string TypeName { get; set; } = string.Empty;
    }

    /// <summary>型の選択画面の契約(UI はエディタ側 <c>ZenEditor.ScriptDataEditor</c> が実装して DI 登録する)。false = キャンセル。</summary>
    public interface IScriptDataTypePicker
    {
        Task<bool> PickAsync(ScriptDataCreateOptions options, string targetFolderVirtual);
    }

    /// <summary>
    /// ScriptData 資産を作る。作成時にクラスを選ぶ(選択画面が無い構成=ヘッドレスではオプションの型名をそのまま使う)。
    /// 値は空(= クラスの既定値)で作る。
    /// </summary>
    public sealed class ScriptDataFactory : IAssetFactory
    {
        private readonly IScriptDataTypePicker? _picker;

        public ScriptDataFactory(IScriptDataTypePicker? picker = null) => _picker = picker;

        public object? CreateDefaultOptions() => new ScriptDataCreateOptions();

        public async Task<bool> ConfigureAsync(object? options, string targetFolderVirtual)
        {
            if (options is not ScriptDataCreateOptions o)
            {
                return false;
            }
            if (_picker != null && !await _picker.PickAsync(o, targetFolderVirtual))
            {
                return false;
            }
            return !string.IsNullOrEmpty(o.TypeName); // 型の無い ScriptData は作らない
        }

        public Asset Create(object? options) => new ScriptDataAsset
        {
            TypeName = (options as ScriptDataCreateOptions)?.TypeName ?? string.Empty,
        };
    }
}
