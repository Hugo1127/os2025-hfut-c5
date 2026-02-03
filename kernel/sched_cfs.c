#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include <stddef.h>

// 声明proc_weight函数（该函数在proc.c中实现，用于获取进程的权重）
// 进程权重决定了进程获得CPU时间片的比例，权重越高，获得的CPU资源越多
extern uint64 proc_weight(struct proc *p);

// 全局CFS（完全公平调度器）运行队列
// 用于管理所有处于就绪状态的进程，基于红黑树实现高效调度
struct cfs_rq cfs_rq;

/**
 * @brief container_of宏：通过结构体成员的指针获取整个结构体的指针
 * @param ptr  结构体成员的指针
 * @param type 结构体的类型
 * @param member  该成员在结构体中的名称
 * @return 指向整个结构体的指针
 * 
 * 实现原理：
 * 1. 先定义一个指向该成员的临时指针__mptr，用于类型匹配
 * 2. 计算成员在结构体中的偏移量（offsetof），用成员指针地址减去偏移量，得到结构体起始地址
 * 3. 强制类型转换为目标结构体类型，完成获取
 */
#define container_of(ptr, type, member) ({ \
        const typeof( ((type *)0)->member ) *__mptr = (ptr); \
        (type *)( (char *)__mptr - offsetof(type,member) );})

/**
 * @brief 初始化CFS调度器的运行队列
 * @note 初始化后CFS运行队列为空，无当前运行进程，最小虚拟运行时间为0
 */
void
cfs_init(void)
{
  // 初始化CFS运行队列的自旋锁，用于保护队列的并发访问（防止多CPU核同时操作队列）
  initlock(&cfs_rq.lock, "cfs_rq");
  // 初始化红黑树根节点为NULL，表示初始时无就绪进程
  cfs_rq.tasks_timeline.rb_node = NULL;
  // 初始化当前运行进程为NULL
  cfs_rq.curr = NULL;
  // 初始化队列最小虚拟运行时间为0
  cfs_rq.min_vruntime = 0;
}

/**
 * @brief 更新当前运行进程的虚拟运行时间（vruntime）
 * @param curr  当前正在运行的进程指针（若为NULL则直接返回）
 * 
 * @details 核心逻辑：
 * 1. 计算进程本次实际运行的时间片（delta_exec）
 * 2. 根据进程权重计算加权后的虚拟运行时间增量（delta_vruntime）
 * 3. 更新进程的总虚拟运行时间，并维护CFS队列的最小虚拟运行时间
 * 
 * 虚拟运行时间是CFS调度的核心，用于实现“完全公平”：权重越高的进程，虚拟时间增长越慢，
 * 更容易获得调度机会（体现优先级差异）
 */
void
update_curr(struct proc *curr)
{
  // 若当前进程指针为NULL，直接返回，不执行更新操作
  if(curr == 0) return;
  
  // 获取当前系统时间（用于计算进程实际运行时长）
  uint64 now = r_time();
  // 计算进程本次从开始运行到现在的实际执行时间（时间增量）
  uint64 delta_exec = now - curr->start_time;
  // 获取当前进程的权重（权重由proc_weight函数定义，决定CPU占用比例）
  uint64 weight = proc_weight(curr);
  
  // 避免除零错误：若进程权重为0，强制设置为1（防止后续除法运算异常）
  if(weight == 0) weight = 1;
  
  // 计算加权虚拟运行时间增量
  // 实际实现中Linux CFS使用定点数运算，此处简化为整数运算：
  // 1000为放大系数，减少整数除法的精度丢失
  // 公式含义：实际运行时间 * 基准权重 / 进程权重，权重越高，虚拟时间增量越小
  uint64 delta_vruntime = (delta_exec * 1000) / weight;
  // 将虚拟时间增量累加到进程的总虚拟运行时间中
  curr->vruntime += delta_vruntime;
  
  // 维护CFS队列的最小虚拟运行时间：若当前进程的虚拟时间大于队列最小值，
  // 则更新队列最小值为当前进程的虚拟时间（用于后续调度优化）
  if(curr->vruntime > cfs_rq.min_vruntime)
    cfs_rq.min_vruntime = curr->vruntime;
}

