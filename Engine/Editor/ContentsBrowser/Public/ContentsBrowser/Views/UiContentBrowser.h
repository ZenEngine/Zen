#pragma once
#include <QTreeView>

namespace zen
{
	namespace ed
	{
		class UiContentBrowser : public QWidget
		{
			Q_OBJECT

		public:
			explicit UiContentBrowser(QWidget* parent);

			void CreateNewFolder();
		};
	}
}