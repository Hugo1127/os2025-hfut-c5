#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
//简单的用户程序，主要是用来测试是否添加成功
int main(int argc, char **argv) {
	if(argc < 2) {
		printf("usage: sleep <times>\n");
	}
	sleep(atoi(argv[1]));
    printf("sleep!\n");
	exit(0);
}