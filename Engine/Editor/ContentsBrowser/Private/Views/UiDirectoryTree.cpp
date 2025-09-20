#include "UiDirectoryTree.h"

namespace zen
{
	namespace ed
	{
		UiDirectoryTree::UiDirectoryTree(QWidget* parent)
			: QWidget(parent)
		{
			_treeView = new QTreeView(this);
			TreeModel* treeModel = new TreeModel();
			_treeView->setModel(treeModel);
		}

		void UiDirectoryTree::SetSelectedPaths(const std::vector<std::string>& )
		{
		}

		void ClearSelection()
		{

		}

		TreeModel::TreeModel(QObject* parent)
			: QAbstractItemModel(parent)
			, _treeRootItem(std::make_shared<TreeViewItem>(QVariantList{ tr("Title"), tr("Summary") }))
		{
		}

		TreeModel::~TreeModel()
		{
		}

		QVariant TreeModel::data(const QModelIndex& index, int role) const
		{
			if (!index.isValid() || role != Qt::DisplayRole)
			{
				return {};
			}
				
			return QVariant();
		}

		QModelIndex TreeModel::index(int row, int column, const QModelIndex& parent) const
		{
			return QModelIndex();
		}

		QModelIndex TreeModel::parent(const QModelIndex& index) const
		{
			return QModelIndex();
		}

		int TreeModel::rowCount(const QModelIndex& parent) const
		{
			if (parent.column() > 0)
			{
				return 0;
			}
			
			const TreeViewItem* parentItem = parent.isValid() ? static_cast<const TreeViewItem*>(parent.internalPointer())
				: _rootItem
			return parentItem->childCount();
		}

		int TreeModel::columnCount(const QModelIndex& parent) const
		{
			return 0;
		}
	}
}

