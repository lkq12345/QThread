/* ============================================================================
 * mainwindow.cpp — MainWindow 类的实现
 *
 * 本文件实现了主窗口的所有逻辑：
 *   1. UI 信号/槽的连接与事件响应（开始、取消）
 *   2. Worker 线程的初始化与生命周期管理
 *   3. 进度更新、结果展示、错误处理
 *   4. 窗口样式表的定义
 *
 * 线程模型回顾：
 *   主线程（UI 线程）         子线程（工作线程）
 *   ┌────────────────┐        ┌──────────────────────┐
 *   │ MainWindow     │        │ DataWorker            │
 *   │  onStart() ────┼─信号──►│  process()            │
 *   │  onCancel() ───┼─直接──►│  cancel()             │
 *   │  onProgress...◄┼─信号───┤  progressUpdated      │
 *   │  onResults... ◄┼─信号───┤  resultsReady         │
 *   │  onErrorOcc...◄┼─信号───┤  errorOccurred        │
 *   │  onWorkerFi...◄┼─信号───┤  finished             │
 *   └────────────────┘        └──────────────────────┘
 *   Qt 自动处理跨线程的信号/槽队列，开发者无需手动加锁或管理线程同步。
 * ========================================================================== */

#include "mainwindow.h"     // 类声明
#include "ui_mainwindow.h"  // Qt Designer 自动生成的 UI 类（每次构建都会重新生成）
#include "dataworker.h"     // DataWorker 类—素数计算工作器

#include <QThread>           // QThread：线程管理与中断请求
#include <QDebug>            // qDebug / qWarning：调试输出
#include <QLocale>           // QLocale：数字格式化（添加千位分隔符）


// ═══════════════════════════════════════════════════════════════════════════
// 构造函数
// ═══════════════════════════════════════════════════════════════════════════
// 执行顺序：
//   1. 初始化父类 QMainWindow
//   2. 创建 UI 对象（由 uic 编译器从 .ui 文件生成）
//   3. 调用 ui->setupUi(this) 创建所有控件并设置布局
//   4. 应用自定义 QSS 样式表
//   5. 连接按钮信号到槽
//   6. 创建 Worker 和后台线程（setupWorker）
//
// @param parent 父窗口（通常为 nullptr，表示独立窗口）
MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)               // 初始化基类
    , ui(new Ui::MainWindow)            // 创建 UI 控件集合
{
    // setupUi 做了什么？
    //   根据 mainwindow.ui 的定义，在 this（MainWindow）上创建所有子控件
    //   （QLabel、QPushButton、QProgressBar 等）并设置布局。这些控件的
    //   指针可以通过 ui->xxx 的方式访问。
    ui->setupUi(this);

    // 应用自定义样式表
    applyStyleSheet();

    // ── 连接按钮信号 ──────────────────────────────────────────────────
    // 语法：connect(发送者, &发送者::信号, 接收者, &接收者::槽)
    // 这是 Qt5 的类型安全连接语法，在编译期检查信号/槽是否存在及参数类型
    // 是否匹配，避免了旧版字符串连接方式（SIGNAL/SLOT 宏）的运行时错误。
    //
    // clicked 是 QPushButton 从 QAbstractButton 继承的信号，当按钮被
    // 鼠标点击或空格键触发时发射。
    connect(ui->startBtn,  &QPushButton::clicked,    // 来源：开始按钮的点击信号
            this,          &MainWindow::onStart);     // 目的地：本类的 onStart 槽

    connect(ui->cancelBtn, &QPushButton::clicked,    // 来源：取消按钮的点击信号
            this,          &MainWindow::onCancel);    // 目的地：本类的 onCancel 槽

    // ── 初始化后台线程 ────────────────────────────────────────────────
    setupWorker();
}


