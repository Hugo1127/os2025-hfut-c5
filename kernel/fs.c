// File system implementation.  Five layers:
//   + Blocks: allocator for raw disk blocks.
//   + Log: crash recovery for multi-step updates.
//   + Files: inode allocator, reading, writing, metadata.
//   + Directories: inode with special contents (list of other inodes!)
//   + Names: paths like /usr/rtm/xv6/fs.c for convenient naming.
//
// This file contains the low-level file system manipulation
// routines.  The (higher-level) system call implementations
// are in sysfile.c.

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "stat.h"
#include "spinlock.h"
#include "proc.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"
#include "file.h"

#define min(a, b) ((a) < (b) ? (a) : (b))
// there should be one superblock per disk device, but we run with
// only one device
struct superblock sb; 

// Read the super block.
static void
readsb(int dev, struct superblock *sb)
{
  struct buf *bp;

  bp = bread(dev, 1);
  memmove(sb, bp->data, sizeof(*sb));
  brelse(bp);
}

// Init fs
void
fsinit(int dev) {
  readsb(dev, &sb);
  if(sb.magic != FSMAGIC)
    panic("invalid file system");
  initlog(dev, &sb);
}

// Zero a block.
static void
bzero(int dev, int bno)
{
  struct buf *bp;

  bp = bread(dev, bno);
  memset(bp->data, 0, BSIZE);
  log_write(bp);
  brelse(bp);
}

// Blocks.

// Allocate a zeroed disk block from data area (after metadata).
// 从数据区域（元数据之后的区域）分配一个已清零的磁盘数据块
static uint
balloc(uint dev)
{
  int b, bi, m;
  struct buf *bp;

  bp = 0;
  // 从数据区域起始位置（sb.datastart）开始搜索，确保分配的数据块位于数据区域内
  // 改动:sb.datastart 是超级块中记录的文件系统数据区域起始标识,在元数据区之后
  for(b = sb.datastart; b < sb.size; b += BPB){
    bp = bread(dev, BBLOCK(b, sb));
    for(bi = 0; bi < BPB && b + bi < sb.size; bi++){
      m = 1 << (bi % 8);
      if((bp->data[bi/8] & m) == 0){  // Is block free?
        bp->data[bi/8] |= m;  // Mark block in use.
        log_write(bp);
        brelse(bp);
        bzero(dev, b + bi);
        return b + bi;
      }
    }
    brelse(bp);
  }
  panic("balloc: out of blocks");
}

// Free a disk block.
static void
bfree(int dev, uint b)
{
  struct buf *bp;
  int bi, m;

  bp = bread(dev, BBLOCK(b, sb));
  bi = b % BPB;
  m = 1 << (bi % 8);
  if((bp->data[bi/8] & m) == 0)
    panic("freeing free block");
  bp->data[bi/8] &= ~m;
  log_write(bp);
  brelse(bp);
}

// Inodes.
//
// An inode describes a single unnamed file.
// The inode disk structure holds metadata: the file's type,
// its size, the number of links referring to it, and the
// list of blocks holding the file's content.
//
// The inodes are laid out sequentially on disk at
// sb.startinode. Each inode has a number, indicating its
// position on the disk.
//
// The kernel keeps a cache of in-use inodes in memory
// to provide a place for synchronizing access
// to inodes used by multiple processes. The cached
// inodes include book-keeping information that is
// not stored on disk: ip->ref and ip->valid.
//
// An inode and its in-memory representation go through a
// sequence of states before they can be used by the
// rest of the file system code.
//
// * Allocation: an inode is allocated if its type (on disk)
//   is non-zero. ialloc() allocates, and iput() frees if
//   the reference and link counts have fallen to zero.
//
// * Referencing in cache: an entry in the inode cache
//   is free if ip->ref is zero. Otherwise ip->ref tracks
//   the number of in-memory pointers to the entry (open
//   files and current directories). iget() finds or
//   creates a cache entry and increments its ref; iput()
//   decrements ref.
//
// * Valid: the information (type, size, &c) in an inode
//   cache entry is only correct when ip->valid is 1.
//   ilock() reads the inode from
//   the disk and sets ip->valid, while iput() clears
//   ip->valid if ip->ref has fallen to zero.
//
// * Locked: file system code may only examine and modify
//   the information in an inode and its content if it
//   has first locked the inode.
//
// Thus a typical sequence is:
//   ip = iget(dev, inum)
//   ilock(ip)
//   ... examine and modify ip->xxx ...
//   iunlock(ip)
//   iput(ip)
//
// ilock() is separate from iget() so that system calls can
// get a long-term reference to an inode (as for an open file)
// and only lock it for short periods (e.g., in read()).
// The separation also helps avoid deadlock and races during
// pathname lookup. iget() increments ip->ref so that the inode
// stays cached and pointers to it remain valid.
//
// Many internal file system functions expect the caller to
// have locked the inodes involved; this lets callers create
// multi-step atomic operations.
//
// The icache.lock spin-lock protects the allocation of icache
// entries. Since ip->ref indicates whether an entry is free,
// and ip->dev and ip->inum indicate which i-node an entry
// holds, one must hold icache.lock while using any of those fields.
//
// An ip->lock sleep-lock protects all ip-> fields other than ref,
// dev, and inum.  One must hold ip->lock in order to
// read or write that inode's ip->valid, ip->size, ip->type, &c.

