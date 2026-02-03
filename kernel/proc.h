#include "spinlock.h"
// Saved registers for kernel context switches.
struct context {
  uint64 ra;
  uint64 sp;

  // callee-saved
  uint64 s0;
  uint64 s1;
  uint64 s2;
  uint64 s3;
  uint64 s4;
  uint64 s5;
  uint64 s6;
  uint64 s7;
  uint64 s8;
  uint64 s9;
  uint64 s10;
  uint64 s11;
};

// Per-CPU state.
struct cpu {
  struct proc *proc;          // The process running on this cpu, or null.
  struct context context;     // swtch() here to enter scheduler().
  int noff;                   // Depth of push_off() nesting.
  int intena;                 // Were interrupts enabled before push_off()?
};

extern struct cpu cpus[NCPU];

// per-process data for the trap handling code in trampoline.S.
// sits in a page by itself just under the trampoline page in the
// user page table. not specially mapped in the kernel page table.
// the sscratch register points here.
// uservec in trampoline.S saves user registers in the trapframe,
// then initializes registers from the trapframe's
// kernel_sp, kernel_hartid, kernel_satp, and jumps to kernel_trap.
// usertrapret() and userret in trampoline.S set up
// the trapframe's kernel_*, restore user registers from the
// trapframe, switch to the user page table, and enter user space.
// the trapframe includes callee-saved user registers like s0-s11 because the
// return-to-user path via usertrapret() doesn't return through
// the entire kernel call stack.
struct trapframe {
  /*   0 */ uint64 kernel_satp;   // kernel page table
  /*   8 */ uint64 kernel_sp;     // top of process's kernel stack
  /*  16 */ uint64 kernel_trap;   // usertrap()
  /*  24 */ uint64 epc;           // saved user program counter
  /*  32 */ uint64 kernel_hartid; // saved kernel tp
  /*  40 */ uint64 ra;
  /*  48 */ uint64 sp;
  /*  56 */ uint64 gp;
  /*  64 */ uint64 tp;
  /*  72 */ uint64 t0;
  /*  80 */ uint64 t1;
  /*  88 */ uint64 t2;
  /*  96 */ uint64 s0;
  /* 104 */ uint64 s1;
  /* 112 */ uint64 a0;
  /* 120 */ uint64 a1;
  /* 128 */ uint64 a2;
  /* 136 */ uint64 a3;
  /* 144 */ uint64 a4;
  /* 152 */ uint64 a5;
  /* 160 */ uint64 a6;
  /* 168 */ uint64 a7;
  /* 176 */ uint64 s2;
  /* 184 */ uint64 s3;
  /* 192 */ uint64 s4;
  /* 200 */ uint64 s5;
  /* 208 */ uint64 s6;
  /* 216 */ uint64 s7;
  /* 224 */ uint64 s8;
  /* 232 */ uint64 s9;
  /* 240 */ uint64 s10;
  /* 248 */ uint64 s11;
  /* 256 */ uint64 t3;
  /* 264 */ uint64 t4;
  /* 272 */ uint64 t5;
  /* 280 */ uint64 t6;
};

// 枚举：命名空间类型定义
// 用于区分不同种类的命名空间，便于后续针对性管理（如PID隔离、挂载点隔离）
enum namespace_type {
  NSTYPE_PID,       // PID命名空间类型：用于实现进程ID的隔离，不同PID命名空间内PID可重复
  NSTYPE_MOUNT,     // 挂载命名空间类型：用于实现文件系统挂载点的隔离，不同命名空间有独立挂载目录树
  NSTYPE_MAX        // 命名空间类型最大值：作为边界标记，用于合法性校验（如参数验证）和数组大小定义
};

// PID命名空间结构体：管理单个PID命名空间的核心信息
// 实现进程ID的隔离与管理，每个PID命名空间有独立的PID分配和进程列表
struct pid_namespace {
  struct spinlock lock;        // 自旋锁：保护该PID命名空间的并发访问（防止多进程同时操作PID分配/进程列表）
  int next_pid;                // 下一个可用的PID：在当前PID命名空间内，用于分配新进程的本地PID
  int level;                   // 命名空间层级：0表示全局根PID命名空间，子命名空间层级递增（用于构建命名空间树形结构）
  struct pid_namespace *parent;// 父PID命名空间指针：指向当前命名空间的父命名空间，构成父子层级关系
  struct proc *proc_list;      // 进程列表头指针：指向当前PID命名空间内的第一个进程，用于遍历该命名空间下的所有进程
}; 

// 挂载命名空间结构体：管理单个挂载命名空间的核心信息
// 实现文件系统挂载点的隔离，每个挂载命名空间有独立的根目录和挂载列表
struct mount_namespace {
  struct spinlock lock;        // 自旋锁：保护该挂载命名空间的并发访问（防止多进程同时修改挂载点/根目录）
  struct inode *root;          // 根目录inode指针：指向当前挂载命名空间的根目录（/），不同命名空间可映射不同根目录
  struct mount *mounts;        // 挂载列表头指针：指向当前挂载命名空间内的第一个挂载项，管理该命名空间的所有文件系统挂载关系
}; 