/**
 * @brief 红黑树遍历函数：获取红黑树中最左侧的节点（即虚拟运行时间最小的节点）
 * @param root  红黑树的根节点指针
 * @return 红黑树最左侧的节点指针（若树为空则返回NULL）
 * 
 * @details CFS中红黑树按进程vruntime升序排列，最左侧节点对应vruntime最小的进程，
 * 也是下一个应该被调度的进程，因此该函数是cfs_pick_next的核心依赖
 */
static struct rb_node*
rb_first(struct rb_root *root)
{
  // 从红黑树根节点开始遍历
  struct rb_node *n = root->rb_node;
  // 保存遍历过程中的前一个节点（最终指向最左侧节点）
  struct rb_node *prev = NULL;
  
  // 循环向左遍历：红黑树左子树节点的值小于父节点，直到左子节点为NULL
  while(n) {
    prev = n;
    n = n->left;
  }
  
  // 返回最左侧节点（即vruntime最小的节点）
  return prev;
}

/**
 * @brief 红黑树插入函数：将进程插入到CFS队列的红黑树中
 * @param p  待插入的进程指针
 * 
 * @details 核心步骤：
 * 1. 遍历红黑树，根据进程vruntime找到合适的插入位置（保持红黑树的有序性）
 * 2. 初始化进程对应的红黑树节点（左右孩子、父节点、颜色）
 * 3. 将节点插入到红黑树中（此处为简化实现，未实现红黑树插入后的重平衡逻辑）
 * 
 * 红黑树的有序性：按进程vruntime升序排列，便于快速查找、插入和删除就绪进程
 */
static void
rb_insert(struct proc *p)
{
  // 指向红黑树根节点的二级指针，用于定位插入位置
  struct rb_node **new = &(cfs_rq.tasks_timeline.rb_node);
  // 保存插入节点的父节点
  struct rb_node *parent = NULL;
  
  // 遍历红黑树，寻找插入位置
  while(*new) {
    // 通过offsetof宏，由红黑树节点指针反向获取对应的进程结构体指针
    struct proc *current = (struct proc *)((char *)(*new) - offsetof(struct proc, rb_node));
    // 记录当前遍历到的节点作为待插入节点的父节点
    parent = *new;
    
    // 按vruntime升序排列：若待插入进程vruntime更小，向左子树遍历
    if(p->vruntime < current->vruntime)
      new = &((*new)->left);
    // 否则向右子树遍历
    else
      new = &((*new)->right);
  }
  
  // 初始化待插入进程的红黑树节点
  p->rb_node.left = NULL;    // 左孩子初始化为NULL
  p->rb_node.right = NULL;   // 右孩子初始化为NULL
  p->rb_node.parent = parent;// 设置父节点为之前找到的父节点
  p->rb_node.color = 1;      // 设置节点颜色为红色（红黑树插入默认优先红色节点）
  
  // 将进程的红黑树节点插入到红黑树的指定位置
  *new = &p->rb_node;
  
  // 注：这是简化版实现，完整的红黑树插入需要执行旋转和颜色调整（重平衡），
  // 以保证红黑树的五大性质，此处为适配xv6简化了该逻辑
}

/**
 * @brief 红黑树删除函数：将进程从CFS队列的红黑树中移除
 * @param p  待删除的进程指针
 * 
 * @details 核心步骤（简化版）：
 * 1. 处理根节点的删除场景（分无左孩子、无右孩子、左右孩子都存在三种情况）
 * 2. 对于左右孩子都存在的根节点，找到其中序后继节点替代该节点
 * 3. 调整后继节点和原节点的父子关系，完成删除
 * 
 * @note 这是占位实现，仅处理了根节点的删除场景，未实现非根节点的删除逻辑，
 * 也未实现红黑树删除后的重平衡操作，适用于xv6的简化CFS调度器场景
 */
