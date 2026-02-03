#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
// 程序主函数：用户态测试程序，验证xv6的命名空间隔离功能（重点测试PID命名空间隔离）
int main(void)
{
  // 打印测试程序启动提示，标识测试开始
  printf("Test namespace isolation\n");
  
  // 第一部分：测试PID命名空间隔离功能
  printf("\n1. Testing PID namespace isolation:\n");
  // 获取并打印当前进程在原始命名空间中的PID（全局/父命名空间PID）
  // 用于和后续新命名空间中的PID进行对比，验证隔离效果
  printf("   Current PID: %d\n", getpid());
  
  // 调用unshare系统调用，创建一个独立的新命名空间（参数0为简化传参，实际可指定隔离类型）
  // 该调用会打破当前进程与父进程的命名空间共享关系，创建并切换到新命名空间
  if(unshare(0) < 0) {
    // 若unshare调用返回-1，说明新命名空间创建失败，打印错误信息并退出程序
    printf("   Failed to create new namespace\n");
    exit(1);
  }
  
  // 新命名空间创建成功，打印提示信息
  printf("   Created new namespace\n");
  // 获取并打印当前进程在新命名空间中的本地PID（ns_pid）
  // 验证进程在新命名空间中拥有独立的PID标识
  printf("   New PID: %d\n", getpid());
  
  // 在新命名空间中创建子进程，进一步验证新命名空间内的PID分配规则
  int pid = fork();
  if(pid == 0) {
    // 子进程分支：fork返回0表示当前是子进程
    // 打印子进程在新命名空间中的本地PID，验证子进程在新命名空间内的PID从1（或连续序号）分配
    printf("   Child PID (in new namespace): %d\n", getpid());
    // 子进程执行完毕，正常退出
    exit(0);
  } else if(pid < 0) {
    // 错误分支：fork返回-1表示子进程创建失败，打印错误信息并退出程序
    printf("   Failed to fork child\n");
    exit(1);
  } else {
    // 父进程分支：fork返回大于0的值（子进程的PID）
    // 调用wait系统调用，阻塞等待子进程执行完毕并回收其资源，避免产生僵尸进程
    wait(0);
  }
  
  // 所有测试步骤执行完成，打印成功提示
  printf("\nTest completed successfully\n");
  // 主程序正常退出
  exit(0);
}