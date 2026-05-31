# QThread — Qt 线程实战项目：Worker 对象模式

## 📌 项目概述

本项目是一个**基于 Qt5 Widgets 的素数计算器**，使用**分段埃拉托色尼筛法**（Segmented Sieve of Eratosthenes）扫描 0 ~ 5,000,000 范围内的素数。

**核心价值不在于「算素数」，而在于展示正确的 Qt 多线程编程实践。**

项目从零演示了：

- ✅ Qt 官方推荐的 **Worker 对象模式**（而非继承 QThread）
- ✅ 跨线程信号/槽的自动队列调度
- ✅ 线程安全的**无锁取消机制**（`QAtomicInt`）
- ✅ **取消 → 立即重新开始**的竞态防护设计
- ✅ 线程复用的生命周期管理

---

## 🏗️ 架构设计

### 整体结构

```
QThread/
├── src/                          # 源代码目录
│   ├── main.cpp                  # 入口点：Fusion 风格 QApplication
│   ├── mainwindow.h/cpp          # 主窗口：UI + 线程生命周期管理
│   ├── dataworker.h/cpp          # Worker：素数计算（运行在子线程）
│   ├── mainwindow.ui             # UI 布局（Qt Designer）
│   └── QThread.pro               # Qt 项目文件
├── test/
│   ├── test_worker.cpp           # 详尽的多场景测试套件
│   └── test.pro                  # 测试项目文件
├── bin/                          # 输出目录（gitignored）
├── temp/                         # 临时编译文件（gitignored）
└── ReadMe.md                     # 本文档
```

### 线程模型

```
主线程（UI 线程）                   子线程（工作线程）
┌──────────────────┐              ┌──────────────────────────┐
│ MainWindow       │              │ DataWorker               │
│  ┌──────────┐    │              │  ┌─────────────────┐     │
│  │ QThread  │────┼── 创建/管理 ──▶  │ QThread::exec() │     │
│  │(管理器)  │    │              │  │ (事件循环)      │     │
│  └──────────┘    │              │  └────────┬────────┘     │
│                  │              │           │               │
│  emit start──┐   │  QueuedConnection ↓       │               │
│  startWorker┐│   │───────────────▶│  process() 执行计算    │
│  │          ▼│   │              │           │               │
│  │ onProgress │◀──┤progressUpdated│◀──────────┘               │
│  │ onResults  │◀──┤resultsReady  │◀──────────┘               │
│  │ onError    │◀──┤errorOccurred │◀──────────┘               │
│  │ onFinished │◀──┤finished      │◀──────────┘               │
│  └────────────┘   │              │                           │
└──────────────────┘              └──────────────────────────┘
```

#### 核心原则

| 原则 | 说明 |
|---|---|
| **UI 只在主线程操作** | MainWindow 从不把 UI 指针传给 Worker |
| **耗时运算在子线程** | `process()` 通过 `moveToThread` 在子线程事件循环中执行 |
| **跨线程通信只走信号/槽** | Qt 自动检测线程边界，使用 `QueuedConnection` |
| **共享状态用原子变量** | 取消标志使用 `QAtomicInt`，无锁安全 |

---

## ⚙️ 关键技术实现

### 1. Worker 对象模式 vs 继承 QThread

| 方面 | 🚫 继承 QThread（过时） | ✅ Worker 对象模式（本项目） |
|---|---|---|
| 职责划分 | QThread 既要管理线程又要执行业务 | QThread 只管事件循环，QObject 只管业务 |
| 信号/槽 | 需要在 QThread 子类中定义 | 任何 QObject 都可以，天然支持跨线程 |
| 灵活性 | 只能重写 `run()` 执行一个任务 | 多个槽函数，不同信号触发不同操作 |
| Qt 官方推荐 | ❌ 反对 | ✅ 推荐 |

```cpp
// ✅ 本项目采用的方式
m_worker = new DataWorker;               // 业务对象（无父对象）
m_workerThread = new QThread(this);      // 线程管理器
m_worker->moveToThread(m_workerThread);  // 将业务移入子线程
m_workerThread->start();                 // 启动事件循环

// 此后通过信号触发的 process() 在子线程执行
connect(this, &MainWindow::startWorker,
        m_worker, &DataWorker::process);
```

### 2. moveToThread 详解

