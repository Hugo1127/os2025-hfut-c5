#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include <stddef.h>
struct cpu cpus[NCPU];

struct proc proc[NPROC];

struct proc *initproc;

// 全局组合式命名空间指针：指向系统的根命名空间（全局默认命名空间）
// 所有新创建的进程在未调用unshare/setns时，默认关联该全局命名空间
// 作为系统命名空间树形结构的根节点，所有自定义命名空间均衍生自它
struct namespace *global_ns;

// 全局PID命名空间实例：系统级默认PID命名空间（对应namespace_type的NSTYPE_PID）
// 其层级（level）为0，是所有自定义PID命名空间的父命名空间
// 全局范围内的进程若未使用PID隔离，均归属于该PID命名空间管理
struct pid_namespace global_pid_ns;

// 全局挂载命名空间实例：系统级默认挂载命名空间（对应namespace_type的NSTYPE_MOUNT）
// 维护系统默认的根目录（/）和全局文件系统挂载列表
// 未进行挂载隔离的进程，均使用该挂载命名空间的文件系统视图
struct mount_namespace global_mount_ns;

int nextpid = 1;
struct spinlock pid_lock;

extern void forkret(void);
static void wakeup1(struct proc *chan);
static void freeproc(struct proc *p);
static struct pid_namespace *create_pid_ns(struct pid_namespace *parent);
static struct mount_namespace *create_mount_ns(struct mount_namespace *parent);
extern char trampoline[]; // trampoline.S


// Allocate a page for each process's kernel stack.
// Map it high in memory, followed by an invalid
// guard page.
void
proc_mapstacks(pagetable_t kpgtbl) {
  struct proc *p;
  
  for(p = proc; p < &proc[NPROC]; p++) {
    char *pa = kalloc();
    if(pa == 0)
      panic("kalloc");
    uint64 va = KSTACK((int) (p - proc));
    kvmmap(kpgtbl, va, (uint64)pa, PGSIZE, PTE_R | PTE_W);
  }
}

// 功能：创建一个新的PID命名空间
// 参数：parent - 父PID命名空间指针（可为NULL，标识创建根PID命名空间）
// 返回值：成功返回新创建的PID命名空间指针，失败返回0（内存分配失败）
static struct pid_namespace *
create_pid_ns(struct pid_namespace *parent)
{
  // 从内核堆中分配内存，用于存储新的PID命名空间结构体
  struct pid_namespace *ns = kalloc();
  // 内存分配失败时，返回空指针
  if(!ns) return 0;
  
  // 初始化PID命名空间的自旋锁，锁名称为"pid_ns"，用于保护并发访问
  initlock(&ns->lock, "pid_ns");
  // 初始化当前PID命名空间的下一个可用PID为1（PID从1开始分配，0通常保留）
  ns->next_pid = 1;
  // 初始化命名空间层级：若存在父命名空间，子层级为父层级+1；否则为0（根命名空间层级）
  ns->level = parent ? parent->level + 1 : 0;
  // 初始化父命名空间指针，指向传入的父PID命名空间
  ns->parent = parent;
  // 初始化进程列表为空（新创建的PID命名空间暂无关联进程）
  ns->proc_list = 0;
  
  // 返回新创建并初始化完成的PID命名空间指针
  return ns;
}

// 功能：创建一个新的挂载命名空间（mount namespace）
//       支持基于父挂载命名空间复制根目录引用，根命名空间则使用系统全局根inode
//       用于实现文件系统挂载点的隔离，不同挂载命名空间拥有独立的根目录和挂载列表
// 参数：parent - 父挂载命名空间指针（可为NULL，标识创建系统根挂载命名空间）
// 返回值：成功返回新创建的挂载命名空间指针，失败返回0（内核内存分配失败）
static struct mount_namespace *
create_mount_ns(struct mount_namespace *parent)
{
  // 从内核堆中分配内存，用于存储新的挂载命名空间结构体
  struct mount_namespace *ns = kalloc();
  // 内存分配失败（如内核内存不足），直接返回空指针标识创建失败
  if(!ns) return 0;
  
  // 初始化挂载命名空间的自旋锁，锁名称为"mount_ns"
  // 用于保护该命名空间内的并发操作（如修改挂载列表、更新根目录等），防止数据竞争
  initlock(&ns->lock, "mount_ns");
  
  // 根据是否存在父命名空间，分两种情况初始化新命名空间的根目录inode
  // For the root namespace, use the global root inode
  if(parent) {
    // 有父挂载命名空间：从父命名空间中复制根目录inode的引用（idup会增加inode的引用计数）
    // 保证父子命名空间初始拥有相同的根目录视图，后续可独立修改挂载点不相互影响
    ns->root = idup(parent->root);
  } else {
    // 无父挂载命名空间（创建系统根挂载命名空间）：使用系统全局根inode
    // ROOTDEV：根设备编号，ROOTINO：根目录的inode编号，iget用于获取对应inode并增加引用计数
    ns->root = 0;
  }
  
  // 初始化新挂载命名空间的挂载列表为空（暂无任何文件系统挂载项）
  // 后续可通过挂载系统调用（如mount）向该列表中添加挂载项
  ns->mounts = 0;
  
  // 返回初始化完成的新挂载命名空间指针
  return ns;
}

