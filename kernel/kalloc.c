// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "riscv.h"
#include "defs.h"

void freerange(void *pa_start, void *pa_end);

extern char end[]; // first address after kernel.
                   // defined by kernel.ld.

struct run {
  struct run *next;
};

// Each CPU has its own free list and its own lock.
struct {
  struct spinlock lock;
  struct run *freelist;
} kmem[NCPU];

void
kinit()
{
  // Initialize one allocator lock for every CPU.
  // All lock names must begin with "kmem".
  for(int i = 0; i < NCPU; i++){
    initlock(&kmem[i].lock, "kmem");
    kmem[i].freelist = 0;
  }

  freerange(end, (void*)PHYSTOP);
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;

  p = (char*)PGROUNDUP((uint64)pa_start);

  for(; p + PGSIZE <= (char*)pa_end; p += PGSIZE)
    kfree(p);
}

// Free the page of physical memory pointed at by pa.
void
kfree(void *pa)
{
  struct run *r;
  int id;

  if(((uint64)pa % PGSIZE) != 0 ||
     (char*)pa < end ||
     (uint64)pa >= PHYSTOP)
    panic("kfree");

  // Fill with junk to catch dangling references.
  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  /*
   * cpuid() is only safe while interrupts are disabled.
   *
   * Keep interrupts disabled until we finish accessing
   * this CPU's freelist, so the process cannot migrate
   * to another CPU in the middle.
   */
  push_off();

  id = cpuid();

  acquire(&kmem[id].lock);

  r->next = kmem[id].freelist;
  kmem[id].freelist = r;

  release(&kmem[id].lock);

  pop_off();
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if memory cannot be allocated.
void *
kalloc(void)
{
  struct run *r = 0;
  int id;

  push_off();

  id = cpuid();

  /*
   * First try the current CPU's own free list.
   */
  acquire(&kmem[id].lock);

  r = kmem[id].freelist;

  if(r)
    kmem[id].freelist = r->next;

  release(&kmem[id].lock);

  /*
   * If this CPU has no free memory, steal a small batch
   * from another CPU.
   */
  if(r == 0){
    for(int i = 0; i < NCPU; i++){

      if(i == id)
        continue;

      acquire(&kmem[i].lock);

      if(kmem[i].freelist != 0){

        /*
         * Steal up to 64 pages.
         *
         * The first page is returned by this kalloc().
         * The remaining stolen pages are placed onto
         * this CPU's local freelist.
         */
        struct run *head = kmem[i].freelist;
        struct run *cur = head;
        struct run *prev = 0;

        int count = 0;

        while(cur != 0 && count < 64){
          prev = cur;
          cur = cur->next;
          count++;
        }

        /*
         * Detach the batch from the donor CPU.
         */
        kmem[i].freelist = cur;

        if(prev)
          prev->next = 0;

        release(&kmem[i].lock);

        /*
         * Use the first page immediately.
         */
        r = head;

        struct run *rest = r->next;
        r->next = 0;

        /*
         * Put the rest of the stolen pages into
         * our own CPU's free list.
         */
        if(rest){
          struct run *tail = rest;

          while(tail->next)
            tail = tail->next;

          acquire(&kmem[id].lock);

          tail->next = kmem[id].freelist;
          kmem[id].freelist = rest;

          release(&kmem[id].lock);
        }

        break;
      }

      release(&kmem[i].lock);
    }
  }

  pop_off();

  if(r)
    memset((char*)r, 5, PGSIZE); // fill with junk

  return (void*)r;
}
