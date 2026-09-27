using System;
using System.Collections.Generic;

namespace ZenEditor.EffectEditor.ViewModels
{
    /// <summary>
    /// プレビューの Hide / Solo(EffectSystem.md §6)。**保存されない作業状態**: 描画だけを絞り、シミュレーションと Channel への出力は
    /// 続く(表示を整理しても別の Part の挙動は変わらない)。鍵 = Part の Id か参照の Id(参照は展開した Part 全部に効く)。
    /// ランタイムへは cook 産物の Part 番号ごとの「隠す」印(<see cref="Mask"/>)で送る。
    /// </summary>
    public sealed class EffectPreviewVisibility
    {
        private readonly HashSet<Guid> _hidden = new();

        public Guid? Solo { get; private set; }

        public IReadOnlyCollection<Guid> Hidden => _hidden;

        /// <summary>変わった(ランタイムへ送る・行の印を更新する)。</summary>
        public event Action? Changed;

        public bool IsHidden(Guid id) => _hidden.Contains(id);

        public bool IsSolo(Guid id) => Solo == id;

        /// <summary>この鍵は描かれるか(Hide / Solo を合わせた結果)。</summary>
        public bool IsVisible(Guid id) => !_hidden.Contains(id) && (Solo == null || Solo == id);

        public void SetHidden(Guid id, bool hidden)
        {
            if (hidden ? _hidden.Add(id) : _hidden.Remove(id))
            {
                Changed?.Invoke();
            }
        }

        /// <summary>Solo = これだけ描く(もう一度で解除)。</summary>
        public void SetSolo(Guid id, bool solo)
        {
            Guid? next = solo ? id : Solo == id ? null : Solo;
            if (next != Solo)
            {
                Solo = next;
                Changed?.Invoke();
            }
        }

        public void Clear()
        {
            if (_hidden.Count == 0 && Solo == null)
            {
                return;
            }
            _hidden.Clear();
            Solo = null;
            Changed?.Invoke();
        }

        /// <summary>cook 産物の Part ごとの印(1 = 隠す)。owners = Part 番号 → 持ち主の鍵(Part の Id / 参照の Id)。全部描くなら空。</summary>
        public byte[] Mask(IReadOnlyList<Guid> owners)
        {
            if (_hidden.Count == 0 && Solo == null)
            {
                return Array.Empty<byte>();
            }
            var mask = new byte[owners.Count];
            for (int i = 0; i < owners.Count; i++)
            {
                mask[i] = IsVisible(owners[i]) ? (byte)0 : (byte)1;
            }
            return mask;
        }
    }
}