// 功能：创建一个新的组合式命名空间（整合PID命名空间和挂载命名空间）
// 参数：parent - 父组合式命名空间指针（可为NULL，标识创建全局根命名空间）
// 返回值：成功返回新创建的组合式命名空间指针，失败返回0（内存分配或子命名空间创建失败）
struct namespace *
create_namespace(struct namespace *parent)
{
  // 从内核堆中分配内存，用于存储新的组合式命名空间结构体
  struct namespace *ns = kalloc();
  // 内存分配失败时，返回空指针
  if(!ns) return 0;
  
  // 初始化组合式命名空间的引用计数为1（当前创建者持有第一个引用）
  ns->refcnt = 1;
  
  // 判断是否存在父命名空间，分两种情况创建子命名空间/根命名空间
  if(parent) {
    // 有父命名空间：基于父命名空间的PID命名空间，创建子PID命名空间
    ns->pid_ns = create_pid_ns(parent->pid_ns);
    // 有父命名空间：基于父命名空间的挂载命名空间，创建子挂载命名空间
    ns->mnt_ns = create_mount_ns(parent->mnt_ns);
  } else {
    // 无父命名空间：创建根PID命名空间（传入NULL标识无父）
    ns->pid_ns = create_pid_ns(0);
    // 无父命名空间：创建根挂载命名空间（传入NULL标识无父）
    ns->mnt_ns = create_mount_ns(0);
  }
  
  // 异常处理：若PID命名空间或挂载命名空间创建失败，需要清理已分配的资源
  if(!ns->pid_ns || !ns->mnt_ns) {
    // 若PID命名空间已成功创建，释放其占用的内核内存
    if(ns->pid_ns) kfree(ns->pid_ns);
    // 若挂载命名空间已成功创建，释放其占用的内核内存
    if(ns->mnt_ns) kfree(ns->mnt_ns);
    // 释放组合式命名空间本身占用的内核内存
    kfree(ns);
    // 资源清理完成后，返回空指针标识创建失败
    return 0;
  }
  
  // 返回新创建并初始化完成的组合式命名空间指针
  return ns;
}

// 功能：内核启动阶段初始化进程表（proc table），同时完成全局命名空间的初始化
//       为所有进程预初始化自旋锁和内核栈，为后续进程创建（fork/exec）提供基础环境
// 调用时机：内核启动初期（boot time），在main函数中早期调用，无前置依赖（除内核基础内存初始化）
void
procinit(void)
{
  struct proc *p;  // 遍历进程表的临时指针，用于逐个初始化进程结构体

  // 1. 初始化PID分配锁（pid_lock），锁名称为"nextpid"
  //    该锁用于保护全局下一个可用PID（next_pid）的原子分配，防止多CPU并发分配PID导致重复
  initlock(&pid_lock, "nextpid");

  // 2. 遍历整个进程表（proc数组，范围从proc起始到&proc[NPROC]，共NPROC个进程槽位）
  //    逐个初始化每个进程结构体的基础属性
  for(p = proc; p < &proc[NPROC]; p++) {
      // 初始化当前进程结构体的自旋锁（p->lock），锁名称为"proc"
      // 该锁用于保护单个进程的状态（state）、命名空间（ns）、PID等成员的并发访问
      initlock(&p->lock, "proc");
      // 为当前进程分配内核栈地址（kstack）
      // KSTACK宏：根据进程在进程表中的索引（p - proc）计算对应的内核栈基地址
      // 每个进程拥有独立的内核栈，避免栈数据冲突，支撑内核态上下文切换
      p->kstack = KSTACK((int) (p - proc));
  }

  // 3. 初始化全局组合式命名空间（系统根命名空间）
  //    调用create_namespace并传入NULL参数，表示创建无父命名空间的系统根命名空间
  //    后续所有自定义命名空间均以该全局命名空间为父节点衍生
  global_ns = create_namespace(0);

  // 4. 异常检查：判断全局命名空间是否初始化成功
  //    若global_ns为NULL，说明内核内存不足或子命名空间（PID/挂载）创建失败
  //    触发panic终止系统，避免后续进程使用无效的全局命名空间导致内核崩溃
  if(!global_ns)
    panic("failed to create global namespace");
  // 5. 初始化CFS调度器运行队列
  cfs_init();
}