// ═══════════════════════════════════════════════════════════════════════════
// 析构函数
// ═══════════════════════════════════════════════════════════════════════════
// 清理顺序很重要，错误顺序可能导致崩溃：
//   1. 先停止子线程（请求中断 → 退出事件循环 → 等待任务结束）
//   2. 再删除 m_worker（Worker 对象，由我们手动 new，手动 delete）
//   3. 最后删除 ui（UI 控件集合）
//
// m_workerThread 有 MainWindow 作为父对象，Qt 会在我们 delete ui 之前
// 自动按父子关系销毁它，所以不需要手动 delete。
MainWindow::~MainWindow()
{
    // ── 步骤 1：停止工作线程 ──────────────────────────────────────────
    if (m_workerThread && m_workerThread->isRunning()) {
        // 双管齐下：原子标志 + Qt 中断请求
        m_worker->cancel();                                    // 原子取消标志
        m_workerThread->requestInterruption();                 // Qt 线程中断
        m_workerThread->quit();                                // 退出事件循环
        m_workerThread->wait(3000);                            // 等待最多 3 秒
        // 如果 3 秒内线程未结束（极少发生），则强行继续析构
        // 这种情况下 m_worker 和 m_workerThread 会成为野指针，但因为我们
        // 即将退出进程，操作系统会回收所有资源
    }

    // ── 步骤 2：删除 Worker 对象 ──────────────────────────────────────
    // DataWorker 在创建时没有父对象（new DataWorker 而非 new DataWorker(this)），
    // 这是因为 moveToThread 要求目标线程没有父对象，或者父对象也在同一个线程。
    // 所以必须手动 delete。
    delete m_worker;

    // ── 步骤 3：删除 UI 对象 ──────────────────────────────────────────
    // QObject 的析构函数会自动删除所有子对象，所以 m_workerThread 和所有
    // UI 控件（按钮、标签、进度条等）的清理由 delete ui 触发。
    delete ui;
}


