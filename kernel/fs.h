// On-disk file system format.
// Both the kernel and user programs use this header file.


#define ROOTINO  1   // root i-number
#define BSIZE 1024  // block size

// Disk layout:
// [ boot block | super block | log | inode blocks |
//                                          free bit map | data blocks]
//
// mkfs computes the super block and builds an initial file system. The
// super block describes the disk layout:
struct superblock {
  uint magic;        // Must be FSMAGIC
  uint size;         // Size of file system image (blocks)
  uint nblocks;      // Number of data blocks
  uint ninodes;      // Number of inodes.
  uint nlog;         // Number of log blocks
  uint logstart;     // Block number of first log block
  uint inodestart;   // Block number of first inode block
  uint bmapstart;    // Block number of first free map block
  uint datastart;    // 第一个数据块的块编号（数据区起始块号，紧随元数据区之后）   
};

#define FSMAGIC 0x10203040

// 直接块数量：文件Inode中直接记录的物理块索引数量
#define NDIRECT 11             

// 一级间接块数量：单个物理块可存储的块索引数量（BSIZE为块大小，uint为块号类型）
#define NINDIRECT (BSIZE / sizeof(uint))  

// 文件最大可寻址块数：直接块 + 一级间接块 + 二级间接块的总数量
// 计算公式：直接块(11) + 一级间接块(BSIZE/sizeof(uint)) + 二级间接块((BSIZE/sizeof(uint))²)
#define MAXFILE (NDIRECT + NINDIRECT + NINDIRECT * NINDIRECT)  

// On-disk inode structure
struct dinode {
  short type;           // File type
  short major;          // Major device number (T_DEVICE only)
  short minor;          // Minor device number (T_DEVICE only)
  short nlink;          // Number of links to inode in file system
  uint size;            // Size of file (bytes)
  uint addrs[NDIRECT+2];   // Data block addresses
  // 修改:数据块地址数组：
  // [0~NDIRECT-1]：直接块地址（共NDIRECT个）
  // [NDIRECT]：一级间接块地址（1个）
  // [NDIRECT+1]：二级间接块地址（1个）
  // 总计 NDIRECT + 2 个地址项
};

// Inodes per block.
#define IPB           (BSIZE / sizeof(struct dinode))

// Block containing inode i
#define IBLOCK(i, sb)     ((i) / IPB + sb.inodestart)

// Bitmap bits per block
#define BPB           (BSIZE*8)

// Block of free map containing bit for block b
#define BBLOCK(b, sb) ((b)/BPB + sb.bmapstart)

// Directory is a file containing a sequence of dirent structures.
#define DIRSIZ 14

struct dirent {
  ushort inum;
  char name[DIRSIZ];
};

struct inode* iget(uint dev, uint inum);

