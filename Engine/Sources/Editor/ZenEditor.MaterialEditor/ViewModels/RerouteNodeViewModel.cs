using ZenEditor.MaterialEditor.Model;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>Reroute(中継点)の VM。見た目は小さなドットで描く型マーカー(配線は In/Out で行う)。</summary>
    public sealed class RerouteNodeViewModel : MaterialNodeViewModel
    {
        public RerouteNodeViewModel(MaterialNode model) : base(model)
        {
        }
    }
}
