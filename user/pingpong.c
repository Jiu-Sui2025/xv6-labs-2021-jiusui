#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int
main(int argc, char *argv[])
{
  int p2c[2];
  int c2p[2];
  char buf;

  if(pipe(p2c) < 0 || pipe(c2p) < 0){
    fprintf(2, "pipe failed\n");
    exit(1);
  }

  int pid = fork();

  if(pid < 0){
    fprintf(2, "fork failed\n");
    exit(1);
  }

  if(pid == 0){
    // Child: parent -> child
    close(p2c[1]);

    // Child: child -> parent
    close(c2p[0]);

    read(p2c[0], &buf, 1);
    printf("%d: received ping\n", getpid());

    write(c2p[1], &buf, 1);

    close(p2c[0]);
    close(c2p[1]);

    exit(0);
  } else {
    // Parent: parent -> child
    close(p2c[0]);

    // Parent: child -> parent
    close(c2p[1]);

    write(p2c[1], "x", 1);

    read(c2p[0], &buf, 1);
    printf("%d: received pong\n", getpid());

    close(p2c[1]);
    close(c2p[0]);

    exit(0);
  }
}