`m_worker->moveToThread(m_workerThread)` 改变 Worker 对象的**线程亲缘性**（thread affinity）：

- 调用前：`m_worker->thread()` 指向主线程
- 调用后：`m_worker->thread()` 指向 `m_workerThread`

**影响：** Qt 信号/槽连接时默认使用 `Qt::AutoConnection`，其判断逻辑：

```
如果 发送者->thread() ≠ 接收者->thread()
  → 使用 QueuedConnection（跨线程队列调用）
否则
  → 使用 DirectConnection（同线程直接调用）
```

因为 `m_worker` 在子线程中，`emit startWorker()` 时 `process()` 被排入子线程事件循环，**主线程不阻塞**。

**约束：** Worker 对象不能有父对象（或父对象在同一线程），否则 `moveToThread` 会失败。

### 3. 线程安全取消机制（QAtomicInt）

```cpp
// dataworker.h
QAtomicInt m_cancelled{0};

// dataworker.cpp
void DataWorker::cancel() { m_cancelled.store(1); }

void DataWorker::process()
{
    m_cancelled.store(0);  // 每次开始前重置
    for (int chunk = 0; chunk < TOTAL_CHUNKS; ++chunk) {
        if (m_cancelled.load()) {  // 每块前检查
            emit finished();
            return;
        }
        // ... 计算 ...
    }
}
```

**为什么不使用 `QThread::requestInterruption()`？**

`isInterruptionRequested()` 标志是**粘性的**（sticky）——一旦设置就**永远不会自动清除**。如果用它做取消检测：

1. 用户点「取消」→ `requestInterruption()` 设置标志
2. 用户点「开始」→ 新的 `process()` 调用
3. `isInterruptionRequested()` 仍为 `true` → 第一个 chunk 就退出
4. 表现为「点击开始后进度条直接跳到 100%」

`QAtomicInt` 在 `process()` 入口处手动重置为 0，**是可重入的**。

### 4. 取消 → 立即重新开始 竞态防护

```
问题场景：
① 用户点击「取消」→ Worker 检测到 → emit finished() 排队到主线程
② 用户快速点击「开始」→ onStart() 重置 m_cancelled = false
③ ①中残留的 finished() 到达主线程 → onWorkerFinished()
   看到 m_cancelled == false（被②重置了）→ 误将进度条设为 100% ❌

解决方案（onStart 中的 disconnect + reconnect）：
① 先 disconnect 所有旧连接 → 残留的 finished() 找不到接收者 → 被安全丢弃
② 再重新 connect 所有新连接
③ 最后 emit startWorker() 开始新 run
```

这个 bug 是在项目中实际遇到并修复的，完整的测试覆盖见 `test/test_worker.cpp`。

### 5. 线程复用设计

很多教程在每次点击「开始」时创建新的 QThread 和 Worker，完成后用 `deleteLater` 销毁。这导致频繁的线程创建/销毁开销。

本项目采用**线程复用模式**：

- 构造函数中创建一次 Worker 和 Thread
- 线程启动事件循环后**不退出**，等待下一次信号触发
- 窗口关闭时统一清理

```cpp
void MainWindow::setupWorker()
{
    m_worker = new DataWorker;
    m_workerThread = new QThread(this);
    m_worker->moveToThread(m_workerThread);
    // ... 连接信号 ...
    m_workerThread->start();  // 线程启动后事件循环持续运行
}
```

### 6. 析构安全——有顺序的资源清理

清理顺序至关重要：

```cpp
MainWindow::~MainWindow()
{
    // 步骤 1：停止子线程
    m_worker->cancel();
    m_workerThread->requestInterruption();
    m_workerThread->quit();
    m_workerThread->wait(3000);

    // 步骤 2：手动删除 Worker（它没有父对象）
    delete m_worker;

    // 步骤 3：删除 UI（自动释放子对象，包括 m_workerThread）
    delete ui;
}
```

---

## 🧮 核心算法：分段埃拉托色尼筛法

```
复杂度对比（以 5,000,000 为例）：
  试除法：  O(N·√N)       ≈ 1.1×10¹⁰ 次操作 → 数分钟
  分段筛法：O(N·log·log·N) ≈ 1.0×10⁷  次操作 → < 1 秒
  ─── 约 1000 倍加速 ───
```

### 算法步骤

