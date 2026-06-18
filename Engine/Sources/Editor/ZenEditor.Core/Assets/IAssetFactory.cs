using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using System.Threading.Tasks;

namespace ZenEditor.Core.Assets
{
    public interface IAssetFactory<out T> where T : IAsset
    {
    }
}
