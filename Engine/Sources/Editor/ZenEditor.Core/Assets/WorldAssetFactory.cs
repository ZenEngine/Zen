using System;


namespace ZenEditor.Core.Assets
{
    public class WorldAssetFactory : AssetFactory<WorldAsset>
    {
        public override WorldAsset CreateAsset()
        {
            return new WorldAsset();
        }
    }
}