// 功能：为系统全局挂载命名空间设置根目录inode
//       用于初始化全局挂载命名空间的根目录，替代默认的空/无效根目录，支撑整个系统的文件系统访问
// 调用约束：该函数必须在**文件系统初始化完成后**调用
//       （原因：文件系统未初始化时，根inode无效，且global_ns/mnt_ns尚未完成初始化，调用无意义）
// 参数：root - 有效的根目录inode指针（已通过iget/idup获取，引用计数已递增），用于设置为全局挂载命名空间的根目录
void
set_global_root(struct inode *root)
{
  // 先校验全局命名空间和全局挂载命名空间是否有效（非空）
  // 避免对空指针进行解引用操作，防止内核非法内存访问
  if(global_ns && global_ns->mnt_ns) {
    // 1. 获取全局挂载命名空间的自旋锁
    //    保护根目录inode的修改操作，防止并发冲突（如其他进程同时读取/修改全局根目录）
    acquire(&global_ns->mnt_ns->lock);

    // 2. 若全局挂载命名空间已有旧的根目录inode，先释放它
    //    iput函数：减少inode的引用计数，若引用计数归0，则自动释放inode对应的资源
    //    避免旧inode未释放导致的内存泄漏和资源占用
    if(global_ns->mnt_ns->root)
      iput(global_ns->mnt_ns->root);

    // 3. 将新的根目录inode赋值给全局挂载命名空间的root成员
    //    此后，所有使用全局挂载命名空间的进程，都会以该inode作为文件系统根目录
    global_ns->mnt_ns->root = root;

    // 4. 释放全局挂载命名空间的自旋锁
    //    完成临界区操作，允许其他进程访问/修改全局挂载命名空间
    release(&global_ns->mnt_ns->lock);
  }
  // 若global_ns或global_ns->mnt_ns无效（未初始化），则直接跳过操作，不做任何处理
}
// Must be called with interrupts disabled,
// to prevent race with process being moved
// to a different CPU.
int
cpuid()
{
  int id = r_tp();
  return id;
}

// Return this CPU's cpu struct.
// Interrupts must be disabled.
struct cpu*
mycpu(void) {
  int id = cpuid();
  struct cpu *c = &cpus[id];
  return c;
}

// Return the current struct proc *, or zero if none.
struct proc*
myproc(void) {
  push_off();
  struct cpu *c = mycpu();
  struct proc *p = c->proc;
  pop_off();
  return p;
}

int
allocpid() {
  int pid;
  
  acquire(&pid_lock);
  pid = nextpid;
  nextpid = nextpid + 1;
  release(&pid_lock);

  return pid;
}

