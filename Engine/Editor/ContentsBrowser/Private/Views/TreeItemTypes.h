#pragma once
#include <QAbstractItemModel>
#include <vector>
#include <memory>

namespace zen
{
	namespace ed
	{
		class TreeViewItem
		{
		public:
			int childCount() const
			{
				return int(_children.size());
			}
		private:
			std::vector<std::shared_ptr<TreeViewItem>> _children{};
		};
	}
}
