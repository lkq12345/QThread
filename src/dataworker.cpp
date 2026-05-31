/* ============================================================================
 * dataworker.cpp — DataWorker 类的实现
 *
 * 核心算法：分段埃拉托色尼筛法（Segmented Sieve of Eratosthenes）
 *
 * 为什么选分段筛而不是普通筛？
 *   普通筛需要 bool[RANGE_END+1] ≈ 5MB 内存，这倒是可以接受，但如果范围扩大到
 *   10 亿级就会内存不足。分段筛只需 bool[CHUNK_SIZE] ≈ 50KB，用空间换时间，
 *   且便于进度报告。
 *
 * 复杂度对比（以 5,000,000 为例）：
 *   试除法：  O(N·√N)       ≈ 5,000,000 × 2,236 ≈ 1.1×10¹⁰ 次操作 → 数分钟
 *   分段筛法：O(N·log·log·N) ≈ 5,000,000 × 2      ≈ 1.0×10⁷  次操作 → < 1 秒
 *   ─── 约 1000 倍加速 ───
 *
 * 算法步骤：
 *   1. 预筛阶段：筛出 sqrt(5,000,000) ≈ 2,236 以内的所有素数（称为基素数）
 *   2. 分段阶段：每次加载一个 chunk（50,000 个数），用基素数标记其中的合数
 *   3. 统计阶段：遍历 chunk，统计未被标记的素数
 *   4. 重复步骤 2-3 直到所有 chunk 处理完毕
 * ========================================================================== */

#include "dataworker.h"    // 类声明
#include <QThread>          // QThread::currentThread, isInterruptionRequested
#include <QtMath>           // qSqrt：平方根运算，vs 2015+ 可用 std::sqrt
#include <QDebug>           // qDebug：调试输出到终端
#include <QVector>          // 动态数组：存储基素数表和分段筛表

// ═══════════════════════════════════════════════════════════════════════════
// 静态常量成员的定义（ODR-use 要求）
// ═══════════════════════════════════════════════════════════════════════════
// 为什么需要这一行？
//   头文件中声明了 static const int RANGE_END = 5,000,000; 这给了它一个「类内
//   初始值」，编译期常量可以直接内联使用。但是 C++ 的 ODR（单一定义规则）规定：
//   如果某个变量被 ODR-used（即编译器需要它的地址），就必须在某个 .cpp 文件中
//   提供一次定义。
//
//   什么情况下会 ODR-used？
//   当变量被「绑定到引用」或「取地址」时。在下面这段代码中：
//     qMin(start + CHUNK_SIZE, RANGE_END)
//   qMin 的参数类型是 const T&（常量引用），这会取 RANGE_END 的地址，触发
//   ODR-use，所以链接器会报 undefined reference。
//
//   解决方案：在此处提供一行空定义。值已经在头文件的类内初始值中指定了，
//   所以这里不需要重复赋值。
const int DataWorker::RANGE_END;


// ═══════════════════════════════════════════════════════════════════════════
// 构造函数
// ═══════════════════════════════════════════════════════════════════════════
// 由于 Worker 将被 moveToThread，构造函数本身在主线程执行，但完成移动后
// 所有槽函数都将由子线程的事件循环调度。
//
// @param parent 父对象。注意：传 nullptr 是个好习惯，因为 moveToThread 要求
//               Worker 没有父对象（或者父对象也在同一个线程）
DataWorker::DataWorker(QObject *parent)
    : QObject(parent)
{
}


// ═══════════════════════════════════════════════════════════════════════════
// 取消操作
// ═══════════════════════════════════════════════════════════════════════════
// 线程安全的取消标志设置。使用 QAtomicInt::store(1) 确保：
//   - 主线程（UI）写入的值立即可见于子线程
//   - 不需要互斥锁，性能开销极小（x86 上就是一条 MOV 指令 + 内存屏障）
void DataWorker::cancel()
{
    m_cancelled.store(1);  // 原子存储：写入 1 表示请求取消
}