struct {
  struct spinlock lock;
  struct inode inode[NINODE];
} icache;

void
iinit()
{
  int i = 0;
  
  initlock(&icache.lock, "icache");
  for(i = 0; i < NINODE; i++) {
    initsleeplock(&icache.inode[i].lock, "inode");
  }
}


// Allocate an inode on device dev.
// Mark it as allocated by  giving it type type.
// Returns an unlocked but allocated and referenced inode.
struct inode*
ialloc(uint dev, short type)
{
  int inum;
  struct buf *bp;
  struct dinode *dip;

  for(inum = 1; inum < sb.ninodes; inum++){
    bp = bread(dev, IBLOCK(inum, sb));
    dip = (struct dinode*)bp->data + inum%IPB;
    if(dip->type == 0){  // a free inode
      memset(dip, 0, sizeof(*dip));
      dip->type = type;
      log_write(bp);   // mark it allocated on the disk
      brelse(bp);
      return iget(dev, inum);
    }
    brelse(bp);
  }
  panic("ialloc: no inodes");
}

// Copy a modified in-memory inode to disk.
// Must be called after every change to an ip->xxx field
// that lives on disk, since i-node cache is write-through.
// Caller must hold ip->lock.
void
iupdate(struct inode *ip)
{
  struct buf *bp;
  struct dinode *dip;

  bp = bread(ip->dev, IBLOCK(ip->inum, sb));
  dip = (struct dinode*)bp->data + ip->inum%IPB;
  dip->type = ip->type;
  dip->major = ip->major;
  dip->minor = ip->minor;
  dip->nlink = ip->nlink;
  dip->size = ip->size;
  memmove(dip->addrs, ip->addrs, sizeof(ip->addrs));
  log_write(bp);
  brelse(bp);
}

// Find the inode with number inum on device dev
// and return the in-memory copy. Does not lock
// the inode and does not read it from disk.
struct inode*
iget(uint dev, uint inum)
{
  struct inode *ip, *empty;

  acquire(&icache.lock);

  // Is the inode already cached?
  empty = 0;
  for(ip = &icache.inode[0]; ip < &icache.inode[NINODE]; ip++){
    if(ip->ref > 0 && ip->dev == dev && ip->inum == inum){
      ip->ref++;
      release(&icache.lock);
      return ip;
    }
    if(empty == 0 && ip->ref == 0)    // Remember empty slot.
      empty = ip;
  }

  // Recycle an inode cache entry.
  if(empty == 0)
    panic("iget: no inodes");

  ip = empty;
  ip->dev = dev;
  ip->inum = inum;
  ip->ref = 1;
  ip->valid = 0;
  release(&icache.lock);

  return ip;
}

// Increment reference count for ip.
// Returns ip to enable ip = idup(ip1) idiom.
struct inode*
idup(struct inode *ip)
{
  acquire(&icache.lock);
  ip->ref++;
  release(&icache.lock);
  return ip;
}