// 功能：从进程表中分配一个未使用的进程结构体，并初始化其内核运行所需状态
//       分配成功后会持有该进程的锁（p->lock），失败返回空指针
// 参数：ns - 要关联到新进程的组合式命名空间指针（可为NULL，此时使用全局PID作为命名空间PID）
// 返回值：成功返回初始化完成的进程结构体指针（持有p->lock），失败返回0（无空闲进程/内存分配失败）
static struct proc*
allocproc(struct namespace *ns)
{
  struct proc *p;  // 遍历进程表的临时进程结构体指针

  // 遍历内核进程表（proc数组，大小为NPROC），寻找状态为UNUSED的空闲进程
  for(p = proc; p < &proc[NPROC]; p++) {
    // 先获取当前进程的锁，防止并发情况下进程状态被修改
    acquire(&p->lock);
    // 检查进程状态是否为未使用（UNUSED），找到空闲进程则跳转到found标签进行初始化
    if(p->state == UNUSED) {
      goto found;
    } else {
      // 若当前进程已被使用，释放锁并继续遍历下一个进程
      release(&p->lock);
    }
  }
  // 遍历完所有进程均无空闲，返回0标识分配失败
  return 0;

found:  // 找到空闲进程后的初始化入口
  // 为新进程分配全局唯一PID（系统级PID，不受命名空间隔离影响）
  p->pid = allocpid();

  // 若传入了有效的命名空间指针，则为进程分配该命名空间内的本地PID
  if(ns) {
    // 获取PID命名空间的自旋锁，保护next_pid的并发修改（防止多进程同时分配本地PID）
    acquire(&ns->pid_ns->lock);
    // 将当前命名空间的下一个可用PID赋值给进程的命名空间本地PID（ns_pid）
    p->ns_pid = ns->pid_ns->next_pid;
    // 命名空间的下一个可用PID自增，为下一个进程分配做准备
    ns->pid_ns->next_pid++;
    // 释放PID命名空间的自旋锁，完成本地PID分配
    release(&ns->pid_ns->lock);
  } else {
    // 若未传入命名空间，为了向后兼容，将全局PID作为进程的命名空间本地PID
    p->ns_pid = p->pid;
  }

  // 为进程分配陷阱帧（trapframe）页面，用于保存用户态与内核态切换时的上下文
  if((p->trapframe = (struct trapframe *)kalloc()) == 0){
    // 内存分配失败，释放当前进程的锁并返回0
    release(&p->lock);
    return 0;
  }

  // 为进程创建一个空的用户页表，用于映射用户态地址空间
  p->pagetable = proc_pagetable(p);
  if(p->pagetable == 0){
    // 用户页表创建失败，调用freeproc释放已为该进程分配的资源（陷阱帧等）
    freeproc(p);
    // 释放进程锁并返回0标识分配失败
    release(&p->lock);
    return 0;
  }

  // 初始化进程的上下文结构，设置进程启动后首次执行的入口
  // 清空上下文内存，避免脏数据影响
  memset(&p->context, 0, sizeof(p->context));
  // 设置返回地址（ra）为forkret函数，该函数执行后会返回到用户态
  p->context.ra = (uint64)forkret;
  // 设置内核栈栈顶（sp）：进程内核栈基地址 + 页面大小（栈向低地址生长）
  p->context.sp = p->kstack + PGSIZE;

  // 为新进程关联传入的命名空间
  p->ns = ns;
  if(ns) {
    // 若命名空间有效，将其引用计数加1（当前进程持有该命名空间的一个引用）
    ns->refcnt++;
  }

  // 返回初始化完成的进程结构体指针（此时仍持有p->lock）
  return p;
}

// free a proc structure and the data hanging from it,
// including user pages.
// p->lock must be held.
static void
freeproc(struct proc *p)
{
  if(p->trapframe)
    kfree((void*)p->trapframe);
  p->trapframe = 0;
  if(p->pagetable)
    proc_freepagetable(p->pagetable, p->sz);
  p->pagetable = 0;
  p->sz = 0;
  p->pid = 0;
  p->ns_pid = 0;
  p->parent = 0;
  p->name[0] = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;
  p->state = UNUSED;
  // 此处p为当前进程的结构体指针（struct proc *p）
// 功能：若进程关联了命名空间，则递减其引用计数，并在引用计数为0时释放命名空间所有关联资源，最后重置进程的命名空间指针
if(p->ns) {
  // 1. 递减命名空间的引用计数：当前进程即将不再使用该命名空间，释放一个引用
  p->ns->refcnt--;

  // 2. 检查引用计数是否为0：若为0，表示没有任何进程再引用该命名空间，需要彻底释放其占用的所有资源
  if(p->ns->refcnt == 0) {
    // 释放PID命名空间的内存（若PID命名空间存在）
    if(p->ns->pid_ns) kfree(p->ns->pid_ns);

    // 释放挂载命名空间的相关资源（若挂载命名空间存在）
    if(p->ns->mnt_ns) {
      // 先释放挂载命名空间的根目录inode：调用iput减少inode引用计数，若无人引用则自动释放inode资源
      if(p->ns->mnt_ns->root) iput(p->ns->mnt_ns->root);
      // 再释放挂载命名空间结构体本身占用的内核内存
      kfree(p->ns->mnt_ns);
    }

    // 最后释放组合式命名空间结构体本身的内核内存
    kfree(p->ns);
  }

  // 3. 重置进程的命名空间指针为0（NULL），避免悬空指针指向已释放的内存
  p->ns = 0;
}
}

