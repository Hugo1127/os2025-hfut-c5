#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "kernel/fs.h"

// 用户程序：测试fsinfo系统调用，展示datastart字段的作用
int main(int argc, char *argv[])
{
    struct superblock sb;
    
    // 调用fsinfo系统调用获取文件系统信息
    if(fsinfo(&sb) < 0){
        fprintf(2, "fsinfo: failed\n");
        exit(1);
    }
    
    // 打印文件系统基本信息
    printf("File System Information:\n");
    printf("  Magic number: 0x%x\n", sb.magic);
    printf("  Total blocks: %d\n", sb.size);
    printf("  Data blocks: %d\n", sb.nblocks);
    printf("  Inodes: %d\n", sb.ninodes);
    printf("  Log blocks: %d\n", sb.nlog);
    
    // 打印各区域起始位置
    printf("\nFile System Layout:\n");
    printf("  Boot blocks: 0\n");
    printf("  Super block: 1\n");
    printf("  Log start: %d\n", sb.logstart);
    printf("  Inode blocks start: %d\n", sb.inodestart);
    printf("  Bitmap blocks start: %d\n", sb.bmapstart);
    printf("  Data blocks start (datastart): %d\n", sb.datastart);
    
    // 计算并打印元信息区大小
    printf("\nResource Separation:\n");
    printf("  Metadata area size: %d blocks (0 to %d)\n", 
           sb.datastart, sb.datastart - 1);
    printf("  Data area size: %d blocks (%d to %d)\n", 
           sb.size - sb.datastart, sb.datastart, sb.size - 1);
    
    // 展示datastart的作用
    printf("\ndatastart Field Usage:\n");
    printf("  - Marks the boundary between metadata and data areas\n");
    printf("  - Data blocks are allocated starting from block %d\n", sb.datastart);
    printf("  - ls command only accesses metadata area (0 to %d)\n", sb.datastart - 1);
    printf("  - File content is stored exclusively in data area (%d to %d)\n", 
           sb.datastart, sb.size - 1);
    
    exit(0);
}