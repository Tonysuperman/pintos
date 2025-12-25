#include "userprog/syscall.h"
#include <stdio.h>
#include <syscall-nr.h>

#include "threads/interrupt.h"
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "threads/malloc.h"
#include "userprog/process.h"
#include "userprog/pagedir.h"
#include "devices/shutdown.h"
#include "devices/input.h"
#include "filesys/filesys.h"
#include "filesys/file.h"
#include "lib/float.h"

#define DEBUG 0
#define LOG(x)                                                                                     \
  if (DEBUG) {                                                                                     \
    printf("\n=====\n");                                                                           \
    printf(x);                                                                                     \
    printf("\n=====\n");                                                                           \
  }

static void syscall_halt(struct intr_frame* f);
static void syscall_exit(struct intr_frame* f);
static void syscall_exec(struct intr_frame* f);
static void syscall_wait(struct intr_frame* f);

static void syscall_create(struct intr_frame* f);
static void syscall_remove(struct intr_frame* f);
static void syscall_open(struct intr_frame* f);
static void syscall_filesize(struct intr_frame* f);
static void syscall_read(struct intr_frame* f);
static void syscall_write(struct intr_frame* f);
static void syscall_seek(struct intr_frame* f);
static void syscall_tell(struct intr_frame* f);
static void syscall_close(struct intr_frame* f);

static void syscall_practice(struct intr_frame* f);
static void syscall_compute_e(struct intr_frame* f);

static void syscall_chdir(struct intr_frame* f);
static void syscall_mkdir(struct intr_frame* f);
static void syscall_readdir(struct intr_frame* f);
static void syscall_isdir(struct intr_frame* f);
static void syscall_inumber(struct intr_frame* f);

static void* check_read_user_ptr(const void* ptr, size_t size);
static void* check_write_user_ptr(void* ptr, size_t size);
static char* check_read_user_str(const char* str);

static int get_user(const uint8_t* uaddr);
static bool put_user(uint8_t* udst, uint8_t byte);

static struct file_entry* get_file(int fd);

static void terminate_process(void);

static size_t ptr_size = sizeof(void*);

// =====================
static void syscall_handler(struct intr_frame* f);
void syscall_init(void) { intr_register_int(0x30, 3, INTR_ON, syscall_handler, "syscall"); }

static void syscall_handler(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)check_read_user_ptr(f->esp, sizeof(uint32_t)));

  /*
   * The following print statement, if uncommented, will print out the syscall
   * number whenever a process enters a system call. You might find it useful
   * when debugging. It will cause tests to fail, however, so you should not
   * include it in your final submission.
   */
  if (DEBUG)
    printf("System call number: %d\n", args[0]);

  switch (args[0]) {
    case SYS_CHDIR:
      syscall_chdir(f);
      break;
    case SYS_MKDIR:
      syscall_mkdir(f);
      break;
    case SYS_READDIR:
      syscall_readdir(f);
      break;
    case SYS_ISDIR:
      syscall_isdir(f);
      break;
    case SYS_INUMBER:
      syscall_inumber(f);
      break;
    case SYS_PRACTICE:
      syscall_practice(f);
      break;
    case SYS_COMPUTE_E:
      syscall_compute_e(f);
      break;
    case SYS_CREATE:
      syscall_create(f);
      break;
    case SYS_REMOVE:
      syscall_remove(f);
      break;
    case SYS_OPEN:
      syscall_open(f);
      break;
    case SYS_CLOSE:
      syscall_close(f);
      break;
    case SYS_WRITE:
      syscall_write(f);
      break;
    case SYS_READ:
      syscall_read(f);
      break;
    case SYS_FILESIZE:
      syscall_filesize(f);
      break;
    case SYS_SEEK:
      syscall_seek(f);
      break;
    case SYS_TELL:
      syscall_tell(f);
      break;
    case SYS_EXEC:
      syscall_exec(f);
      break;
    case SYS_WAIT:
      syscall_wait(f);
      break;
    case SYS_HALT:
      syscall_halt(f);
      break;
    case SYS_EXIT:
      syscall_exit(f);
      break;

    default:
      terminate_process();
      break;
  }
}

static void syscall_read(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)check_read_user_ptr(args + 1, sizeof(int));
  void* buf = *(void**)check_read_user_ptr(args + 2, ptr_size);
  unsigned size = *(int*)check_read_user_ptr(args + 3, sizeof(unsigned));
  check_read_user_ptr(buf, size);

  if (fd == STDIN_FILENO) {
    for (size_t i = 0; i < size; i++) {
      *(uint8_t*)buf = input_getc();
      buf += sizeof(uint8_t);
    }
    f->eax = size;
    return;
  }
  if (fd == STDOUT_FILENO) {
    terminate_process();
  }

  if (DEBUG)
    printf("====fd: %d====\n", fd);

  struct file_entry* entry = get_file(fd);
  if (entry == NULL || inode_is_dir(file_get_inode(entry->f))) {
    f->eax = -1;
  } else {
    lock_acquire(&filesys_lock);
    f->eax = file_read(entry->f, buf, size);
    lock_release(&filesys_lock);
  }
}

