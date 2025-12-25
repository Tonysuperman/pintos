#include "filesys/inode.h"
#include <list.h>
#include <debug.h>
#include <round.h>
#include <string.h>
#include "filesys/filesys.h"
#include "filesys/free-map.h"
#include "threads/malloc.h"

/* Identifies an inode. */
#define INODE_MAGIC 0x494e4f44

#define INDIRECT_PTRS 128

#define DIRECT_BLOCKS 4
#define INDIRECT_BLOCKS 9
#define DOUBLE_DIRECT_BLOCKS 1
#define INODE_PTRS 14

#define DEBUG 0

/* On-disk inode.
   Must be exactly BLOCK_SECTOR_SIZE bytes long. */
struct inode_disk {
  block_sector_t start; /* First data sector. */
  off_t length;         /* File size in bytes. */
  unsigned magic;       /* Magic number. */

  uint32_t direct_index;          // 直接块索引
  uint32_t indirect_index;        // 间接块索引
  uint32_t double_indirect_index; // 双重间接块索引
  block_sector_t blocks[14];      // 数据块指针数组
  bool is_dir;                    // 是否是目录
  uint32_t dir_dep;               // 目录深度
  block_sector_t parent;          // 父目录的 inode 号

  uint32_t unused[105]; /* Not used. */
};

/* Returns the number of sectors to allocate for an inode SIZE
   bytes long. */
static inline size_t bytes_to_sectors(off_t size) { return DIV_ROUND_UP(size, BLOCK_SECTOR_SIZE); }

/* In-memory inode. */
struct inode {
  struct list_elem elem;  /* Element in inode list. */
  block_sector_t sector;  /* Sector number of disk location. */
  int open_cnt;           /* Number of openers. */
  bool removed;           /* True if deleted, false otherwise. */
  int deny_write_cnt;     /* 0: writes ok, >0: deny writes. */
  struct inode_disk data; /* Inode content. */

  struct lock lock;
};

off_t inode_grow(struct inode_disk* inode_disk, off_t length);
bool inode_alloc(struct inode_disk* inode_disk);
void inode_free(struct inode_disk* inode_disk);

/* Returns the block device sector that contains byte offset POS
   within INODE.
   Returns -1 if INODE does not contain data for a byte at offset
   POS. */
static block_sector_t byte_to_sector(const struct inode* inode, off_t pos) {
  ASSERT(inode != NULL);
  if (pos < inode->data.length) {
    uint32_t idx;
    uint32_t blocks[INDIRECT_PTRS];

    if (pos < DIRECT_BLOCKS * BLOCK_SECTOR_SIZE) {
      return inode->data.blocks[pos / BLOCK_SECTOR_SIZE];
    } else if (pos < (DIRECT_BLOCKS + INDIRECT_BLOCKS * INDIRECT_PTRS) * BLOCK_SECTOR_SIZE) {
      pos -= DIRECT_BLOCKS * BLOCK_SECTOR_SIZE;
      idx = pos / (INDIRECT_PTRS * BLOCK_SECTOR_SIZE) + DIRECT_BLOCKS;
      block_read(fs_device, inode->data.blocks[idx], &blocks);
      pos %= INDIRECT_PTRS * BLOCK_SECTOR_SIZE;
      return blocks[pos / BLOCK_SECTOR_SIZE];
    } else {
      block_read(fs_device, inode->data.blocks[INODE_PTRS - 1], &blocks);
      pos -= (DIRECT_BLOCKS + INDIRECT_BLOCKS * INDIRECT_PTRS) * BLOCK_SECTOR_SIZE;
      idx = pos / (INDIRECT_PTRS * BLOCK_SECTOR_SIZE);
      block_read(fs_device, blocks[idx], &blocks);
      pos %= INDIRECT_PTRS * BLOCK_SECTOR_SIZE;
      return blocks[pos / BLOCK_SECTOR_SIZE];
    }
  } else
    return -1;
}

/* List of open inodes, so that opening a single inode twice
   returns the same `struct inode'. */