// ═══════════════════════════════════════════════════════════════════════════
// 初始化 Worker 和线程（只调用一次）
// ═══════════════════════════════════════════════════════════════════════════
// 设计理念：线程复用
//
// 很多 QThread 入门教程会在每次点击「开始」时创建新的 QThread 和 Worker，
// 完成后再用 deleteLater 销毁。这导致频繁的线程创建/销毁开销。
//
// 本设计采用复用模式：
//   1. 构造函数中创建一次 Worker 和 Thread
//   2. Worker 被 moveToThread 后，线程启动事件循环（m_workerThread->start()）
//   3. 每次点击「开始」只是发射信号触发 process()，Worker 在线程事件循环中
//     执行计算，完成后回到 idle 状态，等待下一次触发
//   4. 窗口关闭时才销毁 Worker 和 Thread
//
// 信号/槽连接一览：
//   主线程 → 子线程:
//     startWorker  →  DataWorker::process          [跨线程，自动 QueuedConnection]
//     cancel()     →  直接调用设置 QAtomicInt      [原子操作，无需信号]
//
//   子线程 → 主线程:
//     DataWorker::progressUpdated → MainWindow::onProgressUpdated [进度更新]
//     DataWorker::resultsReady    → MainWindow::onResultsReady    [结果返回]
//     DataWorker::errorOccurred   → MainWindow::onErrorOccurred   [错误通知]
//     DataWorker::finished        → MainWindow::onWorkerFinished  [结束通知]
void MainWindow::setupWorker()
{
    // ── 创建 Worker（注意：没有父对象！） ──────────────────────────────
    m_worker = new DataWorker;  // 无父对象 → 需要手动 delete

    // ── 创建线程（有父对象 this → 自动管理生命周期） ─────────────────
    m_workerThread = new QThread(this);

    // ── 将 Worker 移入子线程 ──────────────────────────────────────────
    // 这是关键一步！调用后，Worker 的线程亲缘性（thread affinity）改变：
    //   m_worker->thread() → 指向 m_workerThread
    // 此后所有通过信号/槽触发的槽函数都会在 m_workerThread 的事件循环中执行。
    //
    // 注意：如果 Worker 有父对象，moveToThread 会失败并打印警告。
    m_worker->moveToThread(m_workerThread);

    // ── 连接信号/槽 ──────────────────────────────────────────────────
    // 所有连接使用默认的 Qt::AutoConnection（自动连接模式），Qt 会判断：
    //   - 同线程信号/槽 → Qt::DirectConnection（直接调用）
    //   - 跨线程信号/槽 → Qt::QueuedConnection（排入事件队列）
    // 我们这里所有 Worker → MainWindow 的连接都是跨线程的，Qt 会自动
    // 使用 QueuedConnection，保证槽函数在主线程中调用。

    // 启动信号：主线程 → 子线程，触发素数计算
    // 因为 Worker 在子线程中，此连接自动成为跨线程队列调用
    connect(this, &MainWindow::startWorker,
            m_worker, &DataWorker::process);

    // 进度更新：子线程 → 主线程
    connect(m_worker, &DataWorker::progressUpdated,
            this,     &MainWindow::onProgressUpdated);

    // 结果就绪：子线程 → 主线程
    connect(m_worker, &DataWorker::resultsReady,
            this,     &MainWindow::onResultsReady);

    // 错误发生：子线程 → 主线程
    connect(m_worker, &DataWorker::errorOccurred,
            this,     &MainWindow::onErrorOccurred);

    // ═══════════════════════════════════════════════════════════════════
    // 启动线程的事件循环
    //
    // 注意：finished → onWorkerFinished 的连接不在 setupWorker 中建立，
    // 而是在每次 onStart() 中动态连接。这样做的目的是防止「取消后立即重新
    // 开始」场景下，上一次 run 残留的 finished 信号（已排入主线程事件队列）
    // 在 onStart 重置 m_cancelled 后被误处理，导致进度条直接跳到 100%。
    // 详见 onStart() 中的 disconnect + connect 逻辑。
    // ═══════════════════════════════════════════════════════════════════
    // QThread::start() 创建一个新的操作系统线程，并在线程中运行事件循环
    // （QThread::exec()）。此后，所有排入此线程的槽调用（通过 QueuedConnection）
    // 都会在这个事件循环中被执行。
    //
    // 初始状态下 Worker 处于空闲状态，等待 startWorker 信号到来。
    m_workerThread->start();
}


