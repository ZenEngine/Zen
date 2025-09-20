#pragma once
#include <memory>

class QMainWindow;
class QWidget;

namespace zen
{
	class MainFrame
	{
	public:
		MainFrame();
		~MainFrame();
		void CreateDefaultMainFrame(QWidget* centralWidget);

	private:
		std::unique_ptr<QMainWindow> _rootWindow;
	};
}