/* ============================================================================
 * main.cpp — 程序入口点
 *
 * 功能：
 *   创建 QApplication 并启动 MainWindow
 *
 * 编译依赖：Qt5 Widgets
 * ========================================================================== */

#include <QApplication>   // Qt 应用程序类
#include "mainwindow.h"   // 主窗口头文件


/**
 * 程序入口点
 *
 * 流程：
 *   1. 创建 QApplication，使用 Fusion 风格
 *   2. 创建并显示主窗口
 *   3. 进入事件循环
 */
int main(int argc, char *argv[])
{
    // ── 创建 Qt 应用程序 ─────────────────────────────────────────────────
    QApplication app(argc, argv);

    // 设置 Fusion 风格：Qt 自带的跨平台扁平化风格，比原生 Windows 风格更美观
    app.setStyle("Fusion");

    // ── 创建并显示主窗口 ─────────────────────────────────────────────────
    MainWindow w;      // 创建主窗口（栈上分配，跟随 main() 生命周期）
    w.show();          // 显示窗口

    return app.exec(); // 进入 Qt 事件循环，直到窗口关闭才返回
}