// Create a user page table for a given process,
// with no user memory, but with trampoline pages.
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // An empty page table.
  pagetable = uvmcreate();
  if(pagetable == 0)
    return 0;

  // map the trampoline code (for system call return)
  // at the highest user virtual address.
  // only the supervisor uses it, on the way
  // to/from user space, so not PTE_U.
  if(mappages(pagetable, TRAMPOLINE, PGSIZE,
              (uint64)trampoline, PTE_R | PTE_X) < 0){
    uvmfree(pagetable, 0);
    return 0;
  }

  // map the trapframe just below TRAMPOLINE, for trampoline.S.
  if(mappages(pagetable, TRAPFRAME, PGSIZE,
              (uint64)(p->trapframe), PTE_R | PTE_W) < 0){
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

// Free a process's page table, and free the
// physical memory it refers to.
void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmfree(pagetable, sz);
}

// a user program that calls exec("/init")
// od -t xC initcode
uchar initcode[] = {
  0x17, 0x05, 0x00, 0x00, 0x13, 0x05, 0x45, 0x02,
  0x97, 0x05, 0x00, 0x00, 0x93, 0x85, 0x35, 0x02,
  0x93, 0x08, 0x70, 0x00, 0x73, 0x00, 0x00, 0x00,
  0x93, 0x08, 0x20, 0x00, 0x73, 0x00, 0x00, 0x00,
  0xef, 0xf0, 0x9f, 0xff, 0x2f, 0x69, 0x6e, 0x69,
  0x74, 0x00, 0x00, 0x24, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00
};

// Set up first user process.
void
userinit(void)
{
  struct proc *p;

  p = allocproc(global_ns);
  initproc = p;
  
  // allocate one user page and copy init's instructions
  // and data into it.
  uvminit(p->pagetable, initcode, sizeof(initcode));
  p->sz = PGSIZE;

  // prepare for the very first "return" from kernel to user.
  p->trapframe->epc = 0;      // user program counter
  p->trapframe->sp = PGSIZE;  // user stack pointer

  safestrcpy(p->name, "initcode", sizeof(p->name));
  p->cwd = namei("/");
  //设置为全局挂载命名空间的根目录
  if(global_ns && global_ns->mnt_ns) {
    global_ns->mnt_ns->root = idup(p->cwd);
  }
  p->state = RUNNABLE;

  release(&p->lock);
}

// Grow or shrink user memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint sz;
  struct proc *p = myproc();

  sz = p->sz;
  if(n > 0){
    if((sz = uvmalloc(p->pagetable, sz, sz + n)) == 0) {
      return -1;
    }
  } else if(n < 0){
    sz = uvmdealloc(p->pagetable, sz, sz + n);
  }
  p->sz = sz;
  return 0;
}

// Create a new process, copying the parent.
// Sets up child kernel stack to return as if from fork() system call.
int
fork(void)
{
  int i, pid;
  struct proc *np;
  struct proc *p = myproc();

  // Allocate process.
  if((np = allocproc(p->ns)) == 0){
    return -1;
  }

  // Copy user memory from parent to child.
  if(uvmcopy(p->pagetable, np->pagetable, p->sz) < 0){
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->sz = p->sz;

  np->parent = p;

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;

  // increment reference counts on open file descriptors.
  for(i = 0; i < NOFILE; i++)
    if(p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  np->cwd = idup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));

  pid = np->pid;

  np->state = RUNNABLE;

  release(&np->lock);

  return pid;
}

// Pass p's abandoned children to init.
// Caller must hold p->lock.
void
reparent(struct proc *p)
{
  struct proc *pp;

  for(pp = proc; pp < &proc[NPROC]; pp++){
    // this code uses pp->parent without holding pp->lock.
    // acquiring the lock first could cause a deadlock
    // if pp or a child of pp were also in exit()
    // and about to try to lock p.
    if(pp->parent == p){
      // pp->parent can't change between the check and the acquire()
      // because only the parent changes it, and we're the parent.
      acquire(&pp->lock);
      pp->parent = initproc;
      // we should wake up init here, but that would require
      // initproc->lock, which would be a deadlock, since we hold
      // the lock on one of init's children (pp). this is why
      // exit() always wakes init (before acquiring any locks).
      release(&pp->lock);
    }
  }
}

// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait().
void
exit(int status)
{
  struct proc *p = myproc();

  if(p == initproc)
    panic("init exiting");

  // Close all open files.
  for(int fd = 0; fd < NOFILE; fd++){
    if(p->ofile[fd]){
      struct file *f = p->ofile[fd];
      fileclose(f);
      p->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(p->cwd);
  end_op();
  p->cwd = 0;

  // we might re-parent a child to init. we can't be precise about
  // waking up init, since we can't acquire its lock once we've
  // acquired any other proc lock. so wake up init whether that's
  // necessary or not. init may miss this wakeup, but that seems
  // harmless.
  acquire(&initproc->lock);
  wakeup1(initproc);
  release(&initproc->lock);

  // grab a copy of p->parent, to ensure that we unlock the same
  // parent we locked. in case our parent gives us away to init while
  // we're waiting for the parent lock. we may then race with an
  // exiting parent, but the result will be a harmless spurious wakeup
  // to a dead or wrong process; proc structs are never re-allocated
  // as anything else.
  acquire(&p->lock);
  struct proc *original_parent = p->parent;
  release(&p->lock);
  
  // we need the parent's lock in order to wake it up from wait().
  // the parent-then-child rule says we have to lock it first.
  acquire(&original_parent->lock);

  acquire(&p->lock);

  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  wakeup1(original_parent);

  p->xstate = status;
  p->state = ZOMBIE;

  release(&original_parent->lock);

  // Jump into the scheduler, never to return.
  sched();
  panic("zombie exit");
}

// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.
int
wait(uint64 addr)
{
  struct proc *np;
  int havekids, pid;
  struct proc *p = myproc();

  // hold p->lock for the whole time to avoid lost
  // wakeups from a child's exit().
  acquire(&p->lock);

  for(;;){
    // Scan through table looking for exited children.
    havekids = 0;
    for(np = proc; np < &proc[NPROC]; np++){
      // this code uses np->parent without holding np->lock.
      // acquiring the lock first would cause a deadlock,
      // since np might be an ancestor, and we already hold p->lock.
      if(np->parent == p){
        // np->parent can't change between the check and the acquire()
        // because only the parent changes it, and we're the parent.
        acquire(&np->lock);
        havekids = 1;
        if(np->state == ZOMBIE){
          // Found one.
          pid = np->pid;
          if(addr != 0 && copyout(p->pagetable, addr, (char *)&np->xstate,
                                  sizeof(np->xstate)) < 0) {
            release(&np->lock);
            release(&p->lock);
            return -1;
          }
          freeproc(np);
          release(&np->lock);
          release(&p->lock);
          return pid;
        }
        release(&np->lock);
      }
    }

    // No point waiting if we don't have any children.
    if(!havekids || p->killed){
      release(&p->lock);
      return -1;
    }
    
    // Wait for a child to exit.
    sleep(p, &p->lock);  //DOC: wait-sleep
  }
}

// Per-CPU process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run.
//  - swtch to start running that process.
//  - eventually that process transfers control
//    via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();
  
  c->proc = 0;
  for(;;){
    // Avoid deadlock by ensuring that devices can interrupt.
    intr_on();
    
    int nproc = 0;
    // 根据宏定义判断是否启用CFS调度器
#if USE_CFS_SCHEDULER
    // 使用CFS（完全公平调度器）进行进程调度
    // 第一步：更新当前正在运行进程的虚拟运行时间（vruntime）
    // cfs_rq.curr 记录CFS队列中当前正在运行的进程
    if(cfs_rq.curr != NULL) {
      // 更新该进程的vruntime，统计本次实际运行的加权时间
      update_curr(cfs_rq.curr);
      // 运行完毕后，将当前进程置为NULL，释放CFS当前进程标记
      cfs_rq.curr = NULL;
    }
    
    // 第二步：遍历所有进程，将所有就绪态（RUNNABLE）进程加入CFS运行队列
    for(p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock); // 获取进程锁，保护进程状态不被并发修改
      // 统计系统中非空闲（未被UNUSED标记）的进程总数
      if(p->state != UNUSED) {
        nproc++;
      }
      // 若进程处于就绪态，将其加入CFS红黑树就绪队列
      if(p->state == RUNNABLE) {
        // 设置进程的本次执行起始时间，为后续vruntime计算提供基准
        p->start_time = r_time();
        // 将就绪进程入队到CFS运行队列（红黑树）
        cfs_enqueue(p);
      }
      release(&p->lock); // 释放进程锁，完成临界区操作
    }
    
    // 第三步：从CFS运行队列中挑选下一个要运行的进程（vruntime最小的进程）
    p = cfs_pick_next();
    if(p != NULL) { // 若找到就绪进程
      acquire(&p->lock); // 获取进程锁，校验并修改进程状态
      // 二次校验：确保进程仍处于就绪态（防止多核并发修改状态）
      if(p->state == RUNNABLE) {
        // 将该进程从CFS就绪队列中移除（避免被其他CPU重复调度）
        cfs_dequeue(p);
        
        // 切换到选中的进程执行
        p->state = RUNNING; // 将进程状态标记为运行中
        c->proc = p;        // 记录当前CPU上运行的进程
        cfs_rq.curr = p;    // 记录CFS队列当前运行的进程
        // 上下文切换：从调度器上下文切换到目标进程上下文
        swtch(&c->context, &p->context);
        
        // 进程运行完毕（主动让出/时间片耗尽），恢复调度器状态
        c->proc = 0; // 清空当前CPU的运行进程标记
      }
      release(&p->lock); // 释放进程锁
    }
#else
    // 不启用CFS调度器，使用系统默认的遍历轮询调度算法
    for(p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if(p->state != UNUSED) {
        nproc++;
      }
      if(p->state == RUNNABLE) {
        // Switch to chosen process.  It is the process's job
        // to release its lock and then reacquire it
        // before jumping back to us.
        p->state = RUNNING;
        c->proc = p;
        swtch(&c->context, &p->context);

        // Process is done running for now.
        // It should have changed its p->state before coming back.
        c->proc = 0;
      }
      release(&p->lock);
    }
#endif
    if(nproc <= 2) {   // only init and sh exist
      intr_on();
      asm volatile("wfi");
    }
  }
}

