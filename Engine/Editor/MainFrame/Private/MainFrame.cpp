#include "MainFrame.h"
#include <QMainWindow>

namespace zen
{
	MainFrame::MainFrame()
	{
	}
	MainFrame::~MainFrame()
	{
	}
	void MainFrame::CreateDefaultMainFrame(QWidget* centralWidget)
	{
		_rootWindow = std::make_unique<QMainWindow>();
		_rootWindow->setMinimumSize(1600, 900);
		_rootWindow->setCentralWidget(centralWidget);
		_rootWindow->show();
	}
}