// Lock the given inode.
// Reads the inode from disk if necessary.
void
ilock(struct inode *ip)
{
  struct buf *bp;
  struct dinode *dip;

  if(ip == 0 || ip->ref < 1)
    panic("ilock");

  acquiresleep(&ip->lock);

  if(ip->valid == 0){
    bp = bread(ip->dev, IBLOCK(ip->inum, sb));
    dip = (struct dinode*)bp->data + ip->inum%IPB;
    ip->type = dip->type;
    ip->major = dip->major;
    ip->minor = dip->minor;
    ip->nlink = dip->nlink;
    ip->size = dip->size;
    memmove(ip->addrs, dip->addrs, sizeof(ip->addrs));
    brelse(bp);
    ip->valid = 1;
    if(ip->type == 0)
      panic("ilock: no type");
  }
}

// Unlock the given inode.
void
iunlock(struct inode *ip)
{
  if(ip == 0 || !holdingsleep(&ip->lock) || ip->ref < 1)
    panic("iunlock");

  releasesleep(&ip->lock);
}

// Drop a reference to an in-memory inode.
// If that was the last reference, the inode cache entry can
// be recycled.
// If that was the last reference and the inode has no links
// to it, free the inode (and its content) on disk.
// All calls to iput() must be inside a transaction in
// case it has to free the inode.
void
iput(struct inode *ip)
{
  acquire(&icache.lock);

  if(ip->ref == 1 && ip->valid && ip->nlink == 0){
    // inode has no links and no other references: truncate and free.

    // ip->ref == 1 means no other process can have ip locked,
    // so this acquiresleep() won't block (or deadlock).
    acquiresleep(&ip->lock);

    release(&icache.lock);

    itrunc(ip);
    ip->type = 0;
    iupdate(ip);
    ip->valid = 0;

    releasesleep(&ip->lock);

    acquire(&icache.lock);
  }

  ip->ref--;
  release(&icache.lock);
}

// Common idiom: unlock, then put.
void
iunlockput(struct inode *ip)
{
  iunlock(ip);
  iput(ip);
}

// Inode content
//
// The content (data) associated with each inode is stored
// in blocks on the disk. The first NDIRECT block numbers
// are listed in ip->addrs[].  The next NINDIRECT blocks are
// listed in block ip->addrs[NDIRECT].

// Return the disk block address of the nth block in inode ip.
// If there is no such block, bmap allocates one.

// static uint
// bmap(struct inode *ip, uint bn)
// {
//   uint addr, *a;
//   struct buf *bp;

//   if(bn < NDIRECT){
//     if((addr = ip->addrs[bn]) == 0)
//       ip->addrs[bn] = addr = balloc(ip->dev);
//     return addr;
//   }
//   bn -= NDIRECT;

//   if(bn < NINDIRECT){
//     // Load indirect block, allocating if necessary.
//     if((addr = ip->addrs[NDIRECT]) == 0)
//       ip->addrs[NDIRECT] = addr = balloc(ip->dev);
//     bp = bread(ip->dev, addr);
//     a = (uint*)bp->data;
//     if((addr = a[bn]) == 0){
//       a[bn] = addr = balloc(ip->dev);
//       log_write(bp);
//     }
//     brelse(bp);
//     return addr;
//   }

//   panic("bmap: out of range");
// }

