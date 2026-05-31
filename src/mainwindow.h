/* ============================================================================
 * mainwindow.h — MainWindow 类的声明
 *
 * 功能：
 *   素数计算器的主窗口。包含一个进度条、状态标签、结果显示标签，以及
 *   「开始加载」和「取消」两个按钮。通过 QThread + DataWorker 实现后台
 *   计算，避免 UI 阻塞。
 *
 * 架构：
 *   采用 Qt 官方推荐的「Worker 对象移入线程」模式（而非继承 QThread）：
 *   MainWindow (主线程)
 *     ├── m_workerThread (QThread*)          → 子线程的事件循环
 *     │   └── m_worker (DataWorker*)          → 被 moveToThread 移入子线程
 *     │       ├── process()                   → 分段筛法素数计算
 *     │       ├── cancel()                    → 原子取消标志
 *     │       └── 信号: progressUpdated       → 进度更新
 *     │               resultsReady            → 结果就绪
 *     │               errorOccurred           → 错误通知
 *     │               finished                → 工作结束
 *     └── UI 控件
 *         ├── progressBar → 进度显示
 *         ├── statusLabel → 状态文本
 *         ├── resultsLabel → 素数统计结果
 *         ├── startBtn    → 开始计算
 *         └── cancelBtn   → 取消计算
 *
 * 线程安全设计：
 *   1. 所有跨线程信号使用 Qt::AutoConnection（默认），Qt 自动检测线程边界
 *      并使用 QueuedConnection，将信号排入接收者所在线程的事件循环
 *   2. UI 控件只在主线程中操作，Worker 不持有任何 UI 指针
 *   3. 取消标志使用 QAtomicInt，无锁且线程安全
 * ========================================================================== */

#ifndef MAINWINDOW_H      // 防止头文件被重复包含
#define MAINWINDOW_H

#include <QMainWindow>     // Qt 主窗口基类：提供菜单栏、工具栏、状态栏等

// 前向声明（Forward Declaration）
// 在头文件中使用前向声明代替 #include 可以：
//   1. 减少编译依赖——如果 Ui::MainWindow 的布局变了，不需要重编译所有
//      包含了 mainwindow.h 的文件
//   2. 加快编译速度——减少预处理器展开的文件数量
//   3. 避免循环依赖
namespace Ui {             // Qt Designer 生成的 UI 类放在 Ui 命名空间中
class MainWindow;          // 前向声明 UI 类（完整定义在 ui_mainwindow.h 中）
}

class QThread;             // Qt 线程类（完整定义在 <QThread> 中）
class DataWorker;          // 素数计算工作器（完整定义在 dataworker.h 中）


/**
 * MainWindow — 素数计算器主窗口
 *
 * 职责：
 *   1. 管理 UI 控件的创建和布局（通过 Qt Designer 生成的 ui_mainwindow.h）
 *   2. 协调子线程的生命周期（创建 Worker、启动线程、清理资源）
 *   3. 响应用户操作（开始/取消计算）
 *   4. 接收后台线程的信号并更新 UI 状态
 */
class MainWindow : public QMainWindow
{
    // Q_OBJECT 是 Qt 元对象系统的入口宏
    // 它启用：信号/槽、Q_PROPERTY、元类型反射、QObject::tr() 国际化
    // 注意：任何定义了信号/槽的类都必须包含此宏
    Q_OBJECT

public:
    /**
     * 构造函数
     * @param parent 父 QWidget（通常传 nullptr。如果是对话框，可传所属窗口）
     *
     * 执行流程：
     *   1. 创建 UI 布局（从 .ui 文件编译生成的 ui_mainwindow.h）
     *   2. 应用样式表
     *   3. 连接按钮的 clicked 信号到对应的槽函数
     *   4. 调用 setupWorker() 创建并配置后台线程
     */
    explicit MainWindow(QWidget *parent = nullptr);

