/* ============================================================================
 * test_worker.cpp — DataWorker 的详尽测试
 *
 * 涵盖场景：
 *   场景 1：正常完成 — 发射 startWorker，等待 resultsReady 和 finished
 *   场景 2：取消 → 立即重新开始（bug 复现场景）
 *   场景 3：多次取消 → 重新开始循环
 *   场景 4：中途取消（处理过程中取消后重新开始）
 *   场景 5：信号泄露检测（快速取消多次 + 验证无残留信号）
 *
 * 每个场景使用 QSignalSpy 监控信号，用 QEventLoop 等待异步操作完成。
 * ========================================================================== */

#include <QApplication>
#include <QThread>
#include <QSignalSpy>
#include <QEventLoop>
#include <QTimer>
#include <QDebug>
#include <chrono>
#include <cstdio>

#include "../src/dataworker.h"

// ═══════════════════════════════════════════════════════════════════════════
// 辅助函数
// ═══════════════════════════════════════════════════════════════════════════

/// 等待并处理事件（兼容所有 Qt 版本）
static void waitMs(int ms)
{
    QApplication::processEvents();
    QThread::msleep(static_cast<unsigned long>(ms));
    QApplication::processEvents();
}

/// 等待信号，带超时（秒）
static bool waitForSignal(QSignalSpy &spy, int timeoutSecs = 30)
{
    if (spy.count() > 0) return true;
    // 轮询等待
    for (int i = 0; i < timeoutSecs * 10; ++i) {
        waitMs(100);
        if (spy.count() > 0) return true;
    }
    return false;
}

// ═══════════════════════════════════════════════════════════════════════════
// 场景 1：正常完成测试
// ═══════════════════════════════════════════════════════════════════════════
// 验证：process() 完成后发射 progressUpdated(100)、resultsReady、finished
static bool testNormalCompletion()
{
    printf("[TEST 1] 正常完成测试...\n");

    DataWorker worker;
    QThread thread;
    worker.moveToThread(&thread);
    thread.start();
    waitMs(100);

    QSignalSpy spyProgress(&worker, &DataWorker::progressUpdated);
    QSignalSpy spyResults(&worker, &DataWorker::resultsReady);
    QSignalSpy spyFinished(&worker, &DataWorker::finished);
    QSignalSpy spyError(&worker, &DataWorker::errorOccurred);

    // 触发计算
    QMetaObject::invokeMethod(&worker, "process", Qt::QueuedConnection);

    // 等待 finished（最长 90 秒）
    if (!waitForSignal(spyFinished, 90)) {
        printf("  ❌ 超时：未收到 finished 信号\n");
        thread.quit();
        thread.wait(5000);
        return false;
    }
    waitMs(300);

    // 验证
    bool ok = true;
    if (spyProgress.count() == 0) {
        printf("  ❌ 未收到 progressUpdated\n");
        ok = false;
    }
    if (spyResults.count() == 0) {
        printf("  ❌ 未收到 resultsReady\n");
        ok = false;
    }
    if (spyFinished.count() == 0) {
        printf("  ❌ 未收到 finished\n");
        ok = false;
    }
    if (spyError.count() > 0) {
        printf("  ❌ 收到 errorOccurred: %s\n",
               qPrintable(spyError.first().at(0).toString()));
        ok = false;
    }

    int lastProgress = spyProgress.last().at(0).toInt();
    if (lastProgress != 100) {
        printf("  ❌ 最终进度 = %d%%，应为 100%%\n", lastProgress);
        ok = false;
    }

    int primeCount = spyResults.first().at(0).toInt();
    if (primeCount <= 0) {
        printf("  ❌ 素数总数 = %d\n", primeCount);
        ok = false;
    }

    // 清理
    thread.quit();
    thread.wait(5000);

    if (ok)
        printf("  ✅ 通过：progress=%d次, 素数=%d, 最终进度=%d%%\n",
               (int)spyProgress.count(), primeCount, lastProgress);
    return ok;
}

