# 项目简介
本项目基于 MIT xv6-RISC-V 教学操作系统，核心目标是引入现代操作系统关键特性，解决 xv6 原有资源隔离不足、调度公平性欠缺的痛点。通过实现容器核心隔离能力与 CFS 完全公平调度算法，提升 xv6 在多任务处理、资源精细化管控场景的实用性，同时保持代码可读性与教学适配性，为操作系统学习提供实践案例。

## 核心功能
### 1. 容器技术基础实现
- 基于 PID 命名空间：实现进程 ID 独立分配，新命名空间内子进程 PID 可从 1 开始，与父命名空间 PID 互不干扰。
- 基于 挂载命名空间：隔离文件系统挂载点，每个命名空间拥有独立根目录与挂载列表，避免目录树污染。
- 新增系统调用：`unshare()` 创建独立命名空间、`setns()` 加入已有命名空间，支持动态隔离配置。

### 2. CFS 调度算法移植
- 替代原有时间片轮转调度，通过 虚拟运行时间（vruntime） 量化 CPU 消耗，实现按进程权重的公平分配。
- 采用 红黑树 管理可运行进程，调度决策时间复杂度从 O (n) 优化至 O (log n)，降低多进程场景开销。
- 支持优先级动态调整：通过 `nice` 值关联进程权重，权重越高获得 CPU 时间占比越大，适配差异化需求。

### 3. 基础能力扩展
- 扩展文件系统：新增 `datastart` 字段划分元数据区与数据区，引入二级索引提升单文件最大容量。
- 新增系统调用 `fsinfo()`：支持查询文件系统核心信息（块数、inode 数、区域布局等），便于调试与验证。
- 兼容原有机制：通过宏定义 `USE_CFS_SCHEDULER` 灵活切换调度算法，不破坏 xv6 原生架构。

## 开发环境
### 硬件要求
- CPU：Intel Core i5-12400F / i5-13400 及以上
- 内存：≥8GB（虚拟机分配 ≥4GB）
- 硬盘：≥50GB 可用空间（虚拟机磁盘 ≥20GB）

### 软件配置
- 宿主系统：Windows 10 及以上（64 位）
- 虚拟机：VMware Workstation Pro + Ubuntu 20.04 LTS 桌面版
- 工具链：Git、build-essential、gdb-multiarch、gcc-riscv64-linux-gnu、binutils-riscv64-linux-gnu、QEMU 4.2
- 源码基础：MIT 官方 xv6-labs-2020（fs 分支）

## 快速开始
首先安装依赖工具链，再卸载默认 QEMU 并安装指定版本：
```bash
# 安装依赖工具
sudo apt-get install git build-essential gdb-multiarch qemu-system-misc gcc-riscv64-linux-gnu binutils-riscv64-linux-gnu

# 卸载默认 QEMU，安装指定 4.2 版本
sudo apt-get remove qemu-system-misc
sudo apt-get install qemu-system-misc=1:4.2-3ubuntu6
```

## 项目结构
```bash
xv6-labs-2020/
├── kernel/
│   ├── sched_cfs.c       # CFS 调度算法核心实现
│   ├── proc.h/.c         # 进程结构体扩展（命名空间、CFS 字段）
│   ├── fs.h/.c           # 文件系统扩展（datastart、二级索引）
│   ├── sysproc.c         # unshare/setns 系统调用实现
│   └── param.h           # 调度算法切换宏定义
├── user/
│   ├── testnamespace.c   # 容器隔离测试程序
│   ├── testcfs.c         # CFS 调度公平性测试程序
│   ├── fsinfo.c          # 文件系统信息查询程序
│   └── sleep.c           # 示例用户程序
└── Makefile              # 编译配置（添加用户程序、链接依赖）
**详细优化请查看设计文档
我们也提供了完整的已编译后的内核，在.zip压缩包中**