// ═══════════════════════════════════════════════════════════════════════════
// 「开始」按钮点击响应
// ═══════════════════════════════════════════════════════════════════════════
// 重置 UI 状态并触发后台计算。
//
// ═══ 重点：防竞态机制 ═══════════════════════════════════════════════════
//
// 问题场景（取消后立即重新开始）：
//   ① 用户点击「取消」→ Worker 检测到取消 → emit finished() 排队到主线程
//   ② 用户快速点击「开始」→ onStart() 重置 m_cancelled = false
//   ③ 主线程处理①中残留的 finished() → onWorkerFinished() 看到
//      m_cancelled == false（被②重置了）→ 误将进度条设为 100% ❌
//   ④ 用户看到直接 100%，再点开始 → 多个 process() 在子线程中堆积
//
// 解决方案：
//   在发射 startWorker 之前，先断开 Worker → MainWindow 的所有旧信号连接，
//   再重新建立新连接。这样，①中残留的 finished() 信号到达主线程时，由于
//   连接已被断开，找不到接收者而被 Qt 安全丢弃，不会触发 onWorkerFinished()。
//
//   代价：每次点击「开始」会执行 5 次 disconnect + 5 次 connect，但开销
//   极小（微秒级），可以忽略不计。
// ═══════════════════════════════════════════════════════════════════════════
void MainWindow::onStart()
{
    // ═════════════════════════════════════════════════════════════════════
    // 第一步：断开的旧信号连接（防止竞态）
    // ═════════════════════════════════════════════════════════════════════
    // 断开 Worker → MainWindow 的所有信号连接。已完成排队但尚未交付的
    // QMetaCallEvent 在处理时会发现连接已被移除，安全地跳过。
    disconnect(m_worker, nullptr, this, nullptr);
    // 断开 MainWindow → Worker 的连接（主要是 startWorker → process）
    disconnect(this, nullptr, m_worker, nullptr);

    // ═════════════════════════════════════════════════════════════════════
    // 第二步：重新建立所有信号连接
    // ═════════════════════════════════════════════════════════════════════
    // 启动信号：主线程 → 子线程，触发素数计算
    // 注意：新的 process() 调用会在子线程中排队，之前的 process() 即使
    // 还在运行也不影响——Qt 事件循环会依次处理
    connect(this, &MainWindow::startWorker,
            m_worker, &DataWorker::process);

    // 进度更新：子线程 → 主线程
    connect(m_worker, &DataWorker::progressUpdated,
            this,     &MainWindow::onProgressUpdated);

    // 结果就绪：子线程 → 主线程
    connect(m_worker, &DataWorker::resultsReady,
            this,     &MainWindow::onResultsReady);

    // 错误发生：子线程 → 主线程
    connect(m_worker, &DataWorker::errorOccurred,
            this,     &MainWindow::onErrorOccurred);

    // 工作结束：子线程 → 主线程
    // 这个连接在 onWorkerFinished 被调用后会一直保持（供正常完成时使用），
    // 直到下一次 onStart() 再次断开重连
    connect(m_worker, &DataWorker::finished,
            this,     &MainWindow::onWorkerFinished);

    // ═════════════════════════════════════════════════════════════════════
    // 第三步：重置 UI 状态并触发计算
    // ═════════════════════════════════════════════════════════════════════
    // 重置取消标志
    m_cancelled = false;

    ui->startBtn->setEnabled(false);           // 禁用「开始」防止重复点击
    ui->cancelBtn->setEnabled(true);           // 启用「取消」
    ui->progressBar->setValue(0);              // 进度条归零
    ui->statusLabel->setText("正在扫描素数..."); // 更新状态文字
    ui->resultsLabel->clear();                 // 清空先前结果
    ui->resultsLabel->setVisible(false);       // 隐藏结果标签

    // ── 触发后台计算 ──────────────────────────────────────────────────
    // 发射 startWorker 信号 → Qt 自动排入子线程事件队列 →
    // → 子线程事件循环拾取 → 调用 DataWorker::process()
    emit startWorker();
}


// ═══════════════════════════════════════════════════════════════════════════
// 「取消」按钮点击响应
// ═══════════════════════════════════════════════════════════════════════════
// 通知 Worker 停止计算。
//
// 取消机制：
//   m_worker->cancel() 设置 QAtomicInt 标志，Worker 在每处理一个块之前
//   都会检查 m_cancelled.load()，发现为 true 后立即退出。
//
// ═══ 为什么不使用 QThread::requestInterruption()？ ══════════════════════
//   QThread 的中断标志是「粘性」的——一旦设置就无法清除。如果用在这里，
//   用户取消后再次点击「开始」时，新的 process() 调用会在第一次循环检查
//   isInterruptionRequested() 时发现为 true，立即退出，导致新 run 无法
//   正常运行。详见 dataworker.cpp 中 process() 的取消检查注释。
// ═══════════════════════════════════════════════════════════════════════════
void MainWindow::onCancel()
{
    // ── 通知 Worker 停止 ──────────────────────────────────────────────
    if (m_worker) {
        m_worker->cancel();                    // 原子标志：Worker 自行检查
    }

    // ── 更新 UI 状态 ──────────────────────────────────────────────────
    m_cancelled = true;                        // 记录取消状态
    ui->cancelBtn->setEnabled(false);          // 禁用取消按钮（防重复点击）
    ui->statusLabel->setText("正在取消...");    // 提示正在取消
}