// Switch to scheduler.  Must hold only p->lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->noff, but that would
// break in the few places where a lock is held but
// there's no process.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if(!holding(&p->lock))
    panic("sched p->lock");
  if(mycpu()->noff != 1)
    panic("sched locks");
  if(p->state == RUNNING)
    panic("sched running");
  if(intr_get())
    panic("sched interruptible");
#if USE_CFS_SCHEDULER  // 启用CFS调度器
  // 为CFS调度器更新当前进程的虚拟运行时间（vruntime）
  // cfs_rq.curr：记录CFS运行队列中当前正在执行的进程
  // 判定条件：确认当前要处理的进程p，就是CFS队列中标记的当前运行进程
  if(cfs_rq.curr == p) {
    // 调用update_curr函数，更新进程p的虚拟运行时间（核心逻辑：计算本次实际运行时长，转换为加权虚拟时间并累加）
    update_curr(p);
    // 将CFS队列的当前运行进程标记置为NULL
    // 原因：进程p即将放弃CPU（如主动yield、阻塞或退出），不再是当前运行进程，清空标记避免后续错误引用
    cfs_rq.curr = NULL;
  }
#endif
  intena = mycpu()->intena;
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  struct proc *p = myproc();
  acquire(&p->lock);
#if USE_CFS_SCHEDULER  //启用CFS
  // 【CFS调度器专属】进程主动让出CPU前，先更新其虚拟运行时间（vruntime）
  // cfs_rq.curr 用于记录CFS运行队列中当前正在CPU上执行的进程
  // 判定逻辑：确认当前要让出CPU的进程p，就是CFS队列标记的当前运行进程（避免更新无关进程）
  if(cfs_rq.curr == p) {
    // 调用update_curr函数，更新进程p的虚拟运行时间
    // 核心作用：统计进程p本次实际占用CPU的时长，转换为加权虚拟时间并累加至vruntime
    // 保证CFS调度的公平性：让进程的CPU占用时长被准确记录，后续调度时能公平分配资源
    update_curr(p);
    // 将CFS队列的当前运行进程标记置为NULL
    // 原因：进程p即将放弃CPU执行权，不再是当前运行进程，清空标记防止后续错误引用
    cfs_rq.curr = NULL;
  }
#endif
  p->state = RUNNABLE;
  sched();
  release(&p->lock);
}

