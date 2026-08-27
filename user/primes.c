#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

void
sieve(int left_fd)
{
  int prime;
  int num;

  // 从左边管道读取第一个数
  // 如果读不到，说明管道已经结束
  if(read(left_fd, &prime, sizeof(int)) == 0){
    close(left_fd);
    exit(0);
  }

  // 第一个数字一定是质数
  printf("prime %d\n", prime);

  int p[2];

  if(pipe(p) < 0){
    fprintf(2, "pipe failed\n");
    close(left_fd);
    exit(1);
  }

  int pid = fork();

  if(pid < 0){
    fprintf(2, "fork failed\n");
    close(left_fd);
    close(p[0]);
    close(p[1]);
    exit(1);
  }

  if(pid == 0){
    // 子进程只负责读新管道
    close(p[1]);
    close(left_fd);

    sieve(p[0]);

    exit(0);
  } else {
    // 当前进程负责从旧管道读取并过滤
    close(p[0]);

    while(read(left_fd, &num, sizeof(int)) > 0){
      if(num % prime != 0){
        write(p[1], &num, sizeof(int));
      }
    }

    close(left_fd);
    close(p[1]);

    wait(0);

    exit(0);
  }
}

int
main(int argc, char *argv[])
{
  int p[2];

  if(pipe(p) < 0){
    fprintf(2, "pipe failed\n");
    exit(1);
  }

  int pid = fork();

  if(pid < 0){
    fprintf(2, "fork failed\n");
    exit(1);
  }

  if(pid == 0){
    // 第一个筛选进程
    close(p[1]);

    sieve(p[0]);

    exit(0);
  } else {
    // 主进程只负责产生 2~35
    close(p[0]);

    for(int i = 2; i <= 35; i++){
      write(p[1], &i, sizeof(int));
    }

    close(p[1]);

    wait(0);

    exit(0);
  }
}
