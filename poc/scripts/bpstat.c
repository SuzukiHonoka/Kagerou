/* bpstat - read the SELinux status page pointer *and* the pfn the kernel
 * derives from it, with two perf execution breakpoints.
 *
 * Why two: selinux_state.ss->status_page is a boot-time alloc_page(), so the
 * only way to reach the page's bytes is via page_address()/page_to_pfn().
 * Breaking at
 *
 *   selinux_kernel_status_page+0x24   cbnz x20, ...        x20 = ss->status_page
 *   sel_mmap_handle_status+0x64       bl   remap_pfn_range  x2 = page_to_pfn(page)
 *
 * gives both ends of the conversion in one mmap of /sys/fs/selinux/status, so
 * the vmemmap base can be checked instead of assumed:
 *
 *   vmemmap = status_page - pfn * sizeof(struct page)
 *   phys    = pfn << 12
 *   direct  = PAGE_OFFSET + phys - memstart_addr
 *
 * usage: bpstat <status_page_bp_va> <pfn_bp_va>      (needs uid 0)
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/hw_breakpoint.h>
#include <linux/perf_event.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#define PAGE_OFFSET 0xffffffc000000000ULL
#define PHYS_OFFSET 0x80000000ULL

struct bpev {
  int fd;
  void *rb;
  size_t rb_len;
  uint64_t mask;
};

static int open_bp(struct bpev *e, uintptr_t addr, uint64_t mask) {
  struct perf_event_attr a;
  memset(&a, 0, sizeof a);
  a.type = PERF_TYPE_BREAKPOINT;
  a.size = sizeof a;
  a.bp_type = HW_BREAKPOINT_X;
  a.bp_addr = addr;
  a.bp_len = HW_BREAKPOINT_LEN_4;
  a.sample_period = 1;
  a.sample_type = PERF_SAMPLE_IP | PERF_SAMPLE_REGS_INTR;
  a.sample_regs_intr = mask;
  a.exclude_user = 1;
  a.exclude_hv = 1;
  a.disabled = 1;
  a.wakeup_events = 1;

  e->fd = (int)syscall(__NR_perf_event_open, &a, -1, 0, -1, 0);
  if (e->fd < 0) return -1;
  e->mask = mask;
  e->rb_len = (size_t)sysconf(_SC_PAGESIZE) * 9;
  e->rb = mmap(NULL, e->rb_len, PROT_READ | PROT_WRITE, MAP_SHARED, e->fd, 0);
  if (e->rb == MAP_FAILED) {
    e->rb = NULL;
    return -1;
  }
  return 0;
}

/* Dump every sample of one event.  Layout after the header:
 *   u64 ip, u64 abi, u64 regs[popcount(mask)]   (lowest bit first) */
static int drain(struct bpev *e, const char *tag) {
  size_t pg = (size_t)sysconf(_SC_PAGESIZE);
  struct perf_event_mmap_page *meta = e->rb;
  uint64_t head = meta->data_head;
  __sync_synchronize();
  uint64_t tail = meta->data_tail;
  unsigned char *data = (unsigned char *)e->rb + pg;
  size_t size = pg * 8;
  int n = 0;
  while (tail < head) {
    size_t off = (size_t)(tail % size);
    struct perf_event_header h;
    memcpy(&h, data + off, sizeof h);
    if (h.size == 0 || h.size > size) break;
    if (h.type == PERF_RECORD_SAMPLE) {
      unsigned char *p = data + off + sizeof h;
      uint64_t ip = 0, abi = 0;
      memcpy(&ip, p, 8);
      memcpy(&abi, p + 8, 8);
      printf("%s sample ip=%#llx abi=%llu", tag, (unsigned long long)ip,
             (unsigned long long)abi);
      unsigned char *q = p + 16;
      for (int b = 0; b < 64; b++) {
        if (!(e->mask & (1ULL << b))) continue;
        uint64_t v = 0;
        memcpy(&v, q, 8);
        q += 8;
        printf(" x%d=%#llx", b, (unsigned long long)v);
      }
      printf("\n");
      n++;
    }
    tail += h.size;
  }
  meta->data_tail = tail;
  return n;
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "usage: %s <status_page_bp> <pfn_bp>\n", argv[0]);
    return 2;
  }
  uintptr_t a1 = (uintptr_t)strtoull(argv[1], NULL, 0);
  uintptr_t a2 = (uintptr_t)strtoull(argv[2], NULL, 0);

  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(0, &set);
  if (sched_setaffinity(0, sizeof set, &set) != 0) perror("affinity");

  struct bpev e1, e2;
  memset(&e1, 0, sizeof e1);
  memset(&e2, 0, sizeof e2);
  /* A fixed, generous register set: the interesting values move around
   * between -O2 revisions, and a sample is only ~100 bytes. */
  const uint64_t mask = (1ULL << 0) | (1ULL << 1) | (1ULL << 2) | (1ULL << 3) |
                        (1ULL << 8) | (1ULL << 9) | (1ULL << 11) |
                        (1ULL << 19) | (1ULL << 20) | (1ULL << 30);
  if (open_bp(&e1, a1, mask) != 0) {
    perror("perf_event_open bp1");
    return 1;
  }
  if (open_bp(&e2, a2, mask) != 0) {
    perror("perf_event_open bp2");
    return 1;
  }

  ioctl(e1.fd, PERF_EVENT_IOC_RESET, 0);
  ioctl(e2.fd, PERF_EVENT_IOC_RESET, 0);
  ioctl(e1.fd, PERF_EVENT_IOC_ENABLE, 0);
  ioctl(e2.fd, PERF_EVENT_IOC_ENABLE, 0);

  int sfd = open("/sys/fs/selinux/status", O_RDONLY);
  if (sfd < 0) { perror("open status"); return 1; }
  void *m = mmap(NULL, 4096, PROT_READ, MAP_SHARED, sfd, 0);
  if (m == MAP_FAILED) { perror("mmap status"); return 1; }
  volatile uint32_t *st = m;
  printf("mapped: version=%u seq=%u enforcing=%u policyload=%u deny_unknown=%u\n",
         st[0], st[1], st[2], st[3], st[4]);

  ioctl(e1.fd, PERF_EVENT_IOC_DISABLE, 0);
  ioctl(e2.fd, PERF_EVENT_IOC_DISABLE, 0);

  int n1 = drain(&e1, "page:");
  int n2 = drain(&e2, "pfn :");
  printf("samples: page=%d pfn=%d\n", n1, n2);
  return (n1 && n2) ? 0 : 1;
}