    /**
     * 析构函数
     *
     * 清理顺序：
     *   1. 如果工作线程仍在运行，请求中断并等待最多 3 秒
     *   2. 手动删除 m_worker（它没有父对象，因为被 moveToThread 过了）
     *   3. 删除 UI 对象（m_workerThread 有 MainWindow 作为父对象，会自动删除）
     */
    ~MainWindow();

signals:
    /**
     * 启动工作线程的信号
     *
     * 这个信号连接到 DataWorker::process() 槽。
     * 由于信号是在主线程中发射的（emit startWorker()），而 DataWorker 已经
     * 被 moveToThread 到子线程中，Qt 会自动使用 QueuedConnection 将调用
     * 排入子线程的事件循环，从而实现异步执行。
     *
     * 为什么需要这个信号？
     *   因为 DataWorker::process() 不能从主线程直接调用——如果直接调用，
     *   process() 会在主线程中执行，导致 UI 卡死。通过信号/槽的跨线程自动
     *   排队机制，确保 process() 在子线程中执行。
     */
    void startWorker();

private slots:
    /**
     * 「开始」按钮点击响应
     *
     * 动作：
     *   1. 重置取消标志为 false
     *   2. 禁用「开始」按钮（防止重复点击）
     *   3. 启用「取消」按钮
     *   4. 重置进度条和状态文本
     *   5. 隐藏之前的结果
     *   6. 发射 startWorker() 信号触发后台计算
     */
    void onStart();

    /**
     * 「取消」按钮点击响应
     *
     * 动作：
     *   1. 调用 m_worker->cancel() 设置原子取消标志
     *   2. 禁用「取消」按钮（防止重复点击）
     *   3. 更新状态文本为「正在取消...」
     *
     * 取消机制：
     *   使用 QAtomicInt m_cancelled 标志，Worker 每处理一个 chunk 之前
     *   都检查该标志。详见 mainwindow.cpp onCancel 注释中关于为什么不
     *   使用 QThread::requestInterruption() 的说明。
     */
    void onCancel();

    /**
     * 进度更新响应（从子线程接收）
     * @param percent 当前进度（0 ~ 100）
     *
     * 在 UI 线程中安全更新进度条和状态文本。
     * 此槽函数由 Worker 的 progressUpdated 信号触发，由于跨线程，
     * Qt 内部使用 QueuedConnection 实现异步调度。
     */
    void onProgressUpdated(int percent);

    /**
     * 工作完成响应
     *
     * 恢复按钮状态：启用「开始」，禁用「取消」
     * 根据是否被取消显示不同的提示文本
     */
    void onWorkerFinished();

    /**
     * 计算结果就绪响应
     * @param primeCount 找到的素数总数
     *
     * 使用 QLocale 添加千位分隔符格式化数字，显示在 resultsLabel 标签上。
     * 例如：348,513，而不是 348513，更符合中文阅读习惯。
     */
    void onResultsReady(int primeCount);

    /**
     * 错误发生响应
     * @param errorMessage 错误描述
     *
     * 在状态标签中显示错误信息，同时用 qWarning 输出到调试终端。
     */
    void onErrorOccurred(const QString &errorMessage);

private:
    /**
     * 应用样式表
     *
     * 使用 Qt 样式表（QSS，类似于 CSS）设置界面视觉效果：
     *   - 背景色：浅灰 #f5f6fa
     *   - 进度条：圆角、渐变蓝色填充
     *   - 开始按钮：绿色渐变，hover 加深
     *   - 取消按钮：红色渐变，hover 加深
     *   - 禁用状态：灰色
     */
    void applyStyleSheet();

    /**
     * 初始化 Worker 和线程
     *
     * 只在构造函数中调用一次。创建 DataWorker 和 QThread，将 Worker 移入
     * 线程，连接所有必要的信号/槽，最后启动线程的事件循环。
     *
     * 线程复用设计：
     *   线程启动后不会主动退出，而是保持在事件循环中等待信号触发。
     *   每次点击「开始」只是发射 startWorker 信号，不会新建线程。
     *   这样可以避免频繁创建/销毁线程的开销。
     */
    void setupWorker();

    // ═══════════════════════════════════════════════════════════════════════
    // 成员变量
    // ═══════════════════════════════════════════════════════════════════════

    Ui::MainWindow *ui;                  // UI 控件集合（由 Qt Designer 生成）
    QThread   *m_workerThread = nullptr;   // 工作线程（父对象 = this，自动管理）
    DataWorker *m_worker      = nullptr;   // 工作器（无父对象，手动管理）
    bool       m_cancelled    = false;     // UI 层取消标志（用于区分完成/取消）
};

#endif // MAINWINDOW_H