static void
rb_erase(struct proc *p)
{
  // 获取待删除进程对应的红黑树节点
  struct rb_node *node = &p->rb_node;
  
  // 场景1：待删除节点是红黑树的根节点
  if(node == cfs_rq.tasks_timeline.rb_node) {
    // 子场景1.1：根节点无左孩子，用右孩子替代根节点
    if(node->left == 0) {
      cfs_rq.tasks_timeline.rb_node = node->right;
      // 若右孩子存在，更新其父亲节点为NULL（成为新根）
      if(node->right)
        node->right->parent = 0;
    }
    // 子场景1.2：根节点无右孩子，用左孩子替代根节点
    else if(node->right == 0) {
      cfs_rq.tasks_timeline.rb_node = node->left;
      // 若左孩子存在，更新其父亲节点为NULL（成为新根）
      if(node->left)
        node->left->parent = 0;
    }
    // 子场景1.3：根节点左右孩子都存在，需要找到中序后继节点（右子树最左侧节点）
    else {
      // 找到右子树的最左侧节点（即中序后继节点，替代被删除的根节点）
      struct rb_node *successor = node->right;
      while(successor->left != 0)
        successor = successor->left;
      
      // 调整后继节点的父节点与后继节点的右孩子的关系
      if(successor->parent) {
        if(successor->parent->left == successor)
          successor->parent->left = successor->right;
        else
          successor->parent->right = successor->right;
      }
      
      // 若后继节点有右孩子，更新右孩子的父节点
      if(successor->right)
        successor->right->parent = successor->parent;
      
      // 将后继节点替换为新的根节点，继承原根节点的左右孩子
      successor->left = node->left;
      if(node->left)
        node->left->parent = successor;
      successor->right = node->right;
      if(node->right)
        node->right->parent = successor;
      successor->parent = 0;
      cfs_rq.tasks_timeline.rb_node = successor;
    }
  }
  // 注：非根节点的删除逻辑在此省略，如需完整功能需补充实现
  // 对于xv6的简化CFS实现，根节点删除场景已满足基本需求
}

/**
 * @brief CFS队列入队函数：将就绪进程加入到CFS运行队列的红黑树中
 * @param p  待入队的进程指针
 * 
 * @details 操作流程：
 * 1. 获取CFS队列自旋锁，保证并发安全（防止多核同时修改队列）
 * 2. 调用rb_insert将进程插入红黑树
 * 3. 更新CFS队列的最小虚拟运行时间（若当前进程vruntime更小）
 * 4. 释放自旋锁，完成入队操作
 */
void
cfs_enqueue(struct proc *p)
{
  // 获取CFS运行队列的自旋锁，保护临界区
  acquire(&cfs_rq.lock);
  // 将进程插入红黑树
  rb_insert(p);
  // 若当前进程的虚拟运行时间小于队列最小值，更新队列最小虚拟时间
  if (p->vruntime < cfs_rq.min_vruntime)
    cfs_rq.min_vruntime = p->vruntime;
  // 释放自旋锁
  release(&cfs_rq.lock);
}

/**
 * @brief CFS队列出队函数：将进程从CFS运行队列的红黑树中移除
 * @param p  待出队的进程指针
 * 
 * @details 操作流程：
 * 1. 获取CFS队列自旋锁，保证并发安全
 * 2. 调用rb_erase将进程从红黑树中删除
 * 3. 释放自旋锁，完成出队操作
 */
void
cfs_dequeue(struct proc *p)
{
  // 获取CFS运行队列的自旋锁，保护临界区
  acquire(&cfs_rq.lock);
  // 将进程从红黑树中删除
  rb_erase(p);
  // 释放自旋锁
  release(&cfs_rq.lock);
}

/**
 * @brief CFS调度核心函数：挑选下一个要运行的进程
 * @return  选中的进程指针（若队列为空则返回NULL）
 * 
 * @details 核心逻辑：
 * 1. 获取CFS队列自旋锁，保证并发安全
 * 2. 调用rb_first获取红黑树最左侧节点（vruntime最小的进程，即下一个应调度的进程）
 * 3. 释放自旋锁
 * 4. 通过offsetof宏，由红黑树节点指针反向获取进程结构体指针并返回
 */
struct proc*
cfs_pick_next(void)
{
  // 获取CFS运行队列的自旋锁，保护临界区
  acquire(&cfs_rq.lock);
  // 获取红黑树最左侧节点（vruntime最小的进程节点）
  struct rb_node *node = rb_first(&cfs_rq.tasks_timeline);
  // 释放自旋锁
  release(&cfs_rq.lock);
  
  // 若节点不为NULL，通过offsetof宏反向获取进程指针；否则返回NULL
  return node ? (struct proc *)((char *)node - offsetof(struct proc, rb_node)) : 0;
}