// 组合式命名空间结构体：整合多种类型的命名空间，提供统一的命名空间管理入口
// 避免为每种命名空间单独维护引用计数，简化进程与命名空间的关联逻辑
struct namespace {
  struct pid_namespace *pid_ns;    // 指向关联的PID命名空间（可为NULL，表示未使用PID隔离）
  struct mount_namespace *mnt_ns;  // 指向关联的挂载命名空间（可为NULL，表示未使用挂载隔离）
  int refcnt;                      // 引用计数：记录当前有多少个进程关联该命名空间，用于资源自动释放（引用计数为0时释放内存）
}; 
struct namespace *create_namespace(struct namespace *parent);
void set_global_root(struct inode *root); 
enum procstate { UNUSED, SLEEPING, RUNNABLE, RUNNING, ZOMBIE };
/**
 * @brief 红黑树节点结构体：用于CFS调度器的就绪进程排序管理
 * @details 红黑树是一种自平衡二叉查找树，保证插入、删除、查找的时间复杂度为O(logM)（M为就绪进程数）
 *          CFS调度器通过该节点将进程组织到红黑树中，按vruntime（虚拟运行时间）升序排列
 */
struct rb_node {
  struct rb_node *left;    // 左孩子节点：指向vruntime更小的进程节点
  struct rb_node *right;   // 右孩子节点：指向vruntime更大的进程节点
  struct rb_node *parent;  // 父节点：用于红黑树的遍历和重平衡操作
  int color;               // 节点颜色：0表示黑色，1表示红色（红黑树的核心属性，用于维护树的平衡）
};

/**
 * @brief 红黑树根节点结构体：封装红黑树的根节点，便于管理整棵红黑树
 * @details 作为红黑树的入口，通过rb_node指针指向红黑树的实际根节点
 */
struct rb_root {
  struct rb_node *rb_node; // 指向红黑树的根节点，若为NULL表示红黑树为空
};

struct proc {
  struct spinlock lock;    // 进程自旋锁：保护该进程结构体中的临界字段，防止多核并发修改

  // 以下字段的访问必须持有p->lock锁
  enum procstate state;    // 进程状态（UNUSED/RUNNABLE/RUNNING/SLEEPING/ZOMBIE等）
  void *chan;              // 睡眠通道：非NULL时，表示进程在此通道上休眠（等待IO/事件完成）
  int killed;              // 进程终止标记：非0表示该进程已被杀死，需要退出
  int xstate;              // 进程退出状态：用于返回给父进程的wait系统调用
  int pid;                 // 进程ID：唯一标识一个进程
  int ns_pid;                  //命名空间内的进程号
  // 访问该字段必须持有wait_lock锁
  struct proc *parent;     // 父进程指针：用于进程的父子关系管理（如父进程等待子进程退出）

  // 以下字段为进程私有属性，访问时无需持有p->lock锁
  uint64 kstack;           // 进程内核栈的虚拟地址：每个进程有独立的内核栈
  uint64 sz;               // 进程内存大小（字节）：包含用户态地址空间的所有内存
  pagetable_t pagetable;   // 用户页表：映射进程的用户态虚拟地址到物理地址
  struct trapframe *trapframe; // 陷阱帧：保存进程陷入内核态时的寄存器状态（用于 trampoline.S）
  struct context context;  // 进程上下文：保存进程的执行上下文（栈指针、程序计数器等），用于swtch()切换
  struct file *ofile[NOFILE]; // 打开文件描述符表：最多支持NOFILE个打开文件
  struct inode *cwd;       // 当前工作目录的inode节点：记录进程的当前工作路径
  char name[16];           // 进程名称（最多15个字符+结束符）：用于调试和进程标识
  struct namespace *ns;        //改动：添加命名空间
  uint64 vruntime;         // 进程虚拟运行时间：CFS调度的核心排序依据，越小越优先被调度
  int nice;                // 进程优先级调整值（nice值）：范围[-20, 19]，-20优先级最高，19优先级最低
  uint64 weight;           // 进程权重：由nice值计算而来，决定CPU资源分配比例，权重越高获得CPU时间越多
  uint64 start_time;       // 进程本次执行的起始时间：用于计算实际运行时长（delta_exec = 当前时间 - start_time）
  struct rb_node rb_node;  // 红黑树节点：将当前进程挂载到CFS调度器的红黑树就绪队列中
};

/**
 * @brief CFS调度器运行队列结构体：管理所有就绪进程的核心结构
 * @details 维护CFS调度所需的就绪进程集合、当前运行进程、最小虚拟运行时间等关键信息
 */
struct cfs_rq {
  struct rb_root tasks_timeline; // 就绪进程红黑树：按进程vruntime升序排列，管理所有就绪态进程
  struct proc *curr;             // 当前正在该队列上运行的进程：用于跟踪当前执行的进程
  uint64 min_vruntime;           // 队列中所有进程的最小虚拟运行时间：用于CFS调度的公平性优化和vruntime校准
  struct spinlock lock;          // 运行队列自旋锁：保护该cfs_rq结构体的临界字段，防止多核并发操作就绪队列
};

/**
 * @brief 全局CFS调度器运行队列：所有就绪进程统一挂载到该全局队列中
 * @details 外部文件可通过该全局变量访问CFS调度队列，执行进程的入队、出队和调度选择操作
 */
extern struct cfs_rq cfs_rq;
