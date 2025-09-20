#pragma once
#include "TreeItemTypes.h"
#include <QTreeView>
#include <vector>
#include <string>

namespace zen
{
	namespace ed
	{
		class TreeModel : public QAbstractItemModel
		{
			Q_OBJECT
		public:
			Q_DISABLE_COPY_MOVE(TreeModel)

			TreeModel(QObject* parent = nullptr);
			~TreeModel();

			QVariant data(const QModelIndex& index, int role) const override;
			QModelIndex index(int row, int column,
				const QModelIndex& parent = {}) const override;
			QModelIndex parent(const QModelIndex& index) const override;
			int rowCount(const QModelIndex& parent = {}) const override;
			int columnCount(const QModelIndex& parent = {}) const override;

		private:
			std::shared_ptr<TreeViewItem> _treeRootItem{};
		};

		class UiDirectoryTree : public QWidget
		{
			Q_OBJECT
		public:
			explicit UiDirectoryTree(QWidget* parent);

			void SetSelectedPaths(const std::vector<std::string>& paths);
			void ClearSelection();

		private:
			QTreeView* _treeView;
		};
	}
}