static struct list open_inodes;

/* Initializes the inode module. */
void inode_init(void) { list_init(&open_inodes); }

/* Initializes an inode with LENGTH bytes of data and
   writes the new inode to sector SECTOR on the file system
   device.
   Returns true if successful.
   Returns false if memory or disk allocation fails. */
bool inode_create(block_sector_t sector, off_t length) {
  struct inode_disk* disk_inode = NULL;
  bool success = false;
  ASSERT(length >= 0);

  /* If this assertion fails, the inode structure is not exactly
     one sector in size, and you should fix that. */

  ASSERT(sizeof *disk_inode == BLOCK_SECTOR_SIZE);

  disk_inode = calloc(1, sizeof *disk_inode);
  if (disk_inode != NULL) {
    // size_t sectors = bytes_to_sectors(length);
    disk_inode->length = length;
    disk_inode->magic = INODE_MAGIC;
    disk_inode->is_dir = false;
    disk_inode->dir_dep = 0;
    disk_inode->parent = ROOT_DIR_SECTOR;
    if (inode_alloc(disk_inode)) {
      block_write(fs_device, sector, disk_inode);
      success = true;
    }
    free(disk_inode);
  }
  return success;
}

bool inode_create_dir(block_sector_t sector, off_t length) {
  struct inode_disk* disk_inode = NULL;
  bool success = false;
  ASSERT(length >= 0);

  /* If this assertion fails, the inode structure is not exactly
     one sector in size, and you should fix that. */

  ASSERT(sizeof *disk_inode == BLOCK_SECTOR_SIZE);

  disk_inode = calloc(1, sizeof *disk_inode);
  if (disk_inode != NULL) {
    // size_t sectors = bytes_to_sectors(length);

    disk_inode->length = length;
    disk_inode->magic = INODE_MAGIC;
    disk_inode->is_dir = true;
    disk_inode->dir_dep = 0;
    disk_inode->parent = ROOT_DIR_SECTOR;
    if (inode_alloc(disk_inode)) {
      block_write(fs_device, sector, disk_inode);
      success = true;
    }
    free(disk_inode);
  }
  return success;
}

/* Reads an inode from SECTOR
   and returns a `struct inode' that contains it.
   Returns a null pointer if memory allocation fails. */
struct inode* inode_open(block_sector_t sector) {
  struct list_elem* e;
  struct inode* inode;

  /* Check whether this inode is already open. */
  for (e = list_begin(&open_inodes); e != list_end(&open_inodes); e = list_next(e)) {
    inode = list_entry(e, struct inode, elem);
    if (inode->sector == sector) {
      inode_reopen(inode);
      return inode;
    }
  }

  /* Allocate memory. */
  inode = malloc(sizeof *inode);
  if (inode == NULL)
    return NULL;

  /* Initialize. */
  list_push_front(&open_inodes, &inode->elem);
  inode->sector = sector;
  inode->open_cnt = 1;
  inode->deny_write_cnt = 0;
  inode->removed = false;
  lock_init(&inode->lock);
  block_read(fs_device, inode->sector, &inode->data);
  return inode;
}

/* Reopens and returns INODE. */
struct inode* inode_reopen(struct inode* inode) {
  if (inode != NULL)
    inode->open_cnt++;
  return inode;
}

/* Returns INODE's inode number. */
block_sector_t inode_get_inumber(const struct inode* inode) { return inode->sector; }

/* Closes INODE and writes it to disk.
   If this was the last reference to INODE, frees its memory.
   If INODE was also a removed inode, frees its blocks. */
void inode_close(struct inode* inode) {
  /* Ignore null pointer. */
  if (inode == NULL)
    return;

  /* Release resources if this was the last opener. */
  if (--inode->open_cnt == 0) {
    /* Remove from inode list and release lock. */
    list_remove(&inode->elem);

    /* Deallocate blocks if removed. */
    if (inode->removed) {
      free_map_release(inode->sector, 1);
      inode_free(&inode->data);
    } else
      block_write(fs_device, inode->sector, &inode->data);

    free(inode);
  }
}

