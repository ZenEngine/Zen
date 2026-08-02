using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel.Customization
{
    /// <summary>
    /// モジュールが宣言する customization 1 件。<b>RegisterServices 時に DI へ入れる</b>
    /// (<c>services.AddSingleton&lt;IDetailCustomizationRegistration, X&gt;()</c>)。
    ///
    /// <para>
    /// <see cref="Core.Modules.IModuleContribution"/> で後から登録してはいけない —
    /// DetailPanelViewModel は解決された瞬間に初回ビルドするが、contribution の実行はその後。
    /// 宣言的に DI へ入れておけばレジストリ構築時に全件揃う。
    /// </para>
    /// <para>
    /// 1 クラス 1 登録が規範。同じクラスを複数モジュールが拡張したい場合は基底クラスへ登録する
    /// (継承チェーン合成で両方走る)。重複登録は警告して先着を採る(DI 列挙順 = モジュール名の
    /// アルファベット順であり、「後勝ち」に意味のある順序ではないため)。
    /// </para>
    /// </summary>
    public interface IDetailCustomizationRegistration
    {
        /// <summary>対象クラスの Id(<see cref="ZnClass.Id"/>)。派生クラスにも継承チェーン経由で効く。</summary>
        TypeId ClassId { get; }

        /// <summary>
        /// customization を生成する。<b>Resolve のたびに新しいインスタンス</b>が要る —
        /// パネルは複数窓で同時に生きるため、状態を持つ共有インスタンスは窓をまたいで漏れる。
        /// </summary>
        IDetailCustomization Create();
    }

    /// <summary>登録済み customization をクラス集合から解決する(構築後は不変)。</summary>
    public interface IDetailCustomizationRegistry
    {
        /// <summary>
        /// 適用する customization を<b>基底→派生</b>の順で返す。
        /// 複数選択(<paramref name="classes"/> が 2 つ以上)は各クラスの継承チェーンの<b>積集合</b> —
        /// 全対象に共通する基底の customization だけが走る(共通フィールドの積集合と同じ理屈)。
        /// 毎回新しいインスタンスを生成して返す。
        /// </summary>
        IReadOnlyList<IDetailCustomization> Resolve(IReadOnlyList<ZnClass> classes);
    }

    /// <summary>
    /// <see cref="IDetailCustomizationRegistry"/> の実装。構築時に登録宣言を全件取り込み、以後不変。
    /// </summary>
    public sealed class DetailCustomizationRegistry : IDetailCustomizationRegistry
    {
        private readonly TypeRegistry? _registry;
        private readonly Dictionary<TypeId, IDetailCustomizationRegistration> _byClass = new();

        /// <param name="registry">継承チェーン解決用。null なら完全一致のみ(基底クラス登録が派生に効かない)。</param>
        public DetailCustomizationRegistry(
            TypeRegistry? registry, IEnumerable<IDetailCustomizationRegistration> registrations)
        {
            _registry = registry;
            foreach (IDetailCustomizationRegistration registration in registrations)
            {
                // 重複は警告 + 先着優先(列挙順に意味が無いので「後勝ち」にしない)。
                if (!_byClass.TryAdd(registration.ClassId, registration))
                {
                    Debug.WriteLine(
                        $"[DetailCustomization] クラス '{registration.ClassId}' への登録が重複しています" +
                        $"({registration.GetType().Name} は無視。1 クラス 1 登録・共有したければ基底クラスへ)。");
                }
            }
        }

        public IReadOnlyList<IDetailCustomization> Resolve(IReadOnlyList<ZnClass> classes)
        {
            if (classes.Count == 0 || _byClass.Count == 0)
            {
                return Array.Empty<IDetailCustomization>();
            }

            // 先頭クラスのチェーン(基底→派生)を軸に、複数選択なら他クラスのチェーンとの積集合を取る。
            List<TypeId> chain = ChainOf(classes[0]);
            for (int i = 1; i < classes.Count; i++)
            {
                var other = new HashSet<TypeId>(ChainOf(classes[i]));
                chain.RemoveAll(id => !other.Contains(id));
            }

            var result = new List<IDetailCustomization>();
            foreach (TypeId id in chain)
            {
                if (_byClass.TryGetValue(id, out IDetailCustomizationRegistration? registration))
                {
                    result.Add(registration.Create());
                }
            }
            return result;
        }

        /// <summary>継承チェーンを基底→派生の順で返す(TypeRegistry.GetAllFields と同じ walk)。</summary>
        private List<TypeId> ChainOf(ZnClass cls)
        {
            var chain = new List<TypeId>();
            for (ZnClass? current = cls;
                 current != null;
                 current = current.BaseId is { } baseId ? _registry?.FindClass(baseId) : null)
            {
                chain.Add(current.Id);
                if (chain.Count > 64)
                {
                    break; // 循環 BaseId の保険(スキーマ異常でハングしない)
                }
            }
            chain.Reverse(); // 基底が先
            return chain;
        }
    }
}
