#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

#define BUF_SIZE        1024    // 输入缓冲区大小
#define MAX_ARGS        64      // 最大参数数量
#define ARG_END_MARK    0       // 参数数组结束标记
#define MIN_NVAL        1       // -n选项的最小有效值

/**
 * @brief 执行指定命令（fork子进程+exec）
 * @param program 要执行的程序名
 * @param args 命令参数数组（以NULL结尾）
 */
void execute_command(char* program, char** args) {
    if (fork() == 0) {
        exec(program, args);
        fprintf(2, "exec %s failed\n", program);
        exit(1);
    }
}

int main(int argc, char *argv[]) {
    char input_buf[BUF_SIZE];          // 存储标准输入的缓冲区
    char *buf_ptr = input_buf;         // 缓冲区当前写入指针
    char *cmd_args[MAX_ARGS];          // 存储最终要执行的命令参数
    int n_option_enabled = 0;          // 是否启用-n选项标记
    int n_option_value = 0;            // -n选项指定的最大参数数量
    int arg_idx = 0;                   // 命令参数数组索引
    int cmd_base_argc = 0;             // 基础命令（不含xargs输入参数）的参数数量
    int argv_idx = 1;                  // 命令行参数解析索引

    // 仅支持-n [num]选项，格式：xargs [-n max-args] command [args...]
    while (argv_idx < argc && argv[argv_idx][0] == '-') {
        // 处理-n选项（指定每次执行的最大参数数）
        if (argv[argv_idx][1] == 'n' && (argv_idx + 1) < argc) {
            n_option_enabled = 1;
            n_option_value = atoi(argv[argv_idx + 1]);
            
            // 校验-n参数有效性
            if (n_option_value < MIN_NVAL) {
                fprintf(2, "xargs: invalid number for -n (must be > 0)\n");
                exit(1);
            }
            argv_idx += 2;  // 跳过-n和其数值
        } else {
            fprintf(2, "xargs: unknown option: %s\n", argv[argv_idx]);
            fprintf(2, "Usage: xargs [-n max-args] command [args...]\n");
            exit(1);
        }
    }

    // 检查是否指定了要执行的命令
    if (argv_idx >= argc) {
        fprintf(2, "Usage: xargs [-n max-args] command [args...]\n");
        exit(1);
    }

    // 保存基础命令（命令名+原始参数）到cmd_args数组
    cmd_args[arg_idx++] = argv[argv_idx++];  // 命令名
    while (argv_idx < argc) {
        cmd_args[arg_idx++] = argv[argv_idx++];  // 命令的原始参数
    }
    cmd_base_argc = arg_idx;  // 记录基础命令的参数数量

    // 逐字符读取标准输入，直到EOF
    while (read(0, buf_ptr, 1) != 0) {
        // 触发参数处理的条件：
        // 1. 遇到空白分隔符（空格/制表符/换行）
        // 2. 缓冲区即将满（预留1字节给终止符）
        int is_delimiter = (*buf_ptr == ' ' || *buf_ptr == '\t' || *buf_ptr == '\n');
        int is_buf_full = (buf_ptr - input_buf >= BUF_SIZE - 1);
        
        if (is_delimiter || is_buf_full) {
            // 终止当前参数字符串（替换分隔符为\0）
            if (*buf_ptr != '\0') {
                *buf_ptr++ = '\0';
            }

            // 解析缓冲区中的所有有效参数
            char *param_start = input_buf;
            while (param_start < buf_ptr && arg_idx < MAX_ARGS - 1) {  // 预留1位给结束标记
                // 跳过空白字符（连续分隔符处理）
                while (param_start < buf_ptr && 
                       (*param_start == ' ' || *param_start == '\t' || *param_start == '\0')) {
                    param_start++;
                }

                // 找到有效参数，添加到命令参数数组
                if (param_start < buf_ptr) {
                    cmd_args[arg_idx++] = param_start;

                    // 如果启用-n选项且已达到指定参数数，执行命令
                    if (n_option_enabled && (arg_idx - cmd_base_argc) >= n_option_value) {
                        cmd_args[arg_idx] = ARG_END_MARK;  // 参数数组以NULL结尾
                        execute_command(cmd_args[0], cmd_args);
                        arg_idx = cmd_base_argc;  // 重置参数索引，准备下一批参数
                    }

                    // 移动到下一个参数的起始位置
                    while (param_start < buf_ptr && 
                           (*param_start != ' ' && *param_start != '\t' && 
                            *param_start != '\n' && *param_start != '\0')) {
                        param_start++;
                    }
                }
            }

            // 未启用-n时，遇到换行符立即执行命令（默认行为）
            if (!n_option_enabled && *(buf_ptr-1) == '\0' && *(buf_ptr-2) == '\n' && arg_idx > cmd_base_argc) {
                cmd_args[arg_idx] = ARG_END_MARK;
                execute_command(cmd_args[0], cmd_args);
                arg_idx = cmd_base_argc;  // 重置参数索引
            }

            // 重置缓冲区指针，准备读取下一批输入
            buf_ptr = input_buf;
        } else {
            buf_ptr++;  // 非分隔符，继续填充缓冲区
        }
    }

    // 处理EOF前缓冲区中未处理的剩余参数
    if (buf_ptr > input_buf) {
        *buf_ptr = '\0';  // 确保最后一个参数正确终止

        // 解析剩余参数并添加到命令参数数组
        char *param_start = input_buf;
        while (param_start < buf_ptr && arg_idx < MAX_ARGS - 1) {
            // 跳过空白字符
            while (param_start < buf_ptr && 
                   (*param_start == ' ' || *param_start == '\t' || *param_start == '\0')) {
                param_start++;
            }

            // 添加有效参数
            if (param_start < buf_ptr) {
                cmd_args[arg_idx++] = param_start;

                // 移动到下一个参数起始位置
                while (param_start < buf_ptr && 
                       (*param_start != ' ' && *param_start != '\t' && *param_start != '\0')) {
                    param_start++;
                }
            }
        }

        // 执行最后一批参数（如果有额外参数）
        if (arg_idx > cmd_base_argc) {
            cmd_args[arg_idx] = ARG_END_MARK;
            execute_command(cmd_args[0], cmd_args);
        }
    }

    // 循环wait直到所有子进程结束（wait返回-1表示无更多子进程）
    while (wait(0) != -1);

    exit(0);
}