/* Marks INODE to be deleted when it is closed by the last caller who
   has it open. */
void inode_remove(struct inode* inode) {
  ASSERT(inode != NULL);
  inode->removed = true;
}

/* Reads SIZE bytes from INODE into BUFFER, starting at position OFFSET.
   Returns the number of bytes actually read, which may be less
   than SIZE if an error occurs or end of file is reached. */
off_t inode_read_at(struct inode* inode, void* buffer_, off_t size, off_t offset) {
  uint8_t* buffer = buffer_;
  off_t bytes_read = 0;
  uint8_t* bounce = NULL;

  if (offset >= inode_length(inode))
    return 0;

  while (size > 0) {
    /* Disk sector to read, starting byte offset within sector. */
    block_sector_t sector_idx = byte_to_sector(inode, offset);
    int sector_ofs = offset % BLOCK_SECTOR_SIZE;

    /* Bytes left in inode, bytes left in sector, lesser of the two. */
    off_t inode_left = inode_length(inode) - offset;
    int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
    int min_left = inode_left < sector_left ? inode_left : sector_left;

    /* Number of bytes to actually copy out of this sector. */
    int chunk_size = size < min_left ? size : min_left;
    if (chunk_size <= 0)
      break;

    if (sector_ofs == 0 && chunk_size == BLOCK_SECTOR_SIZE) {
      /* Read full sector directly into caller's buffer. */
      block_read(fs_device, sector_idx, buffer + bytes_read);
    } else {
      /* Read sector into bounce buffer, then partially copy
             into caller's buffer. */
      if (bounce == NULL) {
        bounce = malloc(BLOCK_SECTOR_SIZE);
        if (bounce == NULL)
          break;
      }
      block_read(fs_device, sector_idx, bounce);
      memcpy(buffer + bytes_read, bounce + sector_ofs, chunk_size);
    }

    /* Advance. */
    size -= chunk_size;
    offset += chunk_size;
    bytes_read += chunk_size;
  }
  free(bounce);

  return bytes_read;
}

/* Writes SIZE bytes from BUFFER into INODE, starting at OFFSET.
   Returns the number of bytes actually written, which may be
   less than SIZE if end of file is reached or an error occurs.
   (Normally a write at end of file would extend the inode, but
   growth is not yet implemented.) */
off_t inode_write_at(struct inode* inode, const void* buffer_, off_t size, off_t offset) {
  const uint8_t* buffer = buffer_;
  off_t bytes_written = 0;
  uint8_t* bounce = NULL;
  if (DEBUG)
    printf("\ninode_write_at check %d\n", inode->deny_write_cnt);
  if (inode->deny_write_cnt)
    return 0;

  if (offset + size > inode_length(inode)) {
    if (!inode->data.is_dir)
      inode_lock(inode);
    inode->data.length = inode_grow(&inode->data, offset + size);

    if (!inode->data.is_dir)
      inode_unlock(inode);
  }

  while (size > 0) {
    /* Sector to write, starting byte offset within sector. */
    block_sector_t sector_idx = byte_to_sector(inode, offset);
    int sector_ofs = offset % BLOCK_SECTOR_SIZE;

    /* Bytes left in inode, bytes left in sector, lesser of the two. */
    off_t inode_left = inode_length(inode) - offset;
    int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
    int min_left = inode_left < sector_left ? inode_left : sector_left;
    /* Number of bytes to actually write into this sector. */
    int chunk_size = size < min_left ? size : min_left;
    if (chunk_size <= 0)
      break;

    if (sector_ofs == 0 && chunk_size == BLOCK_SECTOR_SIZE) {
      /* Write full sector directly to disk. */
      block_write(fs_device, sector_idx, buffer + bytes_written);
    } else {
      /* We need a bounce buffer. */
      if (bounce == NULL) {
        bounce = malloc(BLOCK_SECTOR_SIZE);
        if (bounce == NULL)
          break;
      }

      /* If the sector contains data before or after the chunk
             we're writing, then we need to read in the sector
             first.  Otherwise we start with a sector of all zeros. */
      if (sector_ofs > 0 || chunk_size < sector_left)
        block_read(fs_device, sector_idx, bounce);
      else
        memset(bounce, 0, BLOCK_SECTOR_SIZE);
      memcpy(bounce + sector_ofs, buffer + bytes_written, chunk_size);
      block_write(fs_device, sector_idx, bounce);
    }

    /* Advance. */
    size -= chunk_size;
    offset += chunk_size;
    bytes_written += chunk_size;
  }
  free(bounce);
  return bytes_written;
}

