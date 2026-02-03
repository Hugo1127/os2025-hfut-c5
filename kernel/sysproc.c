#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "date.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "proc.h"

uint64
sys_exit(void)
{
  int n;
  if(argint(0, &n) < 0)
    return -1;
  exit(n);
  return 0;  // not reached
}

uint64
sys_getpid(void)
{
  struct proc *p = myproc();
  // 函数返回值：
  // 1. 若进程已关联命名空间（ns_pid 有效），则返回命名空间内的本地PID（隔离性PID，仅在对应命名空间内唯一）
  // 2. 若 ns_pid 未初始化（无命名空间关联），则默认返回全局PID（系统级唯一标识）
  // 该逻辑实现了命名空间PID与传统全局PID的兼容
  return p->ns_pid;
}

uint64
sys_fork(void)
{
  return fork();
}

uint64
sys_wait(void)
{
  uint64 p;
  if(argaddr(0, &p) < 0)
    return -1;
  return wait(p);
}

uint64
sys_sbrk(void)
{
  int addr;
  int n;

  if(argint(0, &n) < 0)
    return -1;
  addr = myproc()->sz;
  if(growproc(n) < 0)
    return -1;
  return addr;
}

uint64
sys_sleep(void)
{
  int n;
  uint ticks0;

  if(argint(0, &n) < 0)
    return -1;
  acquire(&tickslock);
  ticks0 = ticks;
  while(ticks - ticks0 < n){
    if(myproc()->killed){
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}

uint64
sys_kill(void)
{
  int pid;

  if(argint(0, &pid) < 0)
    return -1;
  return kill(pid);
}

// return how many clock tick interrupts have occurred
// since start.
uint64
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}

// 功能：从父进程的命名空间中分离，创建并使用独立的新命名空间
// 对应系统调用：unshare，用于打破当前进程与父进程的命名空间共享关系
uint64
sys_unshare(void)
{
  int flags;                  // 命名空间分离标志位（控制要分离的命名空间类型，如PID、挂载等）
  struct proc *p = myproc();  // 获取当前运行的进程结构体指针
  struct namespace *new_ns;   // 指向新创建的命名空间的指针
  struct namespace *old_ns;   // 指向进程原来的旧命名空间的指针
  
  // 从系统调用参数中获取flags标志位，获取失败返回-1（错误码）
  if(argint(0, &flags) < 0)
    return -1;
  
  // 根据当前进程的旧命名空间，创建一个新的命名空间（复制旧命名空间的相关属性）
  // 若创建失败（内存不足等），返回-1
  new_ns = create_namespace(p->ns);
  if(!new_ns)
    return -1;
  
  // 保存旧命名空间的指针，用于后续引用计数更新和资源释放
  old_ns = p->ns;
  
  // 加锁保护进程结构体，避免并发情况下命名空间被非法修改
  acquire(&p->lock);
  // 将当前进程的命名空间切换为新创建的命名空间
  p->ns = new_ns;
  // 新命名空间的引用计数加1（当前进程持有该命名空间的引用）
  new_ns->refcnt++;
  // 释放进程锁，完成命名空间的切换操作
  release(&p->lock);
  
  // 处理旧命名空间：更新引用计数并在无引用时释放资源
  if(old_ns) {
    // 旧命名空间的引用计数减1（当前进程不再持有该命名空间的引用）
    old_ns->refcnt--;
    // 若引用计数为0，说明没有任何进程再使用该命名空间，需要释放其占用的所有资源
    if(old_ns->refcnt == 0) {
      // 释放PID命名空间的内存（若存在）
      if(old_ns->pid_ns) kfree(old_ns->pid_ns);
      // 释放挂载命名空间的相关资源（若存在）
      if(old_ns->mnt_ns) {
        // 释放挂载命名空间的根inode（减少inode引用计数，若无人引用则释放inode资源）
        if(old_ns->mnt_ns->root) iput(old_ns->mnt_ns->root);
        // 释放挂载命名空间本身的内存
        kfree(old_ns->mnt_ns);
      }
      // 释放命名空间结构体本身的内存
      kfree(old_ns);
    }
  }
  
  // 系统调用执行成功，返回0
  return 0;
}

// 功能：让当前进程加入一个已存在的命名空间（注：当前为简化版实现）
// 对应系统调用：setns，用于进程切换到指定的已有命名空间
uint64
sys_setns(void)
{
  int fd;             // 命名空间对应的文件描述符（用于关联到已存在的命名空间）
  int nstype;         // 要加入的命名空间类型（如CLONE_NEWPID、CLONE_NEWNS等）
  struct proc *p = myproc();  // 获取当前运行的进程结构体指针
  
  // 注释：当前为简化版实现，仅支持基础的命名空间切换功能
  // 真实实现中，需要验证fd的有效性（是否指向合法的命名空间文件）
  // 以及验证nstype是否与fd对应的命名空间类型匹配
  
  // 从系统调用参数中获取文件描述符fd和命名空间类型nstype
  // 若任一参数获取失败，返回-1（错误码）
  if(argint(0, &fd) < 0 || argint(1, &nstype) < 0)
    return -1;
  
  // 注释：简化版实现说明
  // 真实场景中：应通过fd找到对应的文件对象，再从文件对象中提取已存在的命名空间
  // 本简化实现中：直接基于当前进程的旧命名空间创建新命名空间，模拟命名空间切换
  struct namespace *new_ns = create_namespace(p->ns);
  // 若新命名空间创建失败，返回-1
  if(!new_ns)
    return -1;
  
  // 保存旧命名空间的指针，用于后续引用计数更新和资源释放
  struct namespace *old_ns = p->ns;
  
  // 加锁保护进程结构体，防止并发修改命名空间
  acquire(&p->lock);
  // 将当前进程的命名空间切换为新创建的命名空间
  p->ns = new_ns;
  // 新命名空间的引用计数加1（当前进程持有该引用）
  new_ns->refcnt++;
  // 释放进程锁，完成命名空间切换
  release(&p->lock);
  
  // 处理旧命名空间：更新引用计数并在无引用时释放资源（与sys_unshare逻辑一致）
  if(old_ns) {
    // 旧命名空间引用计数减1（当前进程不再引用）
    old_ns->refcnt--;
    // 引用计数为0时，释放所有关联资源
    if(old_ns->refcnt == 0) {
      // 释放PID命名空间内存
      if(old_ns->pid_ns) kfree(old_ns->pid_ns);
      // 释放挂载命名空间及关联的根inode
      if(old_ns->mnt_ns) {
        if(old_ns->mnt_ns->root) iput(old_ns->mnt_ns->root);
        kfree(old_ns->mnt_ns);
      }
      // 释放命名空间结构体内存
      kfree(old_ns);
    }
  }
  
  // 系统调用执行成功，返回0
  return 0;
}