// 修改bmap函数 - 为inode的逻辑块号分配物理块，并返回物理块号
// 支持三级寻址：直接块 -> 一级间接块 -> 二级间接块
// 参数：
//   ip: 目标inode指针
//   bn: 需要映射的逻辑块号
// 返回：分配成功的物理块号；超出范围则触发panic
static uint
bmap(struct inode *ip, uint bn)
{
    uint phy_blkno;          // 物理块号（最终返回值）
    uint *indir_blk_data;    // 间接块的数据区指针（存储块号数组）
    struct buf *blk_buf;     // 磁盘块缓存缓冲区

    // 1. 处理直接块：逻辑块号 < 直接块数量
    if (bn < NDIRECT) {
        // 若直接块未分配，则分配新物理块并记录到inode的直接块地址数组
        if ((phy_blkno = ip->addrs[bn]) == 0) {
            ip->addrs[bn] = phy_blkno = balloc(ip->dev);
        }
        return phy_blkno;
    }

    // 2. 处理一级间接块：逻辑块号 >= 直接块数量，且 < 直接块+一级间接块数量
    bn -= NDIRECT;  // 转换为一级间接块内的相对逻辑块号
    if (bn < NINDIRECT) {
        // 步骤1：若一级间接块本身未分配，先分配一级间接块的物理块
        if ((phy_blkno = ip->addrs[NDIRECT]) == 0) {
            ip->addrs[NDIRECT] = phy_blkno = balloc(ip->dev);
        }

        // 步骤2：读取一级间接块到缓存，检查目标逻辑块是否已分配
        blk_buf = bread(ip->dev, phy_blkno);
        indir_blk_data = (uint *)blk_buf->data;
        
        // 若目标块未分配，分配新物理块并写入间接块
        if ((phy_blkno = indir_blk_data[bn]) == 0) {
            indir_blk_data[bn] = phy_blkno = balloc(ip->dev);
            log_write(blk_buf);  // 将修改写入日志
        }
        
        brelse(blk_buf);  // 释放缓存块，避免资源泄漏
        return phy_blkno;
    }

    // 3. 处理二级间接块：逻辑块号 >= 直接块+一级间接块数量
    bn -= NINDIRECT;  // 转换为二级间接块内的相对逻辑块号
    if (bn < NINDIRECT * NINDIRECT) {
        // 步骤1：若二级间接块的顶级块未分配，先分配顶级块
        if ((phy_blkno = ip->addrs[NDIRECT + 1]) == 0) {
            ip->addrs[NDIRECT + 1] = phy_blkno = balloc(ip->dev);
        }

        // 步骤2：读取二级间接块的顶级块，定位一级间接块的物理地址
        blk_buf = bread(ip->dev, phy_blkno);
        indir_blk_data = (uint *)blk_buf->data;
        
        // 子步骤1：若对应的一级间接块未分配，先分配
        uint first_indir_idx = bn / NINDIRECT;  // 一级间接块在顶级块中的索引
        if ((phy_blkno = indir_blk_data[first_indir_idx]) == 0) {
            indir_blk_data[first_indir_idx] = phy_blkno = balloc(ip->dev);
            log_write(blk_buf);  
        }
        brelse(blk_buf);  // 释放顶级块缓存

        // 步骤3：读取一级间接块，分配最终的物理数据块
        uint second_indir_idx = bn % NINDIRECT;  // 数据块在一级间接块中的索引
        blk_buf = bread(ip->dev, phy_blkno);
        indir_blk_data = (uint *)blk_buf->data;
        
        if ((phy_blkno = indir_blk_data[second_indir_idx]) == 0) {
            indir_blk_data[second_indir_idx] = phy_blkno = balloc(ip->dev);
            log_write(blk_buf);  // 将修改写入日志
        }
        
        brelse(blk_buf);  // 释放一级间接块缓存
        return phy_blkno;
    }

    // 逻辑块号超出最大寻址范围，触发panic（内核终止）
    panic("bmap: logical block number out of range");
}

// Truncate inode (discard contents).
// Caller must hold ip->lock.
// void
// itrunc(struct inode *ip)
// {
//   int i, j;
//   struct buf *bp;
//   uint *a;

//   for(i = 0; i < NDIRECT; i++){
//     if(ip->addrs[i]){
//       bfree(ip->dev, ip->addrs[i]);
//       ip->addrs[i] = 0;
//     }
//   }

//   if(ip->addrs[NDIRECT]){
//     bp = bread(ip->dev, ip->addrs[NDIRECT]);
//     a = (uint*)bp->data;
//     for(j = 0; j < NINDIRECT; j++){
//       if(a[j])
//         bfree(ip->dev, a[j]);
//     }
//     brelse(bp);
//     bfree(ip->dev, ip->addrs[NDIRECT]);
//     ip->addrs[NDIRECT] = 0;
//   }

//   ip->size = 0;
//   iupdate(ip);
// }