/* Disables writes to INODE.
   May be called at most once per inode opener. */
void inode_deny_write(struct inode* inode) {
  inode->deny_write_cnt++;
  if (DEBUG)
    printf("\n=====\ninode_deny_write++ %d\n=====\n", inode->deny_write_cnt);
  ASSERT(inode->deny_write_cnt <= inode->open_cnt);
}

/* Re-enables writes to INODE.
   Must be called once by each inode opener who has called
   inode_deny_write() on the inode, before closing the inode. */
void inode_allow_write(struct inode* inode) {
  ASSERT(inode->deny_write_cnt > 0);
  ASSERT(inode->deny_write_cnt <= inode->open_cnt);
  inode->deny_write_cnt--;
  if (DEBUG)
    printf("\n=====\ninode_deny_write-- %d\n=====\n", inode->deny_write_cnt);
}

/* Returns the length, in bytes, of INODE's data. */
off_t inode_length(const struct inode* inode) { return inode->data.length; }

off_t inode_grow(struct inode_disk* inode_disk, off_t length) {
  static char zeros[BLOCK_SECTOR_SIZE];
  size_t grow_sectors = bytes_to_sectors(length) - bytes_to_sectors(inode_disk->length);
  if (grow_sectors == 0)
    return length;
  while (inode_disk->direct_index < DIRECT_BLOCKS && grow_sectors != 0) {
    free_map_allocate(1, &inode_disk->blocks[inode_disk->direct_index]);
    block_write(fs_device, inode_disk->blocks[inode_disk->direct_index], zeros);
    inode_disk->direct_index++;
    grow_sectors--;
  }

  while (inode_disk->direct_index < DIRECT_BLOCKS + INDIRECT_BLOCKS && grow_sectors != 0) {
    block_sector_t blocks[128];

    if (inode_disk->indirect_index == 0)
      free_map_allocate(1, &inode_disk->blocks[inode_disk->direct_index]);
    else
      block_read(fs_device, inode_disk->blocks[inode_disk->direct_index], &blocks);

    while (inode_disk->indirect_index < INDIRECT_PTRS && grow_sectors != 0) {
      free_map_allocate(1, &blocks[inode_disk->indirect_index]);
      block_write(fs_device, blocks[inode_disk->indirect_index], zeros);
      inode_disk->indirect_index++;
      grow_sectors--;
    }

    block_write(fs_device, inode_disk->blocks[inode_disk->direct_index], &blocks);

    if (inode_disk->indirect_index == INDIRECT_PTRS) {
      inode_disk->indirect_index = 0;
      inode_disk->direct_index++;
    }
  }

  if (inode_disk->direct_index == INODE_PTRS - 1 && grow_sectors != 0) {
    block_sector_t level_one[128];
    block_sector_t level_two[128];

    if (inode_disk->double_indirect_index == 0 && inode_disk->indirect_index == 0)
      free_map_allocate(1, &inode_disk->blocks[inode_disk->direct_index]);
    else
      block_read(fs_device, inode_disk->blocks[inode_disk->direct_index], &level_one);

    while (inode_disk->indirect_index < INDIRECT_PTRS && grow_sectors != 0) {
      if (inode_disk->double_indirect_index == 0)
        free_map_allocate(1, &level_one[inode_disk->indirect_index]);
      else
        block_read(fs_device, level_one[inode_disk->indirect_index], &level_two);

      while (inode_disk->double_indirect_index < INDIRECT_PTRS && grow_sectors != 0) {
        free_map_allocate(1, &level_two[inode_disk->double_indirect_index]);
        block_write(fs_device, level_two[inode_disk->double_indirect_index], zeros);
        inode_disk->double_indirect_index++;
        grow_sectors--;
      }

      block_write(fs_device, level_one[inode_disk->indirect_index], &level_two);

      if (inode_disk->double_indirect_index == INDIRECT_PTRS) {
        inode_disk->double_indirect_index = 0;
        inode_disk->indirect_index++;
      }
    }

    block_write(fs_device, inode_disk->blocks[inode_disk->direct_index], &level_one);
  }

  return length;
}