// ═══════════════════════════════════════════════════════════════════════════
// 场景 2：取消 → 立即重新开始（Bug 复现场景）
// ═══════════════════════════════════════════════════════════════════════════
// 验证：取消后新 run 能正常完成，不会立即退出或跳到 100%
//
// 旧代码的 bug 原因：
//   QThread::requestInterruption() 设置的标志是粘性的，第二次 process()
//   调用时 isInterruptionRequested() 仍为 true，导致在第一个 chunk 就
//   直接退出。修复后仅使用 m_cancelled (QAtomicInt)，它在 process() 入口
//   被重置，可重入。
static bool testCancelThenRestart()
{
    printf("[TEST 2] 取消 → 立即重新开始测试...\n");

    DataWorker worker;
    QThread thread;
    worker.moveToThread(&thread);
    thread.start();
    waitMs(100);

    // ── Run A ──
    QSignalSpy spyProgress(&worker, &DataWorker::progressUpdated);
    QSignalSpy spyFinished(&worker, &DataWorker::finished);

    QMetaObject::invokeMethod(&worker, "process", Qt::QueuedConnection);
    waitMs(200);
    worker.cancel();

    if (!waitForSignal(spyFinished, 60)) {
        printf("  ❌ Run A 未收到 finished\n");
        thread.quit(); thread.wait(5000);
        return false;
    }
    waitMs(200);
    printf("  Run A: progress=%d次\n", (int)spyProgress.count());

    // ── Run B（关键测试）──
    spyProgress.clear();
    QSignalSpy spyResults(&worker, &DataWorker::resultsReady);
    spyFinished.clear();

    QMetaObject::invokeMethod(&worker, "process", Qt::QueuedConnection);

    if (!waitForSignal(spyFinished, 90)) {
        printf("  ❌ Run B 超时：未收到 finished\n");
        thread.quit(); thread.wait(5000);
        return false;
    }
    waitMs(300);

    // 验证 Run B 的进度序列
    bool ok = true;
    if (spyProgress.count() == 0) {
        printf("  ❌ Run B 未收到 progressUpdated\n");
        ok = false;
    }

    int firstProgress = spyProgress.first().at(0).toInt();
    int lastProgress  = spyProgress.last().at(0).toInt();

    printf("  Run B: progress=%d次, 首次=%d%%, 最终=%d%%\n",
           (int)spyProgress.count(), firstProgress, lastProgress);

    // 首次进度必须远小于 100，否则说明粘性标志导致立即退出
    if (firstProgress >= 99) {
        printf("  ❌ Bug! Run B 首次进度 = %d%%，新 run 被旧取消标志立即中断!\n",
               firstProgress);
        ok = false;
    }
    if (lastProgress != 100) {
        printf("  ❌ Run B 最终进度 = %d%%，应为 100%%\n", lastProgress);
        ok = false;
    }
    if (spyResults.count() == 0) {
        printf("  ❌ Run B 未收到 resultsReady\n");
        ok = false;
    }
    int primeCount = spyResults.first().at(0).toInt();
    if (primeCount <= 0) {
        printf("  ❌ Run B 素数总数 = %d\n", primeCount);
        ok = false;
    }

    thread.quit();
    thread.wait(5000);

    if (ok)
        printf("  ✅ 通过：首次=%d%%, 最终=%d%%, 素数=%d\n",
               firstProgress, lastProgress, primeCount);
    return ok;
}

