#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/param.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{
  char buf[512];
  char *args[MAXARG];
  int n;
  int i;
  int argn;

  // xargs 后面至少应该有一个命令
  if(argc < 2){
    fprintf(2, "usage: xargs command [args ...]\n");
    exit(1);
  }

  // 保存 xargs 后面原本的命令及参数
  for(i = 1; i < argc; i++){
    args[i - 1] = argv[i];
  }

  argn = argc - 1;
  n = 0;

  // 每次从标准输入读取一个字符
  char c;

  while(read(0, &c, 1) == 1){

    if(c == '\n'){
      // 一行结束
      buf[n] = 0;

      int current_arg = argn;

      // 把这一行按空格拆成参数
      char *p = buf;

      while(*p != 0){
        // 跳过空格
        while(*p == ' ' && *p != 0)
          p++;

        if(*p == 0)
          break;

        if(current_arg >= MAXARG - 1){
          fprintf(2, "xargs: too many arguments\n");
          exit(1);
        }

        args[current_arg++] = p;

        // 找到这个参数末尾
        while(*p != ' ' && *p != 0)
          p++;

        if(*p != 0){
          *p = 0;
          p++;
        }
      }

      // exec 的 argv 最后一项必须是 0
      args[current_arg] = 0;

      if(fork() == 0){
        exec(args[0], args);

        // exec 如果成功，这里根本不会执行
        fprintf(2, "xargs: exec failed\n");
        exit(1);
      }

      wait(0);

      // 准备读取下一行
      n = 0;
    } else {
      if(n < sizeof(buf) - 1){
        buf[n++] = c;
      }
    }
  }

  // 处理最后一行没有 \n 的情况
  if(n > 0){
    buf[n] = 0;

    int current_arg = argn;
    char *p = buf;

    while(*p != 0){
      while(*p == ' ' && *p != 0)
        p++;

      if(*p == 0)
        break;

      if(current_arg >= MAXARG - 1){
        fprintf(2, "xargs: too many arguments\n");
        exit(1);
      }

      args[current_arg++] = p;

      while(*p != ' ' && *p != 0)
        p++;

      if(*p != 0){
        *p = 0;
        p++;
      }
    }

    args[current_arg] = 0;

    if(fork() == 0){
      exec(args[0], args);
      fprintf(2, "xargs: exec failed\n");
      exit(1);
    }

    wait(0);
  }

  exit(0);
}
