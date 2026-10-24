using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// オブジェクト参照(Entity / コンポーネント)の **identity**。エディタではこの値が正本で、
    /// セッションの <c>EntityId</c> や実体は「解決結果」にすぎない(<c>Docs/Design/EntityReference.md</c> §3)。
    ///
    /// <para>
    /// 構成 = <b>インスタンス id の連鎖(= その個体を定義したドキュメントのスコープ)+ そのドキュメントでの id</b>。
    /// 値は **それを保存しているドキュメントのスコープ**で書く(同じドキュメントが定義した個体 = 連鎖なし)。
    /// Prefab テンプレートの中の値は、インスタンス化のときにインスタンスの連鎖が前置される(<see cref="Prepend"/>)。
    /// </para>
    ///
    /// <para>
    /// **コンポーネントは所有 Entity にぶら下げない。** スコープは「そのコンポーネントを**追加したドキュメント**」で決まる
    /// (所有 Entity のスコープから推測しない)。同じ Entity に、テンプレート由来・外側の Prefab が足したもの・レベルが足したものが
    /// 同じ番号で並んでも、定義元のスコープが違うので衝突しない。所有 Entity は解決のときに索引から分かる。
    /// </para>
    ///
    /// <para>
    /// 文字列表現(プロパティ値はこの文字列で持つ = 既存の値モデル・Undo・保存・差分にそのまま乗る):
    /// <list type="bullet">
    /// <item>Entity: <c>"12"</c> = このドキュメントの Entity 12 / <c>"7/2"</c> = インスタンス 7 の要素 2 / <c>"7/3/2"</c> = ネスト。
    /// 最後の区間が Entity、それより前は全てインスタンス</item>
    /// <item>コンポーネント: <c>"#5"</c> = このドキュメントが定義したコンポーネント 5 / <c>"7/#5"</c> = インスタンス 7 の Prefab が
    /// 定義した 5 / <c>"7/3/#5"</c> = ネスト。<c>#</c> の前は全てインスタンス(空か、<c>/</c> で終わる)</item>
    /// <item>空文字 = 参照なし</item>
    /// </list>
    /// 旧形式 <c>"7/2#5"</c>(Entity のパス + コンポーネント id)は**読まない**(<see cref="TryParse"/> が偽)。定義元を値から
    /// 証明できない(テンプレート由来か、外側が足したものか)ので推測で読み替えない = 値はそのまま保持され、未解決として扱われる。
    /// </para>
    ///
    /// <para>
    /// <c>TargetRef</c>(上書きの宛先)とは**別の型**だが、個体の指し方(定義元のスコープ + id)は同じ。
    /// </para>
    /// </summary>
    public readonly struct SceneObjectRef : IEquatable<SceneObjectRef>
    {
        private readonly ulong[]? _instances;

        /// <summary>Entity への参照。</summary>
        public SceneObjectRef(IReadOnlyList<ulong>? instances, ulong entity)
            : this(instances, entity, 0)
        {
        }

        private SceneObjectRef(IReadOnlyList<ulong>? instances, ulong entity, ulong component)
        {
            _instances = instances is { Count: > 0 } ? instances.ToArray() : null;
            Entity = entity;
            Component = component;
        }

        /// <summary>コンポーネントへの参照(<paramref name="scope"/> = そのコンポーネントを定義したドキュメントのスコープ)。</summary>
        public static SceneObjectRef ForComponent(IReadOnlyList<ulong>? scope, ulong component) =>
            component == 0 ? default : new SceneObjectRef(scope, 0, component);

        /// <summary>参照なし。</summary>
        public static SceneObjectRef None => default;

        /// <summary>インスタンス id の連鎖(外側 → 内側)= 個体を定義したドキュメントのスコープ。このドキュメントの個体は空。</summary>
        public IReadOnlyList<ulong> Instances => _instances ?? Array.Empty<ulong>();

        /// <summary>定義元のドキュメントでの Entity id(コンポーネントへの参照 / 参照なしは 0)。</summary>
        public ulong Entity { get; }

        /// <summary>定義元のドキュメントでのコンポーネント id(Entity への参照 / 参照なしは 0)。</summary>
        public ulong Component { get; }

        public bool IsValid => Entity != 0 || Component != 0;

        public bool IsComponent => Component != 0;

        /// <summary>
        /// 連鎖を前置する(テンプレートのスコープで書かれた値を、それを置いているドキュメントのスコープへ持ち上げる)。
        /// 参照なしはそのまま。
        /// </summary>
        public SceneObjectRef Prepend(IReadOnlyList<ulong> scope)
        {
            if (!IsValid || scope.Count == 0)
            {
                return this;
            }
            var chain = new ulong[scope.Count + Instances.Count];
            for (int i = 0; i < scope.Count; i++)
            {
                chain[i] = scope[i];
            }
            for (int i = 0; i < Instances.Count; i++)
            {
                chain[scope.Count + i] = Instances[i];
            }
            return new SceneObjectRef(chain, Entity, Component);
        }

        /// <summary>スコープ(インスタンスの連鎖)を <c>"7/3"</c> の形で(このドキュメントの個体は空文字)。</summary>
        public string ScopePath => string.Join('/', Instances.Select(v => v.ToString(CultureInfo.InvariantCulture)));

        /// <summary>
        /// 個体のキー(文字列表現と同じ)。Entity = <c>"7/3/2"</c> / コンポーネント = <c>"7/3/#5"</c>。索引・対応表のキーに使う。
        /// </summary>
        public string Key => ToString();

        public override string ToString()
        {
            if (!IsValid)
            {
                return string.Empty;
            }
            string scope = ScopePath;
            string leaf = IsComponent
                ? "#" + Component.ToString(CultureInfo.InvariantCulture)
                : Entity.ToString(CultureInfo.InvariantCulture);
            return scope.Length == 0 ? leaf : $"{scope}/{leaf}";
        }

        /// <summary>スコープ文字列(<c>"7/3"</c> / 空)とコンポーネント id からキーを作る(<see cref="Key"/> と同じ形)。</summary>
        public static string ComponentKey(string scopePath, ulong component) =>
            string.IsNullOrEmpty(scopePath)
                ? "#" + component.ToString(CultureInfo.InvariantCulture)
                : $"{scopePath}/#{component.ToString(CultureInfo.InvariantCulture)}";

        /// <summary>空 / null は「参照なし」として成功する。形式が壊れていれば false。</summary>
        public static bool TryParse(string? text, out SceneObjectRef value)
        {
            value = default;
            if (string.IsNullOrWhiteSpace(text))
            {
                return true;
            }
            ReadOnlySpan<char> span = text.AsSpan().Trim();
            ulong component = 0;
            int hash = span.IndexOf('#');
            if (hash >= 0)
            {
                if (!ulong.TryParse(span[(hash + 1)..], NumberStyles.None, CultureInfo.InvariantCulture, out component)
                    || component == 0)
                {
                    return false;
                }
                // '#' の前はスコープ = 空か、'/' で終わる。数字で終わるのは旧形式(Entity のパス + '#')= 読まない。
                if (hash > 0 && (hash == 1 || span[hash - 1] != '/'))
                {
                    return false;
                }
                span = hash > 0 ? span[..(hash - 1)] : ReadOnlySpan<char>.Empty;
            }
            var parts = new List<ulong>();
            if (!span.IsEmpty)
            {
                foreach (Range range in SplitSlash(span))
                {
                    if (!ulong.TryParse(span[range], NumberStyles.None, CultureInfo.InvariantCulture, out ulong part) || part == 0)
                    {
                        return false;
                    }
                    parts.Add(part);
                }
            }
            if (component != 0)
            {
                value = ForComponent(parts, component);
                return true;
            }
            if (parts.Count == 0)
            {
                return false;
            }
            ulong entity = parts[^1];
            parts.RemoveAt(parts.Count - 1);
            value = new SceneObjectRef(parts, entity);
            return true;
        }

        public static SceneObjectRef Parse(string? text) =>
            TryParse(text, out SceneObjectRef value) ? value : throw new FormatException($"SceneObjectRef: '{text}'");

        private static List<Range> SplitSlash(ReadOnlySpan<char> span)
        {
            var ranges = new List<Range>();
            int start = 0;
            for (int i = 0; i <= span.Length; i++)
            {
                if (i == span.Length || span[i] == '/')
                {
                    ranges.Add(new Range(start, i));
                    start = i + 1;
                }
            }
            return ranges;
        }

        public bool Equals(SceneObjectRef other) =>
            Entity == other.Entity && Component == other.Component && Instances.SequenceEqual(other.Instances);

        public override bool Equals(object? obj) => obj is SceneObjectRef other && Equals(other);

        public override int GetHashCode()
        {
            var hash = new HashCode();
            foreach (ulong instance in Instances)
            {
                hash.Add(instance);
            }
            hash.Add(Entity);
            hash.Add(Component);
            return hash.ToHashCode();
        }

        public static bool operator ==(SceneObjectRef left, SceneObjectRef right) => left.Equals(right);

        public static bool operator !=(SceneObjectRef left, SceneObjectRef right) => !left.Equals(right);
    }
}