static void syscall_write(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)check_read_user_ptr(args + 1, sizeof(int));
  void* buf = *(void**)check_read_user_ptr(args + 2, ptr_size);
  unsigned size = *(int*)check_read_user_ptr(args + 3, sizeof(unsigned));
  check_read_user_ptr(buf, size);

  if (fd == STDIN_FILENO)
    return;
  if (fd == STDOUT_FILENO) {
    putbuf((char*)buf, size);
    f->eax = size;
    return;
  }

  if (DEBUG)
    printf("====syscall_write fd: %d====\n", fd);

  struct file_entry* entry = get_file(fd);
  if (entry == NULL || inode_is_dir(file_get_inode(entry->f))) {
    f->eax = -1;
  } else {
    lock_acquire(&filesys_lock);
    f->eax = file_write(entry->f, buf, size);
    lock_release(&filesys_lock);
  }
}

static void syscall_seek(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)check_read_user_ptr(args + 1, sizeof(int));
  unsigned pos = *(int*)check_read_user_ptr(args + 2, sizeof(unsigned));

  struct file_entry* entry = get_file(fd);
  if (entry != NULL || !inode_is_dir(file_get_inode(entry->f))) {
    lock_acquire(&filesys_lock);
    file_seek(entry->f, pos);
    lock_release(&filesys_lock);
  }
}

static void syscall_tell(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)check_read_user_ptr(args + 1, sizeof(int));

  struct file_entry* entry = get_file(fd);
  if (entry == NULL || inode_is_dir(file_get_inode(entry->f))) {
    f->eax = -1;
  } else {
    lock_acquire(&filesys_lock);
    f->eax = file_tell(entry->f);
    lock_release(&filesys_lock);
  }
}

static void syscall_halt(struct intr_frame* f) { shutdown_power_off(); }

static void syscall_exit(struct intr_frame* f) {
  if (DEBUG)
    printf("syscall_exit\n");
  uint32_t* args = ((uint32_t*)f->esp);
  if (DEBUG)
    printf("syscall_exit %p\n", args + 1);
  if (!is_user_vaddr(args[1]))
    terminate_process();
  f->eax = args[1];
  thread_current()->exit_code = f->eax;
  dir_close(thread_current()->dir);
  process_exit();
}

static void syscall_exec(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  char* cmd = *(char**)check_read_user_ptr(args + 1, ptr_size);
  check_read_user_str(cmd);
  //   printf("exec cmd  %s \n", cmd);
  f->eax = process_execute(cmd);
}

static void syscall_wait(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int pid = *(int*)check_read_user_ptr(args + 1, sizeof(int));
  f->eax = process_wait(pid);
}

static void syscall_create(struct intr_frame* f) {
  LOG("syscall_create");
  uint32_t* args = ((uint32_t*)f->esp);
  char* file_name = *(char**)(args + 1);
  unsigned file_size = *(unsigned*)(args + 2);
  check_read_user_str(file_name);

  lock_acquire(&filesys_lock);
  bool res = filesys_create(file_name, file_size);
  lock_release(&filesys_lock);
  f->eax = res;
}

static void syscall_remove(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  char* file_name = *(char**)(args + 1);
  check_read_user_str(file_name);

  lock_acquire(&filesys_lock);
  f->eax = filesys_remove(file_name);
  lock_release(&filesys_lock);
}

static void syscall_open(struct intr_frame* f) {
  LOG("syscall_open");
  uint32_t* args = ((uint32_t*)f->esp);
  char* file_name = *(char**)(args + 1);
  check_read_user_str(file_name);
  if (DEBUG)
    printf("file_name %s\n", file_name);
  if (DEBUG)
    printf("pass\n");
  lock_acquire(&filesys_lock);
  struct file* opened_file = filesys_open(file_name);
  lock_release(&filesys_lock);

  if (opened_file == NULL) {
    f->eax = -1;
    return;
  }

  struct thread* t_cur = thread_current();
  struct file_entry* entry = malloc(sizeof(struct file_entry));
  entry->fd = t_cur->next_fd++;
  entry->f = opened_file;
  list_push_back(&t_cur->file_list, &entry->elem);
  f->eax = entry->fd;
}

static void syscall_filesize(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)check_read_user_ptr(args + 1, sizeof(int));

  struct file_entry* entry = get_file(fd);
  if (entry->f == NULL || inode_is_dir(file_get_inode(entry->f))) {
    f->eax = -1;
  } else {
    lock_acquire(&filesys_lock);
    f->eax = file_length(entry->f);
    lock_release(&filesys_lock);
  }
}