// itrunc - 截断inode关联的所有数据块（释放所有已分配的物理块，重置文件大小）
// 参数：
//   ip: 目标inode指针（需持有inode锁）
// 操作逻辑：
//   1. 释放所有直接块
//   2. 释放一级间接块及其指向的所有数据块
//   3. 释放二级间接块的顶级块、一级间接块、及所有数据块
//   4. 重置inode大小并持久化到磁盘
void
itrunc(struct inode *ip)
{
    int direct_idx;               // 直接块索引
    int first_indir_idx;          // 一级间接块内的索引
    int second_indir_idx;         // 二级间接块内的层级索引
    struct buf *blk_buf;          // 磁盘块缓存缓冲区
    uint *indir_blk_data;         // 间接块的数据区指针（存储块号数组）

    // 1. 释放所有直接块
    for (direct_idx = 0; direct_idx < NDIRECT; direct_idx++) {
        // 若直接块已分配，释放物理块并清空地址
        if (ip->addrs[direct_idx]) {
            bfree(ip->dev, ip->addrs[direct_idx]);
            ip->addrs[direct_idx] = 0;
        }
    }

    // 2. 释放一级间接块（及指向的所有数据块）
    if (ip->addrs[NDIRECT]) {
        // 读取一级间接块到缓存
        blk_buf = bread(ip->dev, ip->addrs[NDIRECT]);
        indir_blk_data = (uint *)blk_buf->data;

        // 遍历一级间接块内的所有数据块地址，释放对应物理块
        for (first_indir_idx = 0; first_indir_idx < NINDIRECT; first_indir_idx++) {
            if (indir_blk_data[first_indir_idx]) {
                bfree(ip->dev, indir_blk_data[first_indir_idx]);
            }
        }

        // 释放一级间接块自身的缓存和物理块，清空地址
        brelse(blk_buf);
        bfree(ip->dev, ip->addrs[NDIRECT]);
        ip->addrs[NDIRECT] = 0;
    }

    // 3. 释放二级间接块（顶级块→一级间接块→数据块）
    if (ip->addrs[NDIRECT + 1]) {
        // 步骤1：读取二级间接块的顶级块
        blk_buf = bread(ip->dev, ip->addrs[NDIRECT + 1]);
        indir_blk_data = (uint *)blk_buf->data;

        // 步骤2：遍历顶级块中的所有一级间接块地址
        for (first_indir_idx = 0; first_indir_idx < NINDIRECT; first_indir_idx++) {
            if (indir_blk_data[first_indir_idx]) {
                // 子步骤1：读取当前一级间接块
                struct buf *second_blk_buf = bread(ip->dev, indir_blk_data[first_indir_idx]);
                uint *second_indir_data = (uint *)second_blk_buf->data;

                // 子步骤2：释放当前一级间接块指向的所有数据块
                for (second_indir_idx = 0; second_indir_idx < NINDIRECT; second_indir_idx++) {
                    if (second_indir_data[second_indir_idx]) {
                        bfree(ip->dev, second_indir_data[second_indir_idx]);
                    }
                }

                // 子步骤3：释放当前一级间接块自身
                brelse(second_blk_buf);
                bfree(ip->dev, indir_blk_data[first_indir_idx]);
            }
        }

        // 步骤3：释放二级间接块的顶级块自身，清空地址
        brelse(blk_buf);
        bfree(ip->dev, ip->addrs[NDIRECT + 1]);
        ip->addrs[NDIRECT + 1] = 0;
    }

    // 4. 重置文件大小并将inode修改保存到磁盘
    ip->size = 0;
    iupdate(ip);
}

// Copy stat information from inode.
// Caller must hold ip->lock.
void
stati(struct inode *ip, struct stat *st)
{
  st->dev = ip->dev;
  st->ino = ip->inum;
  st->type = ip->type;
  st->nlink = ip->nlink;
  st->size = ip->size;
}

// Read data from inode.
// Caller must hold ip->lock.
// If user_dst==1, then dst is a user virtual address;
// otherwise, dst is a kernel address.
int
readi(struct inode *ip, int user_dst, uint64 dst, uint off, uint n)
{
  uint tot, m;
  struct buf *bp;

  if(off > ip->size || off + n < off)
    return 0;
  if(off + n > ip->size)
    n = ip->size - off;

  for(tot=0; tot<n; tot+=m, off+=m, dst+=m){
    bp = bread(ip->dev, bmap(ip, off/BSIZE));
    m = min(n - tot, BSIZE - off%BSIZE);
    if(either_copyout(user_dst, dst, bp->data + (off % BSIZE), m) == -1) {
      brelse(bp);
      tot = -1;
      break;
    }
    brelse(bp);
  }
  return tot;
}

