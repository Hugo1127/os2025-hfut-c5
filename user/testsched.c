#include "user.h"  
// 测试配置：创建的进程数量
#define NUM_PROCS 4
// 测试配置：每个进程的CPU密集型工作负载循环次数（数值越大，CPU占用时间越长）
#define WORKLOAD 10000

/**
 * @brief CPU密集型任务函数：执行大量计算操作，占用CPU资源
 * @param proc_num  进程编号（用于打印日志区分不同进程）
 * @details 该函数无IO操作，仅通过循环执行立方计算消耗CPU时间，
 *          用于测试调度器对CPU密集型进程的资源分配公平性
 */
void cpu_intensive_task(int proc_num) {
    uint64 start_time, end_time;  // 记录进程任务的开始时间和结束时间
    int i;                     // 循环计数器
    
    // 获取任务开始时的系统滴答数（uptime返回系统启动后的时钟节拍数）
    start_time = uptime();
    
    // CPU密集型工作负载：通过多层循环和立方运算消耗CPU资源
    // 无IO阻塞，进程会持续占用CPU直到该循环执行完毕
    for (i = 0; i < WORKLOAD; i++) {
        (void)(i * i * i);
    }
    
    // 获取任务结束时的系统滴答数
    end_time = uptime();
    
    // 打印当前进程的运行时间信息，用于后续分析调度器公平性
    printf("Process %d: started at %d, ended at %d, duration %d ticks\n", 
           proc_num, (int)start_time, (int)end_time, (int)(end_time - start_time));
}

/**
 * @brief 程序主函数：创建多个CPU密集型子进程，测试调度器公平性
 * @param argc  命令行参数个数
 * @param argv  命令行参数数组
 * @return int  程序退出状态码
 * @details 核心流程：打印测试信息 → 创建多个子进程执行CPU密集任务 → 父进程等待所有子进程完成 → 打印测试结束信息
 */
int main(int argc, char *argv[]) {
    int i, pid;  // i：循环计数器；pid：fork函数返回的进程ID
    
    // 打印测试初始化信息，告知用户测试配置
    printf("Starting scheduler test with %d processes\n", NUM_PROCS);
    printf("Each process will run a CPU-intensive workload\n");
    printf("==============================================\n");
    
    // 循环创建NUM_PROCS个子进程
    for (i = 0; i < NUM_PROCS; i++) {
        pid = fork();  // 创建子进程：父进程返回子进程PID，子进程返回0，失败返回-1
        if (pid < 0) {
            // fork创建进程失败，打印错误信息并退出程序
            printf("Fork failed\n");
            exit(1);
        } else if (pid == 0) {
            // 子进程分支：执行CPU密集型任务，完成后退出
            cpu_intensive_task(i+1);  // 进程编号从1开始（便于区分）
            exit(0);  // 子进程任务完成，退出
        }
        // 父进程分支：不执行额外操作，继续循环创建下一个子进程
    }
    
    // 父进程分支：等待所有子进程执行完毕，避免父进程提前退出
    for (i = 0; i < NUM_PROCS; i++) {
        wait(0);  // 等待任意一个子进程退出，参数0表示不关心子进程退出状态
    }
    
    // 打印测试结束信息，提示用户分析进程运行时长以评估调度器公平性
    printf("==============================================\n");
    printf("All processes completed\n");
    printf("Compare the durations to evaluate scheduler fairness\n");
    
    exit(0);  // 父进程正常退出
}