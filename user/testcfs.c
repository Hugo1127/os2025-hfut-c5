#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
// 测试进程：循环计数并定期报告进度，模拟CPU密集型任务
void count(int pid, int duration) {
  int cnt = 0;
  int last_report = 0;
  int start = uptime();
  
  // 运行指定的时间（秒）
  while (uptime() - start < duration) {
    cnt++;
    
    // 每秒报告一次进度
    if (uptime() - last_report >= 1) {
      printf("Process %d: %d iterations\n", pid, cnt);
      last_report = uptime();
    }
  }
  
  printf("Process %d: completed with %d iterations\n", pid, cnt);
}

int main(void) {
  // 创建3个相同优先级的进程
  for (int i = 0; i < 3; i++) {
    int pid = fork();
    if (pid == 0) {
      count(getpid(), 10);
      exit(0);
    } else if (pid < 0) {
      printf("fork error\n");
      exit(1);
    }
    // 删除pids[i] = pid; 赋值操作
  }
  
  // 等待所有子进程完成
  for (int i = 0; i < 3; i++) {
    wait(0);
  }
  
  printf("All processes completed\n");
  exit(0);
}