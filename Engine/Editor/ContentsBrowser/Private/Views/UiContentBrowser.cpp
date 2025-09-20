#include "ContentsBrowser/Views/UiContentBrowser.h"
#include "UiDirectoryTree.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QPushButton>
#include <QSplitter>

namespace zen
{
	namespace ed
	{
		UiContentBrowser::UiContentBrowser(QWidget* parent = nullptr)
			: QWidget(parent)
		{
			QVBoxLayout* verticalBox = new QVBoxLayout(this);
			QHBoxLayout* actionHorizontalBox = new QHBoxLayout();
			verticalBox->addLayout(actionHorizontalBox);

			QPushButton* prevButton = new QPushButton("Prev");
			QPushButton* nextButton = new QPushButton("Next");
			actionHorizontalBox->addWidget(prevButton);
			actionHorizontalBox->addWidget(nextButton);

			// Splitter
			QSplitter* leftRightSplitter = new QSplitter(Qt::Horizontal);

			UiDirectoryTree* directoryTree = new UiDirectoryTree(this);
			leftRightSplitter->addWidget(directoryTree);

			verticalBox->addWidget(leftRightSplitter);
		}

		void UiContentBrowser::CreateNewFolder()
		{

		}
	}
}