// ═══════════════════════════════════════════════════════════════════════════
// 核心处理函数——分段筛法实现
// ═══════════════════════════════════════════════════════════════════════════
// 此函数在子线程的 QThread::exec() 事件循环被 startWorker 信号触发后执行。
//
// 完整的执行流程见下文的步骤 1 ~ 步骤 3 注释。
void DataWorker::process()
{
    // 重置取消标志（可能之前被取消过，这次重新开始）
    m_cancelled.store(0);

    // 打印当前线程 ID，用于调试确认确实运行在子线程中
    qDebug() << "Worker started on thread:"
             << QThread::currentThread();

    try {
        // ═════════════════════════════════════════════════════════════════
        // 步骤 1：预筛阶段——生成基素数表
        // ═════════════════════════════════════════════════════════════════
        // 基素数（base primes）：sqrt(RANGE_END) 以内的所有素数。
        // 为什么只需 sqrt(RANGE_END)？
        //   如果一个合数 n 有一个因子 > √n，那么它必然有一个对应的因子 < √n。
        //   所以用不超过 √n 的素数就能筛掉 n。
        //
        // 本例中 sqrt(5,000,000) ≈ 2,236：只需筛出 0~2236 的约 340 个基素数。
        // 预筛使用最简单的埃拉托色尼筛法，因为范围很小（2,236 个元素）。

        // 计算 sqrt(RANGE_END)，+1 是为了避免浮点数精度误差导致的边界问题
        int sqrtLimit = static_cast<int>(qSqrt(RANGE_END)) + 1;

        // baseSieve[i] = true  表示 i 是素数（初始全部假设为素数）
        //               false 表示 i 被筛掉了（是合数）
        QVector<bool> baseSieve(sqrtLimit, true);

        // 0 和 1 不是素数，手动标记
        if (sqrtLimit > 0) baseSieve[0] = false;
        if (sqrtLimit > 1) baseSieve[1] = false;

        // 埃拉托色尼筛法核心循环：
        // 从 2 开始，如果 i 是素数，就把 i 的所有倍数（从 i² 开始）标记为合数
        // 从 i² 开始是因为 i 的较小倍数（如 2i, 3i, ..., (i-1)i）已经被更小的
        // 素数筛过了
        for (int i = 2; i * i <= sqrtLimit; ++i) {
            if (baseSieve[i]) {
                // i 是素数，将 i 的倍数全部标记为合数
                for (int j = i * i; j < sqrtLimit; j += i) {
                    baseSieve[j] = false;
                }
            }
        }

        // 将基素数收集到数组中，供分段筛使用
        // 预分配 sqrtLimit/10 ≈ 223 的空间，避免频繁扩容（实际上约有 340 个）
        QVector<int> basePrimes;
        basePrimes.reserve(sqrtLimit / 10);

        for (int i = 2; i < sqrtLimit; ++i) {
            if (baseSieve[i]) {
                basePrimes.append(i);  // 收集基素数
            }
        }

        qDebug() << "Base primes generated:" << basePrimes.size()
                 << "primes up to" << sqrtLimit;

        // ═════════════════════════════════════════════════════════════════
        // 步骤 2 + 3：分段筛阶段——分块处理和统计
        // ═════════════════════════════════════════════════════════════════
        // 每个 chunk 对应一个 [start, end) 区间。对每个区间：
        //   1. 新建一个布尔数组 segment（大小 = 块大小），初始全部为 true
        //   2. 对每个基素数 prime，计算其在 segment 中的第一个倍数位置
        //   3. 从该位置开始，每隔 prime 步标记一个合数
        //   4. 遍历 segment 中仍为 true 的位置，计数
        //
        // 示意图：
        //
        // segment      [0]  [1]  [2]  [3]  ...  [49999]
        //               5    6    7    8              50004
        // 初始         T    T    T    T    ...    T
        // 用 prime=2  T    F    T    F    ...    F     ← 标记偶数
        // 用 prime=3  T    F    T    F    ...    ?
        // 用 prime=5  ...                              ← 标记 5 的倍数
        // ...
        // 最后         T    F    T    F    ...    ?    ← 未标记的就是素数

        int totalCount = 0;            // 累计找到的素数个数

        for (int chunk = 0; chunk < TOTAL_CHUNKS; ++chunk) {

            // ── 取消检查 ──────────────────────────────────────────────
            // 每次处理新块之前都检查取消标志，保证及时响应取消操作
            // m_cancelled.load() 是原子读，从主线程的 store(1) 可见
            //
            // ═══ 注意事项 ══════════════════════════════════════════════
            // 这里不使用 QThread::isInterruptionRequested()！原因是该标志
            // 是「粘性的」（sticky）——一旦被 requestInterruption() 设置，
            // 就永远不会自动清除。如果用它做检查，取消后下一次 process()
            // 调用会在第一个 chunk 立即触发取消检测，导致新 run 直接退出，
            // 表现为「点击开始后进度条直接跳到 100%」。
            //
            // 我们只用 m_cancelled（QAtomicInt），它在 process() 入口
            // 处被重置为 0，是可重入的。
            // ════════════════════════════════════════════════════════════
            if (m_cancelled.load()) {
                qDebug() << "Worker interrupted at chunk" << chunk;
                emit finished();      // 通知主线程工作已结束（被中断）
                return;               // 提前退出
            }

            // ── 计算当前块的起止范围 ──────────────────────────────────
            int start = RANGE_START + chunk * CHUNK_SIZE;   // 起始值（含）
            int end   = qMin(start + CHUNK_SIZE, RANGE_END); // 终止值（不含）
            int segSize = end - start;   // 当前块的实际大小（最后一块可能不满）

            // ── 初始化分段筛 ──────────────────────────────────────────
            // 假设当前块中的所有数都是素数，后续用基素数来标记合数
            QVector<bool> segment(segSize, true);

            // ── 用基素数筛除合数 ──────────────────────────────────────
            // 遍历基素数表，对每个基素数 prime，计算它在当前 segment 内
            // 的第一个倍数，然后以 prime 为步长标记所有合数
            for (int prime : basePrimes) {
                // 优化：如果 prime² > end，说明 prime 在当前 segment 中
                // 没有合数可以筛了（最小的合数 prime*prime 已经超出范围）
                if (prime * prime > end) break;

                // 计算 segment 中第一个需要标记的位置
                // 公式推导：
                //   需要找到最小的 k，使得 k*prime ∈ [start, end)
                //   k = ceil(start / prime) = (start + prime - 1) / prime
                //   同时 k*prime 不能小于 prime²（避免重复标记已经筛过的合数）
                int firstMultiple = ((start + prime - 1) / prime) * prime;
                int first = qMax(prime * prime, firstMultiple);

                // 从 first 开始，每隔 prime 步标记一个合数
                for (int j = first; j < end; j += prime) {
                    segment[j - start] = false;  // 标记为合数
                }
            }

            // ── 统计当前块的素数个数 ──────────────────────────────────
            // segment[i] == true 表示 start + i 是一个素数
            // 注意：必须跳过 n < 2 的情况（0 和 1 不是素数）
            for (int i = 0; i < segSize; ++i) {
                if (segment[i]) {
                    int n = start + i;
                    if (n >= 2) ++totalCount;
                }
            }

            // ── 发射进度更新信号 ──────────────────────────────────────
            // 进度百分比 = (已处理的块数 / 总块数) × 100
            // 每个 chunk 都发一次信号，比原来每 10% 发一次的粒度精细得多
            int percent = static_cast<int>((chunk + 1) * 100.0 / TOTAL_CHUNKS);
            emit progressUpdated(percent);
        }

        // ── 完成：输出结果并发射信号 ──────────────────────────────────
        qDebug() << "Worker finished. Total primes found:" << totalCount;

        emit progressUpdated(100);      // 确保进度条到达 100%
        emit resultsReady(totalCount);  // 传递结果给主线程
    }
    // ── 异常捕获 ──────────────────────────────────────────────────────────
    // 如果计算过程中抛出任何标准异常（如 std::bad_alloc 内存分配失败），
    // 捕获并转换为 Qt 信号传递给主线程显示错误消息，而不是直接崩溃
    catch (const std::exception &e) {
        qDebug() << "Worker error:" << e.what();
        emit errorOccurred(QString::fromUtf8(e.what()));
    }

    // 无论正常完成、被取消还是发生异常，最终都通知主线程工作已结束
    emit finished();
}
