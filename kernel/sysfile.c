//
// File-system system calls.
// Mostly argument checking, since we don't trust
// user code, and calls into file.c and fs.c.
//

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "fcntl.h"

// Fetch the nth word-sized system call argument as a file descriptor
// and return both the descriptor and the corresponding struct file.
static int
argfd(int n, int *pfd, struct file **pf)
{
  int fd;
  struct file *f;

  if(argint(n, &fd) < 0)
    return -1;
  if(fd < 0 || fd >= NOFILE || (f=myproc()->ofile[fd]) == 0)
    return -1;
  if(pfd)
    *pfd = fd;
  if(pf)
    *pf = f;
  return 0;
}

// Allocate a file descriptor for the given file.
// Takes over file reference from caller on success.
static int
fdalloc(struct file *f)
{
  int fd;
  struct proc *p = myproc();

  for(fd = 0; fd < NOFILE; fd++){
    if(p->ofile[fd] == 0){
      p->ofile[fd] = f;
      return fd;
    }
  }
  return -1;
}

uint64
sys_dup(void)
{
  struct file *f;
  int fd;

  if(argfd(0, 0, &f) < 0)
    return -1;
  if((fd=fdalloc(f)) < 0)
    return -1;
  filedup(f);
  return fd;
}

uint64
sys_read(void)
{
  struct file *f;
  int n;
  uint64 p;

  if(argfd(0, 0, &f) < 0 || argint(2, &n) < 0 || argaddr(1, &p) < 0)
    return -1;
  return fileread(f, p, n);
}

uint64
sys_write(void)
{
  struct file *f;
  int n;
  uint64 p;

  if(argfd(0, 0, &f) < 0 || argint(2, &n) < 0 || argaddr(1, &p) < 0)
    return -1;

  return filewrite(f, p, n);
}

uint64
sys_close(void)
{
  int fd;
  struct file *f;

  if(argfd(0, &fd, &f) < 0)
    return -1;
  myproc()->ofile[fd] = 0;
  fileclose(f);
  return 0;
}

uint64
sys_fstat(void)
{
  struct file *f;
  uint64 st; // user pointer to struct stat

  if(argfd(0, 0, &f) < 0 || argaddr(1, &st) < 0)
    return -1;
  return filestat(f, st);
}

// Create the path new as a link to the same inode as old.
uint64
sys_link(void)
{
  char name[DIRSIZ], new[MAXPATH], old[MAXPATH];
  struct inode *dp, *ip;

  if(argstr(0, old, MAXPATH) < 0 || argstr(1, new, MAXPATH) < 0)
    return -1;

  begin_op();
  if((ip = namei(old)) == 0){
    end_op();
    return -1;
  }

  ilock(ip);
  if(ip->type == T_DIR){
    iunlockput(ip);
    end_op();
    return -1;
  }

  ip->nlink++;
  iupdate(ip);
  iunlock(ip);

  if((dp = nameiparent(new, name)) == 0)
    goto bad;
  ilock(dp);
  if(dp->dev != ip->dev || dirlink(dp, name, ip->inum) < 0){
    iunlockput(dp);
    goto bad;
  }
  iunlockput(dp);
  iput(ip);

  end_op();

  return 0;

bad:
  ilock(ip);
  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);
  end_op();
  return -1;
}

