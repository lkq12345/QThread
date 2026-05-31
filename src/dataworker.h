/* ============================================================================
 * dataworker.h — DataWorker 类的声明
 *
 * 功能：
 *   继承自 QObject，被 moveToThread 移到子线程中执行 CPU 密集型的素数计算。
 *   通过 Qt 信号/槽机制与主线程（UI）通信，确保线程安全。
 *
 * 设计要点：
 *   1. 不使用 QThread 子类化，而是采用「Worker 对象」模式——这是 Qt 官方推荐
 *      的做法，职责更清晰：线程只管事件循环，Worker 只管业务逻辑
 *   2. 使用 QAtomicInt 实现无锁取消标志，比 QThread::requestInterruption 更安全
 *   3. 所有信号都在 Worker 线程发射，Qt 的跨线程信号/槽自动排入接收者的事件队列
 * ========================================================================== */

#ifndef DATAWORKER_H      // 防止头文件被重复包含（include guard）
#define DATAWORKER_H

#include <QObject>         // Qt 对象基类：提供信号/槽、事件、父子对象管理等
#include <QAtomicInt>      // 原子整型：线程安全的取消标志，无需互斥锁

/**
 * DataWorker — 素数计算工作器
 *
 * 这个对象将被移动到子线程中运行。它的生命周期：
 *   构造（主线程）→ moveToThread（主线程）→ process()（子线程）→ 销毁（主线程）
 *
 * 使用分段埃拉托色尼筛法（Segmented Sieve of Eratosthenes）对 0 ~ 5,000,000
 * 范围的整数进行素数统计，相比试除法提速约 1000 倍。
 */
class DataWorker : public QObject
{
    Q_OBJECT               // Qt 元对象宏：启用信号/槽、元类型注册等反射功能

public:
    /**
     * 构造函数
     * @param parent 父对象（注意：因为要 moveToThread，这里传 nullptr 或
     *               在 moveToThread 之后才设置 parent，否则会报错）
     */
    explicit DataWorker(QObject *parent = nullptr);

    // ═══════════════════════════════════════════════════════════════════════
    // 计算范围常量
    // ═══════════════════════════════════════════════════════════════════════
    // 将 0 ~ 5,000,000 的范围分成 100 块，每块 50,000 个数。
    // 分块的原因是分段筛法需要一块一块地处理，以节省内存（不需要把 5,000,000
    // 个布尔值全部放在内存中，每次只需 50,000 个）。
    //
    // 常量        值            说明
    // ─────────── ───────────── ───────────────────────────────────────
    // TOTAL_CHUNKS 100          总块数
    // CHUNK_SIZE   50000        每块大小
    // RANGE_START  0            起始值
    // RANGE_END    5,000,000    终止值（TOTAL_CHUNKS × CHUNK_SIZE）
    // ═══════════════════════════════════════════════════════════════════════
    static const int TOTAL_CHUNKS = 1000;      // 总块数
    static const int CHUNK_SIZE  = 50000;     // 每块包含的整数个数
    static const int RANGE_START = 0;         // 范围起点
    static const int RANGE_END   = RANGE_START + TOTAL_CHUNKS * CHUNK_SIZE;

    /**
     * 线程安全的取消操作
     *
     * 可以在主线程（UI 线程）中随时调用，通知工作线程停止处理。
     * worker 内部在每块计算之前检查 m_cancelled 标志。
     *
     * 为什么不用 QThread::requestInterruption()？
     *    它依赖于 QThread 实例的 isInterruptionRequested()，但线程可能因为
     *    某些原因提前被销毁。QAtomicInt 更轻量、更可控。
     */
    void cancel();

public slots:
    /**
     * 主处理函数（在子线程中执行）
     *
     * 工作流程：
     *   1. 重置取消标志
     *   2. 生成 sqrt(RANGE_END) 以内的「基素数」表
     *   3. 对每个 chunk 执行分段筛法，统计素数个数
     *   4. 每块完成后发射 progressUpdated 信号更新进度
     *   5. 全部完成后发射 resultsReady 信号传递结果
     *
     * 此函数通过信号 startWorker → process 的连接被触发，在 m_workerThread
     * 的事件循环中异步执行，不会阻塞主线程的 UI 响应。
     *
     * @note 这是一个槽函数，可以由 Qt 的信号触发（跨线程连接自动排到目标线程
     *       的事件循环中执行）。
     */
    void process();

signals:
    /**
     * 进度更新信号（跨线程 → UI）
     * @param percent 当前完成百分比（0 ~ 100）
     *
     * 连接方式：Worker → MainWindow::onProgressUpdated
     * Qt 自动检测跨线程连接，使用 Qt::QueuedConnection 将信号排入主线程
     * 事件循环，保证 UI 更新在正确的线程中执行。
     */
    void progressUpdated(int percent);

    /**
     * 计算结果就绪信号
     * @param primeCount 找到的素数总数
     *
     * 连接方式：Worker → MainWindow::onResultsReady
     */
    void resultsReady(int primeCount);

    /**
     * 错误发生信号
     * @param errorMessage 错误描述文本
     *
     * 连接方式：Worker → MainWindow::onErrorOccurred
     */
    void errorOccurred(const QString &errorMessage);

    /**
     * 工作完成信号
     *
     * 这个信号连接了多个目的地：
     *   1. → Worker::deleteLater（在主线程中安全销毁 Worker）
     *   2. → Thread::quit（停止线程事件循环，使其可以优雅退出）
     *   3. → MainWindow::onWorkerFinished（更新 UI 状态）
     */
    void finished();

private:
    /**
     * 原子取消标志
     *
     * 0 = 正常运行，1 = 请求取消
     * 使用 QAtomicInt 而非普通 bool 的原因：
     *   - MainWindow::onCancel() 在主线程中写入
     *   - DataWorker::process() 在子线程中读取
     *   - 普通 bool 没有读写原子性保证，可能读到不一致的值
     *   - QAtomicInt 使用内存屏障指令（如 x86 的 MFENCE）保证可见性
     */
    QAtomicInt m_cancelled{0};
};

#endif // DATAWORKER_H