// ═══════════════════════════════════════════════════════════════════════════
// 进度更新响应（来自子线程）
// ═══════════════════════════════════════════════════════════════════════════
// 在 UI 线程中安全更新进度条和状态文本。
//
// @param percent 当前进度百分比（0 ~ 100）
//
// 此函数在 MainWindow 所在的主线程中执行（由 Qt 的跨线程事件队列调度），
// 所以可以直接操作 UI 控件，无需加锁。
void MainWindow::onProgressUpdated(int percent)
{
    // 更新进度条位置
    ui->progressBar->setValue(percent);

    // 如果还在处理中（未到 100%），更新状态文字显示当前进度
    // 使用 QString::arg() 进行字符串格式化，类似 printf 的 %d
    if (percent < 100) {
        ui->statusLabel->setText(
            QString("正在扫描素数... %1%").arg(percent));
    }
}


// ═══════════════════════════════════════════════════════════════════════════
// 结果就绪响应（来自子线程）
// ═══════════════════════════════════════════════════════════════════════════
// 当 DataWorker::process() 完成全部计算后，发射 resultsReady 信号，
// 携带找到的素数总数。
//
// 使用 QLocale 格式化数字，自动添加千位分隔符：
//   - QLocale() 创建当前系统区域设置的 QLocale 对象（中文系统下为 zh_CN）
//   - loc.toString(primeCount) → 将 348513 格式化为 "348,513"
//   这样比直接显示原始数字更符合中文阅读习惯。
//
// @param primeCount 找到的素数总数
void MainWindow::onResultsReady(int primeCount)
{
    // 创建本地化对象（中文区域设置）
    QLocale loc;

    // 格式化结果文本并设置到标签
    // loc.toString(primeCount) 自动添加千位分隔符
    ui->resultsLabel->setText(
        QString("共找到 %1 个素数").arg(loc.toString(primeCount)));

    // 显示结果标签（初始状态下是隐藏的）
    ui->resultsLabel->setVisible(true);
}


// ═══════════════════════════════════════════════════════════════════════════
// 错误处理响应（来自子线程）
// ═══════════════════════════════════════════════════════════════════════════
// 当 DataWorker 的计算过程抛出异常时（如 std::bad_alloc 内存耗尽），
// errorOccurred 信号被发射，errorMessage 携带异常的描述信息。
//
// @param errorMessage 错误描述文本
void MainWindow::onErrorOccurred(const QString &errorMessage)
{
    // 在状态栏显示错误信息
    ui->statusLabel->setText(
        QString("错误: %1").arg(errorMessage));

    // 同时输出到调试终端（开发者可以看到，终端用户通常看不到）
    qWarning() << "Worker error:" << errorMessage;
}


// ═══════════════════════════════════════════════════════════════════════════
// 工作完成响应（来自子线程）
// ═══════════════════════════════════════════════════════════════════════════
// 无论 Worker 是正常完成、被取消还是发生错误，finished 信号最终都会被
// 发射。此函数负责将 UI 恢复为可操作状态。
//
// 注意：如果工作被取消，进度条归零；如果正常完成，进度条置为 100。
void MainWindow::onWorkerFinished()
{
    // ── 根据取消状态显示不同文字 ──────────────────────────────────────
    if (m_cancelled) {
        ui->statusLabel->setText("已取消");
    } else {
        ui->statusLabel->setText("扫描完成！");
    }

    // ── 恢复按钮状态 ──────────────────────────────────────────────────
    ui->startBtn->setEnabled(true);            // 允许再次开始
    ui->cancelBtn->setEnabled(false);           // 禁用取消（没有正在运行的任务）

    // ── 设置进度条最终值 ──────────────────────────────────────────────
    if (m_cancelled) {
        ui->progressBar->setValue(0);           // 被取消 → 归零
    } else {
        ui->progressBar->setValue(100);         // 正常完成 → 100%
    }
}