static void syscall_close(struct intr_frame* f) {
  LOG("syscall_close");
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)(args + 1);

  struct file_entry* entry = get_file(fd);
  if (entry != NULL) {
    lock_acquire(&filesys_lock);

    struct inode* inode = file_get_inode(entry->f);
    if (inode_is_dir(inode))
      dir_close(entry->f);
    else
      file_close(entry->f);

    list_remove(&entry->elem);
    free(entry);
    lock_release(&filesys_lock);
  }
}

static void syscall_practice(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)(args + 1);
  f->eax = fd + 1;
}

static void syscall_compute_e(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)(args + 1);

  uint8_t fpu[FPU_SIZE];
  asm("fsave (%0); fninit;" : : "g"(&fpu));
  float e = sum_to_e(fd);
  asm("frstor (%0);" : : "g"(&fpu));
  if (DEBUG)
    printf("Got e=%f, expected e=%f", e, 2.718281);
  memcpy(&f->eax, &e, sizeof(uint32_t));
}

static void syscall_chdir(struct intr_frame* f) {
  LOG("syscall_chdir");
  uint32_t* args = ((uint32_t*)f->esp);
  char* path = check_read_user_str(*(char**)(args + 1));
  // hex_dump(path, path, 100, true);
  // printf("=====\n%s\n=====", path);
  f->eax = filesys_chdir(path);
}

static void syscall_mkdir(struct intr_frame* f) {
  LOG("syscall_mkdir");
  uint32_t* args = ((uint32_t*)f->esp);
  char* path = check_read_user_str(*(char**)(args + 1));
  // hex_dump(path, path, 100, true);
  // printf("=====\n%s\n=====", path);
  f->eax = filesys_mkdir(path, 0);
}

static void syscall_readdir(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)check_read_user_ptr(args + 1, sizeof(int));
  char* path = check_read_user_str(*(char**)(args + 2));

  f->eax = false;
  struct file_entry* entry = get_file(fd);
  if (entry == NULL)
    return;

  struct inode* inode = file_get_inode(entry->f);

  if (inode == NULL || !inode_is_dir(inode))
    return;

  struct dir* dir = (struct dir*)entry->f;
  if (!dir_readdir(dir, path))
    return;

  f->eax = true;
}

static void syscall_isdir(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)check_read_user_ptr(args + 1, sizeof(int));

  f->eax = false;
  struct file_entry* entry = get_file(fd);
  if (entry == NULL)
    return false;

  struct inode* inode = file_get_inode(entry->f);
  if (inode == NULL || !inode_is_dir(inode))
    return;

  f->eax = true;
  return true;
}

static void syscall_inumber(struct intr_frame* f) {
  uint32_t* args = ((uint32_t*)f->esp);
  int fd = *(int*)check_read_user_ptr(args + 1, sizeof(int));

  f->eax = -1;
  struct file_entry* entry = get_file(fd);
  if (entry == NULL)
    return;

  struct inode* inode = file_get_inode(entry->f);
  if (inode == NULL)
    return;

  block_sector_t inumber = inode_get_inumber(inode);
  f->eax = inumber;
  return;
}

void* check_read_user_ptr(const void* ptr, size_t size) {
  if (!is_user_vaddr(ptr))
    terminate_process();
  for (size_t i = 0; i < size; i++)
    if (get_user(ptr + i) == -1)
      terminate_process();
  return (void*)ptr;
}

void* check_write_user_ptr(void* ptr, size_t size) {
  if (!is_user_vaddr(ptr))
    terminate_process();
  for (size_t i = 0; i < size; i++)
    if (!put_user(ptr + i, 0))
      terminate_process();
  return ptr;
}

char* check_read_user_str(const char* str) {
  if (!is_user_vaddr(str))
    terminate_process();
  uint8_t* _str = (uint8_t*)str;
  while (true) {
    int c = get_user(_str);
    if (c == -1)
      terminate_process();
    else if (c == '\0')
      return (char*)str;
    ++_str;
  }
  NOT_REACHED();
}

int get_user(const uint8_t* uaddr) {
  int result;
  asm("movl $1f, %0; movzbl %1, %0; 1:" : "=&a"(result) : "m"(*uaddr));
  return result;
}

bool put_user(uint8_t* udst, uint8_t byte) {
  int error_code;
  asm("movl $1f, %0; movb %b2, %1; 1:" : "=&a"(error_code), "=m"(*udst) : "q"(byte));
  return error_code != -1;
}

static struct file_entry* get_file(int fd) {
  struct thread* t_cur = thread_current();
  struct list_elem* e;
  for (e = list_begin(&t_cur->file_list); e != list_end(&t_cur->file_list); e = list_next(e)) {
    struct file_entry* entry = list_entry(e, struct file_entry, elem);
    if (entry->fd == fd) {
      return entry;
    }
  }
  return NULL;
}

void terminate_process() {
  thread_current()->exit_code = -1;
  process_exit();
}
