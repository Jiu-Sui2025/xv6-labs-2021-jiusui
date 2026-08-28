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

extern char end[];

struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  struct run *freelist;
} kmem;

// COW physical page reference counts.
struct {
  struct spinlock lock;
  int refcnt[PHYSTOP / PGSIZE];
} ref;

void
kinit()
{
  initlock(&kmem.lock, "kmem");
  initlock(&ref.lock, "ref");
  freerange(end, (void*)PHYSTOP);
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;

  p = (char*)PGROUNDUP((uint64)pa_start);

  for(; p + PGSIZE <= (char*)pa_end; p += PGSIZE){
    // kfree() decreases the reference count.
    // Give the page one temporary reference first.
    ksetref((uint64)p, 1);
    kfree(p);
  }
}

void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 ||
     (char*)pa < end ||
     (uint64)pa >= PHYSTOP)
    panic("kfree");

  acquire(&ref.lock);

  ref.refcnt[(uint64)pa / PGSIZE]--;

  // Other page tables still reference this page.
  if(ref.refcnt[(uint64)pa / PGSIZE] > 0){
    release(&ref.lock);
    return;
  }

  if(ref.refcnt[(uint64)pa / PGSIZE] < 0)
    panic("kfree ref");

  release(&ref.lock);

  // No references remain, so really free the page.
  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  acquire(&kmem.lock);
  r->next = kmem.freelist;
  kmem.freelist = r;
  release(&kmem.lock);
}

void *
kalloc(void)
{
  struct run *r;

  acquire(&kmem.lock);
  r = kmem.freelist;

  if(r)
    kmem.freelist = r->next;

  release(&kmem.lock);

  if(r){
    memset((char*)r, 5, PGSIZE);

    acquire(&ref.lock);
    ref.refcnt[(uint64)r / PGSIZE] = 1;
    release(&ref.lock);
  }

  return (void*)r;
}

// Increase reference count when another page table
// starts sharing this physical page.
void
kaddref(uint64 pa)
{
  acquire(&ref.lock);
  ref.refcnt[pa / PGSIZE]++;
  release(&ref.lock);
}

// Return the current reference count.
int
kgetref(uint64 pa)
{
  int n;

  acquire(&ref.lock);
  n = ref.refcnt[pa / PGSIZE];
  release(&ref.lock);

  return n;
}

// Used during allocator initialization.
void
ksetref(uint64 pa, int n)
{
  acquire(&ref.lock);
  ref.refcnt[pa / PGSIZE] = n;
  release(&ref.lock);
}