// Is the directory dp empty except for "." and ".." ?
static int
isdirempty(struct inode *dp)
{
  int off;
  struct dirent de;

  for(off=2*sizeof(de); off<dp->size; off+=sizeof(de)){
    if(readi(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
      panic("isdirempty: readi");
    if(de.inum != 0)
      return 0;
  }
  return 1;
}

uint64
sys_unlink(void)
{
  struct inode *ip, *dp;
  struct dirent de;
  char name[DIRSIZ], path[MAXPATH];
  uint off;

  if(argstr(0, path, MAXPATH) < 0)
    return -1;

  begin_op();
  if((dp = nameiparent(path, name)) == 0){
    end_op();
    return -1;
  }

  ilock(dp);

  // Cannot unlink "." or "..".
  if(namecmp(name, ".") == 0 || namecmp(name, "..") == 0)
    goto bad;

  if((ip = dirlookup(dp, name, &off)) == 0)
    goto bad;
  ilock(ip);

  if(ip->nlink < 1)
    panic("unlink: nlink < 1");
  if(ip->type == T_DIR && !isdirempty(ip)){
    iunlockput(ip);
    goto bad;
  }

  memset(&de, 0, sizeof(de));
  if(writei(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
    panic("unlink: writei");
  if(ip->type == T_DIR){
    dp->nlink--;
    iupdate(dp);
  }
  iunlockput(dp);

  ip->nlink--;
  iupdate(ip);
  iunlockput(ip);

  end_op();

  return 0;

bad:
  iunlockput(dp);
  end_op();
  return -1;
}

static struct inode*
create(char *path, short type, short major, short minor)
{
  struct inode *ip, *dp;
  char name[DIRSIZ];

  if((dp = nameiparent(path, name)) == 0)
    return 0;

  ilock(dp);

  if((ip = dirlookup(dp, name, 0)) != 0){
    iunlockput(dp);
    ilock(ip);
    if(type == T_FILE && (ip->type == T_FILE || ip->type == T_DEVICE))
      return ip;
    iunlockput(ip);
    return 0;
  }

  if((ip = ialloc(dp->dev, type)) == 0)
    panic("create: ialloc");

  ilock(ip);
  ip->major = major;
  ip->minor = minor;
  ip->nlink = 1;
  iupdate(ip);

  if(type == T_DIR){  // Create . and .. entries.
    dp->nlink++;  // for ".."
    iupdate(dp);
    // No ip->nlink++ for ".": avoid cyclic ref count.
    if(dirlink(ip, ".", ip->inum) < 0 || dirlink(ip, "..", dp->inum) < 0)
      panic("create dots");
  }

  if(dirlink(dp, name, ip->inum) < 0)
    panic("create: dirlink");

  iunlockput(dp);

  return ip;
}

uint64
sys_open(void)
{
  char path[MAXPATH];
  int fd, omode;
  struct file *f;
  struct inode *ip;
  int n;

  if((n = argstr(0, path, MAXPATH)) < 0 || argint(1, &omode) < 0)
    return -1;

  begin_op();

  if(omode & O_CREATE){
    ip = create(path, T_FILE, 0, 0);
    if(ip == 0){
      end_op();
      return -1;
    }
  } else {
    if((ip = namei(path)) == 0){
      end_op();
      return -1;
    }
    ilock(ip);
    if(ip->type == T_DIR && omode != O_RDONLY){
      iunlockput(ip);
      end_op();
      return -1;
    }
  }

  if(ip->type == T_DEVICE && (ip->major < 0 || ip->major >= NDEV)){
    iunlockput(ip);
    end_op();
    return -1;
  }

  if((f = filealloc()) == 0 || (fd = fdalloc(f)) < 0){
    if(f)
      fileclose(f);
    iunlockput(ip);
    end_op();
    return -1;
  }

  if(ip->type == T_DEVICE){
    f->type = FD_DEVICE;
    f->major = ip->major;
  } else {
    f->type = FD_INODE;
    f->off = 0;
  }
  f->ip = ip;
  f->readable = !(omode & O_WRONLY);
  f->writable = (omode & O_WRONLY) || (omode & O_RDWR);

  if((omode & O_TRUNC) && ip->type == T_FILE){
    itrunc(ip);
  }

  iunlock(ip);
  end_op();

  return fd;
}

uint64
sys_mkdir(void)
{
  char path[MAXPATH];
  struct inode *ip;

  begin_op();
  if(argstr(0, path, MAXPATH) < 0 || (ip = create(path, T_DIR, 0, 0)) == 0){
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64
sys_mknod(void)
{
  struct inode *ip;
  char path[MAXPATH];
  int major, minor;

  begin_op();
  if((argstr(0, path, MAXPATH)) < 0 ||
     argint(1, &major) < 0 ||
     argint(2, &minor) < 0 ||
     (ip = create(path, T_DEVICE, major, minor)) == 0){
    end_op();
    return -1;
  }
  iunlockput(ip);
  end_op();
  return 0;
}

uint64
sys_chdir(void)
{
  char path[MAXPATH];
  struct inode *ip;
  struct proc *p = myproc();
  
  begin_op();
  if(argstr(0, path, MAXPATH) < 0 || (ip = namei(path)) == 0){
    end_op();
    return -1;
  }
  ilock(ip);
  if(ip->type != T_DIR){
    iunlockput(ip);
    end_op();
    return -1;
  }
  iunlock(ip);
  iput(p->cwd);
  end_op();
  p->cwd = ip;
  return 0;
}

uint64
sys_exec(void)
{
  char path[MAXPATH], *argv[MAXARG];
  int i;
  uint64 uargv, uarg;

  if(argstr(0, path, MAXPATH) < 0 || argaddr(1, &uargv) < 0){
    return -1;
  }
  memset(argv, 0, sizeof(argv));
  for(i=0;; i++){
    if(i >= NELEM(argv)){
      goto bad;
    }
    if(fetchaddr(uargv+sizeof(uint64)*i, (uint64*)&uarg) < 0){
      goto bad;
    }
    if(uarg == 0){
      argv[i] = 0;
      break;
    }
    argv[i] = kalloc();
    if(argv[i] == 0)
      goto bad;
    if(fetchstr(uarg, argv[i], PGSIZE) < 0)
      goto bad;
  }

  int ret = exec(path, argv);

  for(i = 0; i < NELEM(argv) && argv[i] != 0; i++)
    kfree(argv[i]);

  return ret;

 bad:
  for(i = 0; i < NELEM(argv) && argv[i] != 0; i++)
    kfree(argv[i]);
  return -1;
}

uint64
sys_pipe(void)
{
  uint64 fdarray; // user pointer to array of two integers
  struct file *rf, *wf;
  int fd0, fd1;
  struct proc *p = myproc();

  if(argaddr(0, &fdarray) < 0)
    return -1;
  if(pipealloc(&rf, &wf) < 0)
    return -1;
  fd0 = -1;
  if((fd0 = fdalloc(rf)) < 0 || (fd1 = fdalloc(wf)) < 0){
    if(fd0 >= 0)
      p->ofile[fd0] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  if(copyout(p->pagetable, fdarray, (char*)&fd0, sizeof(fd0)) < 0 ||
     copyout(p->pagetable, fdarray+sizeof(fd0), (char *)&fd1, sizeof(fd1)) < 0){
    p->ofile[fd0] = 0;
    p->ofile[fd1] = 0;
    fileclose(rf);
    fileclose(wf);
    return -1;
  }
  return 0;
}

//add
uint64
sys_mmap(void)
{
  uint64 addr;
  int length;
  int prot;
  int flags;
  int fd;
  int offset;
  struct file *f;
  struct proc *p = myproc();

  if(argaddr(0, &addr) < 0 ||
     argint(1, &length) < 0 ||
     argint(2, &prot) < 0 ||
     argint(3, &flags) < 0 ||
     argfd(4, &fd, &f) < 0 ||
     argint(5, &offset) < 0)
    return -1;

  // 本实验只要求 addr == 0
  if(addr != 0)
    return -1;

  // 本实验只要求 offset == 0
  if(offset != 0)
    return -1;

  if(length <= 0)
    return -1;

  // MAP_SHARED + PROT_WRITE 要求文件本身可写
  if((flags & MAP_SHARED) &&
     (prot & PROT_WRITE) &&
     !f->writable)
    return -1;

  // 找一个空闲 VMA
  struct vma *v = 0;

  for(int i = 0; i < NVMA; i++){
    if(p->vmas[i].used == 0){
      v = &p->vmas[i];
      break;
    }
  }

  if(v == 0)
    return -1;

  /*
   * 选择当前进程地址空间末尾作为 mmap 起点。
   * 这里只保留地址空间，不分配物理页。
   */
  uint64 start = PGROUNDUP(p->sz);
  uint64 maplen = PGROUNDUP((uint64)length);

  // 防止地址溢出或碰到 MAXVA
  if(start + maplen < start ||
     start + maplen >= MAXVA)
    return -1;

  v->addr = start;
  v->length = length;
  v->prot = prot;
  v->flags = flags;
  v->file = filedup(f);
  v->offset = offset;
  v->used = 1;

  /*
   * 扩大逻辑地址空间。
   * 注意：这里没有调用 uvmalloc()，
   * 所以页表里仍然没有实际页面。
   */
  p->sz = start + maplen;

  return start;
}

uint64
sys_munmap(void)
{
  uint64 addr;
  int length;
  struct proc *p = myproc();

  // 读取用户参数
  if(argaddr(0, &addr) < 0 ||
     argint(1, &length) < 0)
    return -1;

  if(length <= 0)
    return -1;

  struct vma *v = 0;

  // 找到 addr 所属的 VMA
  for(int i = 0; i < NVMA; i++){
    if(p->vmas[i].used &&
       addr >= p->vmas[i].addr &&
       addr < p->vmas[i].addr + p->vmas[i].length){
      v = &p->vmas[i];
      break;
    }
  }

  // 没找到对应的 mmap 区域
  if(v == 0)
    return -1;

  uint64 oldaddr = v->addr;
  uint64 oldend = v->addr + v->length;
  uint64 end = addr + length;

  // 防止溢出
  if(end < addr)
    return -1;

  // munmap 不能超出当前 VMA
  if(addr < oldaddr || end > oldend)
    return -1;

  /*
   * 实验保证：
   * munmap 只会删除
   * 1. 整个 VMA
   * 2. VMA 开头
   * 3. VMA 结尾
   *
   * 不会从中间挖洞。
   */
  if(addr != oldaddr && end != oldend)
    return -1;

  /*
   * 逐页取消映射。
   *
   * mmap 是 lazy allocation，
   * 所以某些页面可能从来没有真正映射。
   */
  uint64 start_page = PGROUNDDOWN(addr);
  uint64 end_page = PGROUNDUP(end);

  for(uint64 va = start_page;
      va < end_page;
      va += PGSIZE){

    /*
     * walkaddr()：
     * 如果页面已经实际映射，返回物理地址；
     * 如果从未发生 page fault，则返回 0。
     */
    uint64 pa = walkaddr(p->pagetable, va);

    if(pa == 0)
      continue;

    /*
     * MAP_SHARED 需要把内存内容写回文件。
     *
     * mmaptest 不要求检查 PTE dirty bit，
     * 所以这里直接写回所有已经加载的页面。
     */
    if(v->flags & MAP_SHARED){

      /*
       * 计算这一页对应文件中的偏移量。
       */
      uint64 fileoff =
          v->offset + (va - v->addr);

      /*
       * 默认写一整页。
       */
      uint64 n = PGSIZE;

      /*
       * 如果这是 VMA 最后一页，
       * 并且 VMA 长度不是 PGSIZE 整数倍，
       * 只写回实际有效部分。
       */
      if(va + n > oldend)
        n = oldend - va;

      begin_op();

      ilock(v->file->ip);

      int r = writei(v->file->ip,
                     0,
                     pa,
                     fileoff,
                     n);

      iunlock(v->file->ip);

      end_op();

      if(r != n)
        return -1;
    }

    /*
     * 取消这一页的页表映射，
     * 并释放对应物理内存。
     */
    uvmunmap(p->pagetable, va, 1, 1);
  }

  /*
   * 情况 1：
   * 整个 VMA 被删除。
   */
  if(addr == oldaddr && end == oldend){

    /*
     * mmap() 中调用过 filedup()，
     * 所以整个映射消失时必须 fileclose()。
     */
    fileclose(v->file);

    v->used = 0;
    v->addr = 0;
    v->length = 0;
    v->prot = 0;
    v->flags = 0;
    v->file = 0;
    v->offset = 0;

  /*
   * 情况 2：
   * 删除 VMA 开头的一部分。
   *
   * 原来：
   *
   * [XXXXXXXX]
   *
   * 删除：
   *
   * [----XXXX]
   */
  } else if(addr == oldaddr){

    /*
     * 新的 VMA 从 end 开始。
     */
    v->addr = end;

    /*
     * 剩余长度。
     */
    v->length = oldend - end;

    /*
     * 文件偏移也必须同步向后移动。
     *
     * 比如原来：
     *
     * VA 0x4000 -> file offset 0
     * VA 0x5000 -> file offset 4096
     *
     * 如果删掉第一页，
     * 新 VMA 从 0x5000 开始，
     * 那么 offset 必须变成 4096。
     */
    v->offset += length;

  /*
   * 情况 3：
   * 删除 VMA 末尾的一部分。
   *
   * 原来：
   *
   * [XXXXXXXX]
   *
   * 删除：
   *
   * [XXXX----]
   */
  } else if(end == oldend){

    v->length = addr - oldaddr;
  }

  return 0;
}
