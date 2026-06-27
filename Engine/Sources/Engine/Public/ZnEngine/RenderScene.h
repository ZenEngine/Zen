#pragma once
#include <vector>

namespace zen
{
	class IRenderFeature;

	/**
	* ビューポートが描く対象(レンダー機能の集合)。ViewportContext から分離し、描画対象を別管理にする。
	* 当面は feature リストのみ。将来はエンティティ/ECS や可視性カリングへ拡張する。所有はしない。
	*/
	class RenderScene final
	{
	public:
		void AddFeature(IRenderFeature* feature)
		{
			if (feature != nullptr)
			{
				_features.push_back(feature);
			}
		}

		[[nodiscard]] const std::vector<IRenderFeature*>& Features() const { return _features; }

	private:
		std::vector<IRenderFeature*> _features{};
	};
}
