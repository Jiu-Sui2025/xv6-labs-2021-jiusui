#include "types.h"
#include "riscv.h"
#include "param.h"
#include "defs.h"
#include "date.h"
#include "memlayout.h"
#include "spinlock.h"
#include "proc.h"

uint64
sys_exit(void)
{
  int n;
  if(argint(0, &n) < 0)
    return -1;
  exit(n);
  return 0;  // not reached
}

uint64
sys_getpid(void)
{
  return myproc()->pid;
}

uint64
sys_fork(void)
{
  return fork();
}

uint64
sys_wait(void)
{
  uint64 p;
  if(argaddr(0, &p) < 0)
    return -1;
  return wait(p);
}

uint64
sys_sbrk(void)
{
  int addr;
  int n;

  if(argint(0, &n) < 0)
    return -1;
  
  addr = myproc()->sz;
  if(growproc(n) < 0)
    return -1;
  return addr;
}

uint64
sys_sleep(void)
{
  int n;
  uint ticks0;


  if(argint(0, &n) < 0)
    return -1;
  acquire(&tickslock);
  ticks0 = ticks;
  while(ticks - ticks0 < n){
    if(myproc()->killed){
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}


#ifdef LAB_PGTBL
uint64
sys_pgaccess(void)
{
  uint64 start;
  int npages;
  uint64 user_mask_addr;

  uint32 mask = 0;

  // 第0个参数：起始虚拟地址
  if(argaddr(0, &start) < 0)
    return -1;

  // 第1个参数：检查多少页
  if(argint(1, &npages) < 0)
    return -1;

  // 第2个参数：用户空间中存结果的位置
  if(argaddr(2, &user_mask_addr) < 0)
    return -1;

  // 位掩码只有32位，所以最多检查32页
  if(npages < 0 || npages > 32)
    return -1;

  struct proc *p = myproc();

  for(int i = 0; i < npages; i++){
    uint64 va = start + (uint64)i * PGSIZE;

    pte_t *pte = walk(p->pagetable, va, 0);

    if(pte == 0)
      return -1;

    if((*pte & PTE_V) == 0)
      return -1;

    // 硬件设置了 Accessed 位
    if(*pte & PTE_A){
      mask |= (1U << i);

      // 检查完必须清掉
      *pte &= ~PTE_A;
    }
  }

  if(copyout(p->pagetable,
             user_mask_addr,
             (char *)&mask,
             sizeof(mask)) < 0)
    return -1;

  return 0;
}
#endif

uint64
sys_kill(void)
{
  int pid;

  if(argint(0, &pid) < 0)
    return -1;
  return kill(pid);
}

// return how many clock tick interrupts have occurred
// since start.
uint64
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}