// ═══════════════════════════════════════════════════════════════════════════
// 样式表定义
// ═══════════════════════════════════════════════════════════════════════════
// 使用 QSS（Qt Style Sheets，Qt 样式表）定义界面的视觉外观。
// QSS 的语法和 CSS 非常相似，但有一些 Qt 特有的选择器和属性。
//
// 语法要点：
//   QPushButton#startBtn    → 选择对象名为 startBtn 的 QPushButton
//   QPushButton:hover       → 鼠标悬停伪状态
//   QPushButton:disabled    → 禁用伪状态
//   QProgressBar::chunk     → 子控件选择器（进度条的填充块）
//
// 颜色方案（来自 FlatUI 配色的启发）：
//   背景色    #f5f6fa     浅灰
//   标题色    #2c3e50     深蓝灰
//   进度条蓝  #3498db → #2980b9    渐变
//   开始绿    #27ae60 → #2ecc71    渐变
//   取消红    #e74c3c → #c0392b    渐变
//   禁用灰    #bdc3c7 / #95a5a6   浅灰
void MainWindow::applyStyleSheet()
{
    // 使用 C++11 原始字符串（R"(...)"）避免 QSS 中的引号转义问题
    setStyleSheet(R"(
        /* ═══ 主窗口 ═══ */
        QMainWindow {
            background-color: #f5f6fa;         /* 浅灰色背景 */
        }

        /* ═══ 进度条（整体） ═══ */
        QProgressBar {
            border: 1px solid #dcdde1;         /* 浅灰边框 */
            border-radius: 14px;                /* 圆角 14px */
            background-color: #ecf0f1;          /* 灰色背景轨道 */
            text-align: center;                 /* 百分比文字居中 */
            font-size: 12px;                    /* 字号 */
            font-weight: bold;                  /* 粗体 */
            color: #2c3e50;                     /* 深色文字 */
            height: 28px;                       /* 高度 */
        }

        /* ═══ 进度条（填充块） ═══ */
        QProgressBar::chunk {
            /* 蓝色渐变，左浅右深 */
            background: qlineargradient(
                x1: 0, y1: 0, x2: 1, y2: 0,
                stop: 0 #3498db,
                stop: 1 #2980b9
            );
            border-radius: 13px;    /* 圆角略小于整体，形成边框效果 */
        }

        /* ═══ 按钮通用样式 ═══ */
        QPushButton {
            border: none;                       /* 无边框 */
            border-radius: 18px;                /* 大圆角 */
            font-size: 13px;                    /* 字号 */
            font-weight: bold;                  /* 粗体 */
            padding: 0px 20px;                  /* 左右内边距 */
        }

        /* ═══ 开始按钮 ═══ */
        QPushButton#startBtn {
            /* 绿色渐变 */
            background: qlineargradient(
                x1: 0, y1: 0, x2: 1, y2: 0,
                stop: 0 #27ae60,
                stop: 1 #2ecc71
            );
            color: white;                       /* 白色文字 */
        }

        /* 鼠标悬停 → 颜色加深 */
        QPushButton#startBtn:hover {
            background: qlineargradient(
                x1: 0, y1: 0, x2: 1, y2: 0,
                stop: 0 #219a52,
                stop: 1 #27ae60
            );
        }

        /* 禁用状态 → 变灰 */
        QPushButton#startBtn:disabled {
            background: #bdc3c7;
            color: #95a5a6;
        }

        /* ═══ 取消按钮 ═══ */
        QPushButton#cancelBtn {
            /* 红色渐变 */
            background: qlineargradient(
                x1: 0, y1: 0, x2: 1, y2: 0,
                stop: 0 #e74c3c,
                stop: 1 #c0392b
            );
            color: white;
        }

        /* 鼠标悬停 → 颜色加深 */
        QPushButton#cancelBtn:hover {
            background: qlineargradient(
                x1: 0, y1: 0, x2: 1, y2: 0,
                stop: 0 #c0392b,
                stop: 1 #a93226
            );
        }

        /* 禁用状态 → 变灰 */
        QPushButton#cancelBtn:disabled {
            background: #bdc3c7;
            color: #95a5a6;
        }
    )");
}
