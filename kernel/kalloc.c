// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "riscv.h"
#include "defs.h"

#define FREE_PAGES_PER_CPU 4000 //initially begin 4000 free pages per cpu
void freerange(void *pa_start, void *pa_end);

extern char end[]; // first address after kernel.
                   // defined by kernel.ld.

struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  struct run *freelist;
} kmem[NCPU]; //for each cpu maintain a freelist

char kmemName[NCPU][10]; //locks for each cpu

static void
distributePages(void) {
  //kmem[0] has all the free pages during initialising
  //allocate 4000pages per kmem[i], total 32k+ pages
  struct run *r;
  acquire(&kmem[0].lock);
  for (int i = 1; i < NCPU; ++i) {
    acquire(&kmem[i].lock);
    for (int j = 0; j < FREE_PAGES_PER_CPU; ++j) {
      //get a page from kmem[0]
      r = kmem[0].freelist;
      if (r == 0) 
        panic("distribution failed");
      kmem[0].freelist = r->next;
      //add the page to kmem[i]
      r->next = kmem[i].freelist;
      kmem[i].freelist = r;
    }
    release(&kmem[i].lock);
  }
  release(&kmem[0].lock);
}

static void *
stealPageFromOtherCpus(int cpuid) {
  struct run *r = 0;
  for (int i = 0; i < NCPU; ++i) {
    if (i == cpuid) //dont for pages in kmem[cpuid]
      continue;
    else {
      acquire(&kmem[i].lock);
      r = kmem[i].freelist;
      if(r)
        kmem[i].freelist = r->next;
      release(&kmem[i].lock);
      if(r) {
        memset((char*)r, 5, PGSIZE); // fill with junk
        return (void *)r;
      }
    }
  }
  return (void *)r;
}

void
kinit()
{
  for (int i = 0; i < NCPU; ++i) {
    initlock(&kmem[i].lock, kmemName[i]);
  }
  freerange(end, (void*)PHYSTOP);
  distributePages();
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;
  p = (char*)PGROUNDUP((uint64)pa_start);
  for(; p + PGSIZE <= (char*)pa_end; p += PGSIZE)
    kfree(p);
}

// Free the page of physical memory pointed at by pa,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above.)
void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  // Fill with junk to catch dangling refs.
  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  push_off();
  //get current cpuid
  int id = cpuid();
  //add free page only to the current cpu[cpuid] freelist
  acquire(&kmem[id].lock);
  r->next = kmem[id].freelist;
  kmem[id].freelist = r;
  release(&kmem[id].lock);
  pop_off();
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void *
kalloc(void)
{
  struct run *r;

  push_off();
  //get current cpuid
  int id = cpuid();
  acquire(&kmem[id].lock);
  r = kmem[id].freelist;
  if(r)
    kmem[id].freelist = r->next;
  release(&kmem[id].lock);
  pop_off();

  if(r)
    memset((char*)r, 5, PGSIZE); // fill with junk
  else {
    //r is null, on the current free list of this cpu there are no avialble pages
    //can we check someothers cpus free list and steal its pages?
    r = stealPageFromOtherCpus(id);
  }
  return (void*)r;
}