```
步骤 1：预筛
  筛出 sqrt(5,000,000) ≈ 2,236 以内的基素数（约 340 个）

步骤 2：分段处理
  每次加载一个 chunk（50,000 个数）：
    segment [    0,    1,    2,    3,  ... , 49999]
    value   [5e4, 5e4+1, 5e4+2, 5e4+3, ... , 1e5-1]
    初始    [  T,    T,    T,    T,  ... ,   T  ]
    prime=2 [  T,    F,    T,    F,  ... ,   F  ]  ← 标记偶数
    prime=3 [  T,    F,    T,    F,  ... ,   ?  ]  ← 标记 3 的倍数
    ...                                            
    最终    [  T,    F,    T,    F,  ... ,   ?  ]  ← 未标记的就是素数

步骤 3：统计
  遍历 segment，统计未被标记的位置，累加素数总数
```

### 为什么分段？

| 方案 | 内存占用 | 适用场景 |
|---|---|---|
| 普通筛 | `bool[RANGE_END+1]` ≈ 5MB | 范围较小 |
| 分段筛 | `bool[CHUNK_SIZE]` ≈ 50KB | 范围可达 10 亿级（本项目 5,000,000 只是演示） |

分段筛的另一好处：**每块完成后可以发射进度信号**，天然支持进度条更新。

---

## 🧪 测试套件

`test/test_worker.cpp` 包含了 **5 个详尽测试场景**，覆盖正常流程和边缘竞态：

| 测试 | 说明 |
|---|---|
| **场景 1**：正常完成 | 验证 `progressUpdated(100)` + `resultsReady` + `finished` |
| **场景 2**：取消 → 立即重新开始 | 核心 Bug 复现测试：验证粘性标志问题已修复 |
| **场景 3**：多次取消 → 重新开始循环 | 5 次取消后再次完整运行，验证稳定性 |
| **场景 4**：处理中取消 | 等待进度到 10%~50% 时取消，验证部分计算后可重新开始 |
| **场景 5**：信号泄露检测 | 10 次快速取消，验证无残留信号 |

运行测试：

```bash
cd test
qmake test.pro
make
../bin/test_worker.exe
```

---

## 🔧 构建与运行

### 前置条件

- Qt 5.x（Core, Gui, Widgets）
- 支持 C++11 的编译器（MSVC 2015+ / GCC 4.8+ / Clang）

### 构建

```bash
# 主程序
cd src
qmake QThread.pro
make                      # Linux/macOS
nmake                     # Windows (MSVC)

../bin/QThread.exe        # 运行
```

```bash
# 测试程序
cd test
qmake test.pro
make/nmake
../bin/test_worker.exe
```

---

## 📂 文件清单

| 文件 | 职责 |
|---|---|
| `src/main.cpp` | 程序入口，创建 QApplication + MainWindow |
| `src/mainwindow.h` | MainWindow 声明：线程管理、UI 槽函数 |
| `src/mainwindow.cpp` | MainWindow 实现：setupWorker、onStart/onCancel、信号响应 |
| `src/dataworker.h` | DataWorker 声明：process()、取消标志、信号定义 |
| `src/dataworker.cpp` | DataWorker 实现：分段筛法素数计算 |
| `src/mainwindow.ui` | Qt Designer 布局文件 |
| `src/QThread.pro` | 主程序 Qt 项目文件 |
| `test/test_worker.cpp` | 多场景线程安全测试 |
| `test/test.pro` | 测试程序 Qt 项目文件 |

---

## 🎯 项目亮点总结

1. **正确的线程模式**：Worker 对象 + `moveToThread`，而非继承 QThread
2. **无锁取消**：`QAtomicInt` 替代互斥锁，轻量级线程安全
3. **可重入的取消标志**：避免 `QThread::isInterruptionRequested()` 的粘性 Bug
4. **竞态防护**：`disconnect + reconnect` 模式避免残留信号误触发
5. **线程复用**：避免频繁创建/销毁线程的开销
6. **安全的析构**：严格按照「停止线程 → 删除 Worker → 删除 UI」的顺序清理
7. **详尽的测试**：5 个场景覆盖正常、取消、竞态、信号泄露
8. **高性能算法**：分段筛比试除法快约 1000 倍，支持进度报告
9. **中文注释**：全部源码包含详尽的中文注释，适合作为 Qt 学习参考
