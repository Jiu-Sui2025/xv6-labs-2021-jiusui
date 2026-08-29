// Buffer cache.

#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "riscv.h"
#include "defs.h"
#include "fs.h"
#include "buf.h"

#define NBUCKET 13

struct {
  // Serialize cache misses / eviction.
  struct spinlock lock;

  struct buf buf[NBUF];

  struct {
    struct spinlock lock;
    struct buf head;
  } bucket[NBUCKET];

} bcache;


static int
bhash(uint blockno)
{
  return blockno % NBUCKET;
}


void
binit(void)
{
  struct buf *b;

  initlock(&bcache.lock, "bcache");

  for(int i = 0; i < NBUCKET; i++){
    initlock(&bcache.bucket[i].lock, "bcache.bucket");

    bcache.bucket[i].head.next = &bcache.bucket[i].head;
    bcache.bucket[i].head.prev = &bcache.bucket[i].head;
  }

  for(int i = 0; i < NBUF; i++){
    b = &bcache.buf[i];

    initsleeplock(&b->lock, "buffer");

    b->refcnt = 0;
    b->valid = 0;

    // Mark as unused.
    b->dev = (uint)-1;
    b->blockno = 0;
    b->timestamp = 0;

    int h = i % NBUCKET;

    b->next = bcache.bucket[h].head.next;
    b->prev = &bcache.bucket[h].head;

    bcache.bucket[h].head.next->prev = b;
    bcache.bucket[h].head.next = b;
  }
}


// Look through buffer cache for block on device dev.
// If not found, allocate a buffer.
// In either case, return locked buffer.
static struct buf*
bget(uint dev, uint blockno)
{
  struct buf *b;
  struct buf *victim;
  int h = bhash(blockno);

  /*
   * Fast path:
   * search target bucket only.
   */
  acquire(&bcache.bucket[h].lock);

  for(b = bcache.bucket[h].head.next;
      b != &bcache.bucket[h].head;
      b = b->next){

    if(b->dev == dev && b->blockno == blockno){
      b->refcnt++;

      release(&bcache.bucket[h].lock);

      acquiresleep(&b->lock);
      return b;
    }
  }

  release(&bcache.bucket[h].lock);


  /*
   * Cache miss.
   * Only one CPU may perform eviction at a time.
   */
  acquire(&bcache.lock);


  /*
   * Re-check after getting eviction lock.
   *
   * Another CPU may have inserted this block while
   * we were waiting for bcache.lock.
   */
  acquire(&bcache.bucket[h].lock);

  for(b = bcache.bucket[h].head.next;
      b != &bcache.bucket[h].head;
      b = b->next){

    if(b->dev == dev && b->blockno == blockno){
      b->refcnt++;

      release(&bcache.bucket[h].lock);
      release(&bcache.lock);

      acquiresleep(&b->lock);
      return b;
    }
  }

  release(&bcache.bucket[h].lock);


  /*
   * Find the least-recently-used free buffer.
   */
  victim = 0;
  uint oldest = (uint)-1;
  int oldbucket = -1;

  for(int i = 0; i < NBUCKET; i++){

    acquire(&bcache.bucket[i].lock);

    for(b = bcache.bucket[i].head.next;
        b != &bcache.bucket[i].head;
        b = b->next){

      if(b->refcnt == 0 && b->timestamp <= oldest){
        oldest = b->timestamp;
        victim = b;
        oldbucket = i;
      }
    }

    release(&bcache.bucket[i].lock);
  }

  if(victim == 0){
    release(&bcache.lock);
    panic("bget: no buffers");
  }


  /*
   * Re-acquire victim's old bucket.
   *
   * Because bcache.lock serializes eviction, no other
   * eviction can move it. A normal cache hit could,
   * however, increase refcnt, so verify again.
   */
  acquire(&bcache.bucket[oldbucket].lock);

  if(victim->refcnt != 0){
    release(&bcache.bucket[oldbucket].lock);
    release(&bcache.lock);

    // State changed while choosing victim.
    // Start lookup again.
    return bget(dev, blockno);
  }

  /*
   * Remove victim from old bucket.
   */
  victim->prev->next = victim->next;
  victim->next->prev = victim->prev;


  if(oldbucket == h){

    victim->dev = dev;
    victim->blockno = blockno;
    victim->valid = 0;
    victim->refcnt = 1;

    victim->next = bcache.bucket[h].head.next;
    victim->prev = &bcache.bucket[h].head;

    bcache.bucket[h].head.next->prev = victim;
    bcache.bucket[h].head.next = victim;

    release(&bcache.bucket[h].lock);
    release(&bcache.lock);

    acquiresleep(&victim->lock);
    return victim;
  }


  release(&bcache.bucket[oldbucket].lock);

  acquire(&bcache.bucket[h].lock);

  /*
   * No second copy can be created here because all cache-miss
   * allocation is serialized by bcache.lock.
   */
  victim->dev = dev;
  victim->blockno = blockno;
  victim->valid = 0;
  victim->refcnt = 1;

  victim->next = bcache.bucket[h].head.next;
  victim->prev = &bcache.bucket[h].head;

  bcache.bucket[h].head.next->prev = victim;
  bcache.bucket[h].head.next = victim;

  release(&bcache.bucket[h].lock);
  release(&bcache.lock);

  acquiresleep(&victim->lock);
  return victim;
}


// Return a locked buf with the contents of the indicated block.
struct buf*
bread(uint dev, uint blockno)
{
  struct buf *b;

  b = bget(dev, blockno);

  if(!b->valid){
    virtio_disk_rw(b, 0);
    b->valid = 1;
  }

  return b;
}


// Write b's contents to disk. Must be locked.
void
bwrite(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("bwrite");

  virtio_disk_rw(b, 1);
}


// Release a locked buffer.
void
brelse(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("brelse");

  releasesleep(&b->lock);

  int h = bhash(b->blockno);

  acquire(&bcache.bucket[h].lock);

  b->refcnt--;

  if(b->refcnt == 0){
    acquire(&tickslock);
    b->timestamp = ticks;
    release(&tickslock);
  }

  release(&bcache.bucket[h].lock);
}


void
bpin(struct buf *b)
{
  int h = bhash(b->blockno);

  acquire(&bcache.bucket[h].lock);

  b->refcnt++;

  release(&bcache.bucket[h].lock);
}


void
bunpin(struct buf *b)
{
  int h = bhash(b->blockno);

  acquire(&bcache.bucket[h].lock);

  b->refcnt--;

  release(&bcache.bucket[h].lock);
}