// A fork child's very first scheduling by scheduler()
// will swtch to forkret.
void
forkret(void)
{
  static int first = 1;

  // Still holding p->lock from scheduler.
  release(&myproc()->lock);

  if (first) {
    // File system initialization must be run in the context of a
    // regular process (e.g., because it calls sleep), and thus cannot
    // be run from main().
    first = 0;
    fsinit(ROOTDEV);
  }

  usertrapret();
}

// Atomically release lock and sleep on chan.
// Reacquires lock when awakened.
void
sleep(void *chan, struct spinlock *lk)
{
  struct proc *p = myproc();
  
  // Must acquire p->lock in order to
  // change p->state and then call sched.
  // Once we hold p->lock, we can be
  // guaranteed that we won't miss any wakeup
  // (wakeup locks p->lock),
  // so it's okay to release lk.
  if(lk != &p->lock){  //DOC: sleeplock0
    acquire(&p->lock);  //DOC: sleeplock1
    release(lk);
  }

  // Go to sleep.
  p->chan = chan;
  p->state = SLEEPING;

  sched();

  // Tidy up.
  p->chan = 0;

  // Reacquire original lock.
  if(lk != &p->lock){
    release(&p->lock);
    acquire(lk);
  }
}

// Wake up all processes sleeping on chan.
// Must be called without any p->lock.
void
wakeup(void *chan)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if(p->state == SLEEPING && p->chan == chan) {
      p->state = RUNNABLE;
    }
    release(&p->lock);
  }
}

// Wake up p if it is sleeping in wait(); used by exit().
// Caller must hold p->lock.
static void
wakeup1(struct proc *p)
{
  if(!holding(&p->lock))
    panic("wakeup1");
  if(p->chan == p && p->state == SLEEPING) {
    p->state = RUNNABLE;
  }
}

// Kill the process with the given pid.
// The victim won't exit until it tries to return
// to user space (see usertrap() in trap.c).
int
kill(int pid)
{
  struct proc *p;

  for(p = proc; p < &proc[NPROC]; p++){
    acquire(&p->lock);
    if(p->pid == pid){
      p->killed = 1;
      if(p->state == SLEEPING){
        // Wake process from sleep().
        p->state = RUNNABLE;
      }
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

// Copy to either a user address, or kernel address,
// depending on usr_dst.
// Returns 0 on success, -1 on error.
int
either_copyout(int user_dst, uint64 dst, void *src, uint64 len)
{
  struct proc *p = myproc();
  if(user_dst){
    return copyout(p->pagetable, dst, src, len);
  } else {
    memmove((char *)dst, src, len);
    return 0;
  }
}

// Copy from either a user address, or kernel address,
// depending on usr_src.
// Returns 0 on success, -1 on error.
int
either_copyin(void *dst, int user_src, uint64 src, uint64 len)
{
  struct proc *p = myproc();
  if(user_src){
    return copyin(p->pagetable, dst, src, len);
  } else {
    memmove(dst, (char*)src, len);
    return 0;
  }
}

// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
void
procdump(void)
{
  static char *states[] = {
  [UNUSED]    "unused",
  [SLEEPING]  "sleep ",
  [RUNNABLE]  "runble",
  [RUNNING]   "run   ",
  [ZOMBIE]    "zombie"
  };
  struct proc *p;
  char *state;

  printf("\n");
  for(p = proc; p < &proc[NPROC]; p++){
    if(p->state == UNUSED)
      continue;
    if(p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
    printf("%d %s %s", p->pid, state, p->name);
    printf("\n");
  }
}
uint64
proc_weight(struct proc *p)
{
  // 限制nice值的下限：强制将低于-20的nice值修正为-20
  // Linux/xv6系统中，nice值的标准范围是 [-20, 19]，-20对应最高优先级，19对应最低优先级
  if(p->nice < -20) p->nice = -20;
  
  // 限制nice值的上限：强制将高于19的nice值修正为19
  // 防止非法nice值导致权重计算异常（如负数权重、权重过大等）
  if(p->nice > 19) p->nice = 19;
  
  // 核心权重计算公式：
  // 1.  基准权重设为1024（与Linux CFS的基准权重保持一致，便于后续扩展）
  // 2.  nice值与权重呈负相关：nice值越小（优先级越高），权重越大；nice值越大（优先级越低），权重越小
  // 3.  每调整1个nice值单位，权重对应增减10，实现优先级到权重的线性映射
  return 1024 - (p->nice * 10);
}
