#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "e1000_dev.h"
#include "net.h"

#define TX_RING_SIZE 16
static struct tx_desc tx_ring[TX_RING_SIZE] __attribute__((aligned(16)));
static struct mbuf *tx_mbufs[TX_RING_SIZE];

#define RX_RING_SIZE 16
static struct rx_desc rx_ring[RX_RING_SIZE] __attribute__((aligned(16)));
static struct mbuf *rx_mbufs[RX_RING_SIZE];

// remember where the e1000's registers live.
static volatile uint32 *regs;

struct spinlock e1000_lock;

// called by pci_init().
// xregs is the memory address at which the
// e1000's registers are mapped.
void
e1000_init(uint32 *xregs)
{
  int i;

  initlock(&e1000_lock, "e1000");

  regs = xregs;

  // Reset the device
  regs[E1000_IMS] = 0; // disable interrupts
  regs[E1000_CTL] |= E1000_CTL_RST;
  regs[E1000_IMS] = 0; // redisable interrupts
  __sync_synchronize();

  // [E1000 14.5] Transmit initialization
  memset(tx_ring, 0, sizeof(tx_ring));
  for (i = 0; i < TX_RING_SIZE; i++) {
    tx_ring[i].status = E1000_TXD_STAT_DD;
    tx_mbufs[i] = 0;
  }
  regs[E1000_TDBAL] = (uint64) tx_ring;
  if(sizeof(tx_ring) % 128 != 0)
    panic("e1000");
  regs[E1000_TDLEN] = sizeof(tx_ring);
  regs[E1000_TDH] = regs[E1000_TDT] = 0;
  
  // [E1000 14.4] Receive initialization
  memset(rx_ring, 0, sizeof(rx_ring));
  for (i = 0; i < RX_RING_SIZE; i++) {
    rx_mbufs[i] = mbufalloc(0);
    if (!rx_mbufs[i])
      panic("e1000");
    rx_ring[i].addr = (uint64) rx_mbufs[i]->head;
  }
  regs[E1000_RDBAL] = (uint64) rx_ring;
  if(sizeof(rx_ring) % 128 != 0)
    panic("e1000");
  regs[E1000_RDH] = 0;
  regs[E1000_RDT] = RX_RING_SIZE - 1;
  regs[E1000_RDLEN] = sizeof(rx_ring);

  // filter by qemu's MAC address, 52:54:00:12:34:56
  regs[E1000_RA] = 0x12005452;
  regs[E1000_RA+1] = 0x5634 | (1<<31);
  // multicast table
  for (int i = 0; i < 4096/32; i++)
    regs[E1000_MTA + i] = 0;

  // transmitter control bits.
  regs[E1000_TCTL] = E1000_TCTL_EN |  // enable
    E1000_TCTL_PSP |                  // pad short packets
    (0x10 << E1000_TCTL_CT_SHIFT) |   // collision stuff
    (0x40 << E1000_TCTL_COLD_SHIFT);
  regs[E1000_TIPG] = 10 | (8<<10) | (6<<20); // inter-pkt gap

  // receiver control bits.
  regs[E1000_RCTL] = E1000_RCTL_EN | // enable receiver
    E1000_RCTL_BAM |                 // enable broadcast
    E1000_RCTL_SZ_2048 |             // 2048-byte rx buffers
    E1000_RCTL_SECRC;                // strip CRC
  
  // ask e1000 for receive interrupts.
  regs[E1000_RDTR] = 0; // interrupt after every received packet (no timer)
  regs[E1000_RADV] = 0; // interrupt after every packet (no timer)
  regs[E1000_IMS] = (1 << 7); // RXDW -- Receiver Descriptor Write Back
}

int
e1000_transmit(struct mbuf *m)
{
  //
  // Your code here.
  //
  // the mbuf contains an ethernet frame; program it into
  // the TX descriptor ring so that the e1000 sends it. Stash
  // a pointer so that it can be freed after sending.
  //
  acquire(&e1000_lock);

  // TDT 指向驱动下一次应该填写的 TX descriptor。
  uint32 idx = regs[E1000_TDT];
  struct tx_desc *desc = &tx_ring[idx];

  // 如果 DD 没置位，说明这个 descriptor 上一次的包
  // E1000 还没有发送完成，当前没有空闲位置。
  if((desc->status & E1000_TXD_STAT_DD) == 0){
    release(&e1000_lock);
    return -1;
  }

  // 上一次使用这个 descriptor 的 mbuf 已经发送完成，
  // 现在可以安全释放。
  if(tx_mbufs[idx] != 0){
    mbuffree(tx_mbufs[idx]);
    tx_mbufs[idx] = 0;
  }

  // 填写新的发送 descriptor。
  desc->addr = (uint64)m->head;
  desc->length = m->len;

  // EOP: 当前 descriptor 是一个完整 packet 的结尾
  // RS : 请求 E1000 在发送完成后写回 DD 状态
  desc->cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS;

  // 重新交给硬件，因此先清掉完成状态。
  desc->status = 0;

  // 保存 mbuf，等 E1000 真正发送完成以后再释放。
  tx_mbufs[idx] = m;

  // 通知 E1000 环向前移动一个位置。
  regs[E1000_TDT] = (idx + 1) % TX_RING_SIZE;

  release(&e1000_lock);
  return 0;
}

static void
e1000_recv(void)
{
  //
  // Your code here.
  //
  // Check for packets that have arrived from the e1000
  // Create and deliver an mbuf for each packet (using net_rx()).
  //
  acquire(&e1000_lock);

  while(1){
    // RDT 表示驱动已经处理完成的最后一个 descriptor。
    // 所以下一个需要检查的是 RDT + 1。
    uint32 idx = (regs[E1000_RDT] + 1) % RX_RING_SIZE;
    struct rx_desc *desc = &rx_ring[idx];

    // DD 没置位，说明 E1000 还没有在这个 descriptor
    // 中放入一个完整的新数据包。
    if((desc->status & E1000_RXD_STAT_DD) == 0)
      break;

    struct mbuf *m = rx_mbufs[idx];

    // 硬件告诉我们的实际 packet 长度。
    m->len = desc->length;

    // 先为这个 RX descriptor 准备新的空 mbuf，
    // 因为旧 mbuf 马上要交给网络协议栈。
    struct mbuf *newm = mbufalloc(0);
    if(newm == 0)
      panic("e1000_recv");

    rx_mbufs[idx] = newm;
    desc->addr = (uint64)newm->head;

    // 清除状态，让硬件以后可以重新使用该 descriptor。
    desc->status = 0;

    // 告诉 E1000：这个 descriptor 已经由驱动处理完成，
    // 可以重新用于接收。
    regs[E1000_RDT] = idx;

    /*
     * 这里不要拿着 e1000_lock 调 net_rx()。
     *
     * net_rx() 进入网络协议栈后，有可能产生应答数据包，
     * 最终再次调用 e1000_transmit()。
     * e1000_transmit() 也会获取 e1000_lock，
     * 如果此时不释放会造成死锁。
     */
    release(&e1000_lock);

    net_rx(m);

    acquire(&e1000_lock);
  }

  release(&e1000_lock);
}

void
e1000_intr(void)
{
  // tell the e1000 we've seen this interrupt;
  // without this the e1000 won't raise any
  // further interrupts.
  regs[E1000_ICR] = 0xffffffff;

  e1000_recv();
}