// ═══════════════════════════════════════════════════════════════════════════
// 场景 3：多次取消 → 重新开始循环
// ═══════════════════════════════════════════════════════════════════════════
static bool testMultiCancelRestart()
{
    const int CYCLES = 5;
    printf("[TEST 3] 多次取消重启循环 (%d 次)...\n", CYCLES);

    DataWorker worker;
    QThread thread;
    worker.moveToThread(&thread);
    thread.start();
    waitMs(100);

    for (int i = 0; i < CYCLES; ++i) {
        QSignalSpy spyFinished(&worker, &DataWorker::finished);
        QMetaObject::invokeMethod(&worker, "process", Qt::QueuedConnection);
        waitMs(80 + i * 15);
        worker.cancel();

        if (!waitForSignal(spyFinished, 30)) {
            printf("  ❌ 第 %d 轮：未收到 finished\n", i + 1);
            thread.quit(); thread.wait(5000);
            return false;
        }
        waitMs(100);
        printf("  第 %d 轮取消 ✅\n", i + 1);
    }

    // 最后一轮完整跑完
    QSignalSpy spyResults(&worker, &DataWorker::resultsReady);
    QSignalSpy spyFinished(&worker, &DataWorker::finished);
    QMetaObject::invokeMethod(&worker, "process", Qt::QueuedConnection);

    if (!waitForSignal(spyFinished, 90)) {
        printf("  ❌ 最终轮未收到 finished\n");
        thread.quit(); thread.wait(5000);
        return false;
    }
    waitMs(200);

    if (spyResults.count() == 0) {
        printf("  ❌ 最终轮未收到 resultsReady\n");
        thread.quit(); thread.wait(5000);
        return false;
    }

    int primeCount = spyResults.first().at(0).toInt();
    thread.quit(); thread.wait(5000);

    printf("  ✅ 通过：%d轮取消后正常完成，素数=%d\n", CYCLES, primeCount);
    return true;
}

// ═══════════════════════════════════════════════════════════════════════════
// 场景 4：中途取消（处理过程中取消后重新开始）
// ═══════════════════════════════════════════════════════════════════════════
static bool testMidProcessCancel()
{
    printf("[TEST 4] 处理中取消测试...\n");

    DataWorker worker;
    QThread thread;
    worker.moveToThread(&thread);
    thread.start();
    waitMs(100);

    QSignalSpy spyProgress(&worker, &DataWorker::progressUpdated);
    QSignalSpy spyFinished(&worker, &DataWorker::finished);

    QMetaObject::invokeMethod(&worker, "process", Qt::QueuedConnection);

    // 等待进度到 10%~50%，然后取消
    bool cancelled = false;
    for (int wait = 0; wait < 60; ++wait) {
        waitMs(100);
        if (spyProgress.count() > 0) {
            int cur = spyProgress.last().at(0).toInt();
            if (cur >= 10 && cur <= 70 && !cancelled) {
                worker.cancel();
                cancelled = true;
                printf("  在 %d%% 时取消\n", cur);
                break;
            }
        }
    }
    if (!cancelled) {
        int cur = spyProgress.count() > 0 ? spyProgress.last().at(0).toInt() : 0;
        worker.cancel();
        printf("  在 %d%% 时取消（推迟）\n", cur);
    }

    if (!waitForSignal(spyFinished, 60)) {
        printf("  ❌ 未收到 finished\n");
        thread.quit(); thread.wait(5000);
        return false;
    }
    waitMs(200);
    int cancelProgress = spyProgress.count() > 0
        ? spyProgress.last().at(0).toInt() : 0;

    // 重新开始并完整跑完
    spyFinished.clear();
    QSignalSpy spyResults(&worker, &DataWorker::resultsReady);

    QMetaObject::invokeMethod(&worker, "process", Qt::QueuedConnection);
    if (!waitForSignal(spyFinished, 90)) {
        printf("  ❌ 重新开始未收到 finished\n");
        thread.quit(); thread.wait(5000);
        return false;
    }
    waitMs(200);

    if (spyResults.count() == 0) {
        printf("  ❌ 重新开始未收到 resultsReady\n");
        thread.quit(); thread.wait(5000);
        return false;
    }

    int primeCount = spyResults.first().at(0).toInt();
    thread.quit(); thread.wait(5000);

    printf("  ✅ 通过：取消时进度=%d%%, 重新开始素数=%d\n",
           cancelProgress, primeCount);
    return true;
}