// Write data to inode.
// Caller must hold ip->lock.
// If user_src==1, then src is a user virtual address;
// otherwise, src is a kernel address.
// Returns the number of bytes successfully written.
// If the return value is less than the requested n,
// there was an error of some kind.
int
writei(struct inode *ip, int user_src, uint64 src, uint off, uint n)
{
  uint tot, m;
  struct buf *bp;

  if(off > ip->size || off + n < off)
    return -1;
  if(off + n > MAXFILE*BSIZE)
    return -1;

  for(tot=0; tot<n; tot+=m, off+=m, src+=m){
    bp = bread(ip->dev, bmap(ip, off/BSIZE));
    m = min(n - tot, BSIZE - off%BSIZE);
    if(either_copyin(bp->data + (off % BSIZE), user_src, src, m) == -1) {
      brelse(bp);
      break;
    }
    log_write(bp);
    brelse(bp);
  }

  if(off > ip->size)
    ip->size = off;

  // write the i-node back to disk even if the size didn't change
  // because the loop above might have called bmap() and added a new
  // block to ip->addrs[].
  iupdate(ip);

  return tot;
}

// Directories

int
namecmp(const char *s, const char *t)
{
  return strncmp(s, t, DIRSIZ);
}

// Look for a directory entry in a directory.
// If found, set *poff to byte offset of entry.
struct inode*
dirlookup(struct inode *dp, char *name, uint *poff)
{
  uint off, inum;
  struct dirent de;

  if(dp->type != T_DIR)
    panic("dirlookup not DIR");

  for(off = 0; off < dp->size; off += sizeof(de)){
    if(readi(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
      panic("dirlookup read");
    if(de.inum == 0)
      continue;
    if(namecmp(name, de.name) == 0){
      // entry matches path element
      if(poff)
        *poff = off;
      inum = de.inum;
      return iget(dp->dev, inum);
    }
  }

  return 0;
}

// Write a new directory entry (name, inum) into the directory dp.
int
dirlink(struct inode *dp, char *name, uint inum)
{
  int off;
  struct dirent de;
  struct inode *ip;

  // Check that name is not present.
  if((ip = dirlookup(dp, name, 0)) != 0){
    iput(ip);
    return -1;
  }

  // Look for an empty dirent.
  for(off = 0; off < dp->size; off += sizeof(de)){
    if(readi(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
      panic("dirlink read");
    if(de.inum == 0)
      break;
  }

  strncpy(de.name, name, DIRSIZ);
  de.inum = inum;
  if(writei(dp, 0, (uint64)&de, off, sizeof(de)) != sizeof(de))
    panic("dirlink");

  return 0;
}

// Paths

// Copy the next path element from path into name.
// Return a pointer to the element following the copied one.
// The returned path has no leading slashes,
// so the caller can check *path=='\0' to see if the name is the last one.
// If no name to remove, return 0.
//
// Examples:
//   skipelem("a/bb/c", name) = "bb/c", setting name = "a"
//   skipelem("///a//bb", name) = "bb", setting name = "a"
//   skipelem("a", name) = "", setting name = "a"
//   skipelem("", name) = skipelem("////", name) = 0
//
static char*
skipelem(char *path, char *name)
{
  char *s;
  int len;

  while(*path == '/')
    path++;
  if(*path == 0)
    return 0;
  s = path;
  while(*path != '/' && *path != 0)
    path++;
  len = path - s;
  if(len >= DIRSIZ)
    memmove(name, s, DIRSIZ);
  else {
    memmove(name, s, len);
    name[len] = 0;
  }
  while(*path == '/')
    path++;
  return path;
}

// 功能：根据传入的路径名查找并返回对应的inode（索引节点）
//       支持基于进程挂载命名空间的根目录查找，同时支持查找父目录inode
// 注意：调用该函数时必须处于事务中（因内部调用了iput()，需事务保护inode操作）
// 参数：
//   path - 待解析的文件/目录路径名（支持绝对路径和相对路径）
//   nameiparent - 查找标识：非0时返回路径最后一个元素的父目录inode，并将最后一个元素拷贝到name中；0时直接返回路径对应inode
//   name - 用于存储路径最后一个元素的缓冲区（需有至少DIRSIZ字节的空间，仅在nameiparent非0时有效）
// 返回值：成功返回对应inode指针，失败返回0
static struct inode*
namex(char *path, int nameiparent, char *name)
{
  struct inode *ip, *next;  // ip：当前遍历的inode；next：下一个待遍历的inode
  struct proc *p = myproc();// 获取当前进程结构体指针，用于获取进程的挂载命名空间和当前工作目录

  // 第一步：确定路径解析的起始inode（区分绝对路径和相对路径）
  if(*path == '/') {
    // 绝对路径：优先使用当前进程挂载命名空间中的根目录
    if(p && p->ns && p->ns->mnt_ns && p->ns->mnt_ns->root) {
      // 进程已关联有效挂载命名空间且根目录存在，复制根目录inode（idup增加引用计数）
      ip = idup(p->ns->mnt_ns->root);
    } else {
      // 无有效挂载命名空间根目录，降级使用系统全局根目录（ROOTDEV：根设备；ROOTINO：根inode编号）
      ip = iget(ROOTDEV, ROOTINO);
    }
  } else {
    if(p) {
    ip = idup(p->cwd);// 相对路径：复制当前进程的当前工作目录（cwd）inode作为起始节点
    }
    else ip = iget(ROOTDEV, ROOTINO);
  }

  // 第二步：循环解析路径中的每个元素，逐步查找对应的inode
  // skipelem：跳过当前路径元素，返回下一个路径元素的起始地址，并将当前元素拷贝到name中
  while((path = skipelem(path, name)) != 0){
    ilock(ip);  // 加锁当前inode，保护目录内容不被并发修改

    // 检查当前inode是否为目录类型：非目录则无法继续解析子路径，返回失败
    if(ip->type != T_DIR){
      iunlockput(ip);  // 解锁并减少inode引用计数（失败时释放当前inode资源）
      return 0;
    }

    // 若开启了父目录查找标识，且当前已是路径最后一个元素（path为空），停止解析并返回父目录inode
    if(nameiparent && *path == '\0'){
      iunlock(ip);  // 仅解锁（不释放inode，因要返回该父目录inode）
      return ip;
    }

    // 在当前目录inode中查找指定名称（name）的子项，获取子项inode
    if((next = dirlookup(ip, name, 0)) == 0){
      iunlockput(ip);  // 查找失败，解锁并释放当前inode
      return 0;
    }

    // 解锁并释放当前inode（已获取子项inode，无需再持有当前inode）
    iunlockput(ip);
    ip = next;  // 将子项inode作为下一轮解析的当前inode
  }

  // 第三步：处理路径解析完成后的特殊情况（仅针对父目录查找标识）
  if(nameiparent){
    // 若开启了父目录查找，但路径无最后一个元素（如传入路径为"/"且无后续元素），释放inode并返回失败
    iput(ip);
    return 0;
  }

  // 正常查找（非父目录查找），返回路径对应的最终inode
  return ip;
}

struct inode*
namei(char *path)
{
  char name[DIRSIZ];
  return namex(path, 0, name);
}

struct inode*
nameiparent(char *path, char *name)
{
  return namex(path, 1, name);
}

// 系统调用：获取文件系统的核心信息（超级块信息）
// 返回值：成功返回0，失败返回-1
uint64
sys_fsinfo(void)
{
  // 用于存储用户态传递过来的缓冲区地址（用户空间虚拟地址）
  uint64 addr;
  
  // 1. 从系统调用的第0个参数中提取用户态缓冲区地址，并存储到addr中
  // argaddr函数作用：解析系统调用参数，将第0个参数（用户态地址）转换为内核可识别的uint64类型
  // 若返回值<0，表示参数解析失败（如无效地址等），直接返回-1表示系统调用失败
  if(argaddr(0, &addr) < 0)
    return -1;
  
  // 2. 将内核中的超级块（sb）数据拷贝到用户态缓冲区中
  // myproc()->pagetable：获取当前进程的页表，用于地址空间转换（内核态->用户态）
  // addr：用户态缓冲区的起始地址（目标地址）
  // (char*)&sb：内核中超级块（sb）的起始地址（源地址），sb存储了文件系统的核心元信息（如块数、inode数等）
  // sizeof(sb)：要拷贝的字节数（超级块的大小）
  // copyout函数作用：安全地将内核空间数据拷贝到用户空间，避免地址越界等问题
  // 若返回值<0，表示拷贝失败（如用户态缓冲区不可写、地址无效等），返回-1表示系统调用失败
  if(copyout(myproc()->pagetable, addr, (char*)&sb, sizeof(sb)) < 0)
    return -1;
  
  // 3. 所有操作成功完成，返回0表示系统调用执行成功
  return 0;
}