bool inode_alloc(struct inode_disk* inode_disk) {
  off_t length = inode_disk->length;
  inode_disk->length = 0;
  inode_disk->direct_index = 0;
  inode_disk->indirect_index = 0;
  inode_disk->double_indirect_index = 0;
  inode_disk->length = inode_grow(inode_disk, length);
  return inode_disk->length == length;
}

void inode_free(struct inode_disk* inode_disk) {
  size_t sector_num = bytes_to_sectors(inode_disk->length);
  size_t idx = 0;

  if (sector_num == 0) {
    return;
  }

  while (idx < DIRECT_BLOCKS && sector_num != 0) {
    free_map_release(inode_disk->blocks[idx], 1);
    sector_num--;
    idx++;
  }

  while (inode_disk->direct_index >= DIRECT_BLOCKS && idx < DIRECT_BLOCKS + INDIRECT_BLOCKS &&
         sector_num != 0) {
    size_t free_blocks = sector_num < INDIRECT_PTRS ? sector_num : INDIRECT_PTRS;

    size_t i;
    block_sector_t block[128];
    block_read(fs_device, inode_disk->blocks[idx], &block);

    for (i = 0; i < free_blocks; i++) {
      free_map_release(block[i], 1);
      sector_num--;
    }

    free_map_release(inode_disk->blocks[idx], 1);
    idx++;
  }

  if (inode_disk->direct_index == INODE_PTRS - 1) {
    size_t i, j;
    block_sector_t level_one[128], level_two[128];

    block_read(fs_device, inode_disk->blocks[INODE_PTRS - 1], &level_one);

    size_t indirect_blocks = DIV_ROUND_UP(sector_num, INDIRECT_PTRS * BLOCK_SECTOR_SIZE);

    for (i = 0; i < indirect_blocks; i++) {
      size_t free_blocks = sector_num < INDIRECT_PTRS ? sector_num : INDIRECT_PTRS;

      block_read(fs_device, level_one[i], &level_two);

      for (j = 0; j < free_blocks; j++) {
        free_map_release(level_two[j], 1);
        sector_num--;
      }

      free_map_release(level_one[i], 1);
    }

    free_map_release(inode_disk->blocks[INODE_PTRS - 1], 1);
  }
}

bool inode_is_dir(const struct inode* inode) { return inode->data.is_dir; }

int inode_get_open_cnt(const struct inode* inode) { return inode->open_cnt; }

int inode_get_dep(const struct inode* inode) { return inode->data.dir_dep; }

block_sector_t inode_get_parent(const struct inode* inode) { return inode->data.parent; }

bool inode_set_parent(block_sector_t parent, block_sector_t child) {
  struct inode* inode = inode_open(child);
  struct inode* inode_p = inode_open(parent);

  if (!inode)
    return false;

  inode->data.parent = parent;
  inode->data.dir_dep = inode_p->data.dir_dep + 1;
  inode_close(inode);
  inode_close(inode_p);
  return true;
}

void inode_lock(const struct inode* inode) { lock_acquire(&((struct inode*)inode)->lock); }

void inode_unlock(const struct inode* inode) { lock_release(&((struct inode*)inode)->lock); }