// ═══════════════════════════════════════════════════════════════════════════
// 场景 5：信号泄露检测
// ═══════════════════════════════════════════════════════════════════════════
// 快速取消多次，验证不会有残留信号被错误处理
static bool testSignalLeak()
{
    const int QUICK_CYCLES = 10;
    printf("[TEST 5] 信号泄露检测 (%d次快速取消)...\n", QUICK_CYCLES);

    DataWorker worker;
    QThread thread;
    worker.moveToThread(&thread);
    thread.start();
    waitMs(100);

    for (int i = 0; i < QUICK_CYCLES; ++i) {
        QSignalSpy spyFinished(&worker, &DataWorker::finished);
        QSignalSpy spyResults(&worker, &DataWorker::resultsReady);
        QSignalSpy spyError(&worker, &DataWorker::errorOccurred);

        QMetaObject::invokeMethod(&worker, "process", Qt::QueuedConnection);
        waitMs(15);
        worker.cancel();

        if (!waitForSignal(spyFinished, 30)) {
            printf("  ❌ 第 %d 轮：未收到 finished\n", i + 1);
            thread.quit(); thread.wait(5000);
            return false;
        }
        waitMs(50);

        // 取消的 run 不应有 resultsReady 或 errorOccurred
        if (spyResults.count() > 0) {
            printf("  ❌ 第 %d 轮：取消后收到 resultsReady（信号泄露！）\n", i + 1);
            thread.quit(); thread.wait(5000);
            return false;
        }
        if (spyError.count() > 0) {
            printf("  ❌ 第 %d 轮：取消后收到 errorOccurred（信号泄露！）\n", i + 1);
            thread.quit(); thread.wait(5000);
            return false;
        }
    }

    // 最终完整跑一次
    QSignalSpy spyResults(&worker, &DataWorker::resultsReady);
    QSignalSpy spyFinished(&worker, &DataWorker::finished);
    QMetaObject::invokeMethod(&worker, "process", Qt::QueuedConnection);

    if (!waitForSignal(spyFinished, 90)) {
        printf("  ❌ 最终测试未收到 finished\n");
        thread.quit(); thread.wait(5000);
        return false;
    }
    waitMs(200);

    if (spyResults.count() == 0) {
        printf("  ❌ 最终测试未收到 resultsReady\n");
        thread.quit(); thread.wait(5000);
        return false;
    }

    thread.quit(); thread.wait(5000);
    printf("  ✅ 通过：%d次快速取消无信号泄露，最终正常完成\n", QUICK_CYCLES);
    return true;
}

// ═══════════════════════════════════════════════════════════════════════════
// 主函数
// ═══════════════════════════════════════════════════════════════════════════
int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    printf("╔══════════════════════════════════════════════════════════╗\n");
    printf("║      DataWorker 取消/重启 详尽测试套件                   ║\n");
    printf("╚══════════════════════════════════════════════════════════╝\n\n");

    struct TestCase {
        const char *name;
        bool (*func)();
    } tests[] = {
        {"正常完成",          testNormalCompletion},
        {"取消→重新开始",     testCancelThenRestart},
        {"多次取消重启",      testMultiCancelRestart},
        {"处理中取消",        testMidProcessCancel},
        {"信号泄露检测",      testSignalLeak},
    };

    int total = sizeof(tests) / sizeof(tests[0]);
    int passed = 0, failed = 0;

    for (int i = 0; i < total; ++i) {
        printf("\n───────────────────────────────────────────────────────\n");
        bool ok = tests[i].func();
        if (ok) {
            printf("▶ 测试 %d [%s]: ✅ 通过\n", i + 1, tests[i].name);
            passed++;
        } else {
            printf("▶ 测试 %d [%s]: ❌ 失败\n", i + 1, tests[i].name);
            failed++;
        }
    }

    printf("\n╔══════════════════════════════════════════════════════════╗\n");
    printf("║  测试汇总                                             ║\n");
    printf("╠══════════════════════════════════════════════════════════╣\n");
    printf("║  通过: %d / %d                                      ║\n",
           passed, total);
    printf("║  失败: %d                                             ║\n",
           failed);
    if (failed == 0) {
        printf("╠══════════════════════════════════════════════════════════╣\n");
        printf("║  ✅ 所有测试通过！                                      ║\n");
    } else {
        printf("╠══════════════════════════════════════════════════════════╣\n");
        printf("║  ❌ 存在失败的测试                                      ║\n");
    }
    printf("╚══════════════════════════════════════════════════════════╝\n");

    return failed > 0 ? 1 : 0;
}
