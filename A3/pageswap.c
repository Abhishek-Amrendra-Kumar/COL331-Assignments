#include "types.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "proc.h"
#include "x86.h"
#include "pageswap.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"

pte_t* walkpgdir(pde_t *pgdir, const void *va, int alloc);
int mappages(pde_t *pgdir, void *va, uint size, uint pa, int perm);

#define LIMIT 100
#define INITIAL_TH 100
#define INITIAL_NPG 4

#ifndef ALPHA
#define ALPHA 25
#endif

#ifndef BETA
#define BETA 10
#endif

extern struct {
  struct spinlock lock;
  struct proc proc[NPROC];
} ptable;

static int Th = INITIAL_TH;
static int Npg = INITIAL_NPG;
struct swap_slot swap_slots[NSWAPSLOTS];

void
swapinit(void)
{
  for (int i = 0; i < NSWAPSLOTS; i++) {
    swap_slots[i].is_free = 1;
    swap_slots[i].page_perm = 0;
  }
}

static unsigned int prng_seed = 1;

static unsigned int
prng(void)
{
  // LCG parameters from Numerical Recipes
  prng_seed = prng_seed * 1664525 + 1013904223;
  return prng_seed;
}

extern struct buf* bread(uint, uint);
extern void bwrite(struct buf*);
extern void brelse(struct buf*);

int
swap_out_page(struct proc *p, char *page_va)
{
  int slot = -1;
  for(int i = 0; i < NSWAPSLOTS; i++){
    if(swap_slots[i].is_free){
      slot = i;
      break;
    }
  }

  if(slot == -1)
    return -1;

  uint start_sector = 2 + (slot * 8);
  for(int i = 0; i < 8; i++){
    struct buf *b = bread(1, start_sector + i);
    memmove(b->data, page_va + (i * 512), 512);
    bwrite(b);
    brelse(b);
  }

  swap_slots[slot].is_free = 0;
  swap_slots[slot].page_perm = PTE_W | PTE_U;
  if (p->rss > 0)
    p->rss--;
  return slot;
}

int
swap_in_page(struct proc *p, uint va)
{
  uint page_base = va & ~(PGSIZE - 1);
  if (va >= p->sz || va % PGSIZE != 0){
    cprintf("swap_in_page: invalid address 0x%x\n", va);
    panic("swap_in_page: invalid address");
  }

  pte_t *pte = walkpgdir(p->pgdir, (void*)page_base, 0);
  if(pte == 0)
    panic("swap_in_page: PTE not found");

  int slot = (*pte >> 12) & 0x3FF;

  if(slot < 0 || slot >= NSWAPSLOTS){
    cprintf("swap_in_page: invalid slot %d\n", slot);
    panic("swap_in_page: invalid slot");
  }

  // cprintf("[swap_in] Handling page fault at va=0x%x (slot=%d)\n", va, slot);

  uint start_sector = 2 + (slot * 8);
  char *mem = kalloc();
  if(mem == 0)
    panic("swap_in_page: out of memory");

  for(int i = 0; i < 8; i++){
    struct buf *b = bread(1, start_sector + i);
    memmove(mem + (i * 512), b->data, 512);
    brelse(b);
  }

  mappages(p->pgdir, (void*)va, PGSIZE, V2P(mem), swap_slots[slot].page_perm | PTE_P);
  swap_slots[slot].is_free = 1;
  swap_slots[slot].page_perm = 0;
  p->rss++;
  lcr3(V2P(p->pgdir));
  return 0;
}

void set_random(struct proc *p, pde_t *pgdir) {
  // Count total eligible pages first
  int npages = 0;
  for (uint va = 0; va < p->sz; va += PGSIZE) {
    pte_t *pte = walkpgdir(pgdir, (void*)va, 0);
    if (pte && (*pte & PTE_P) && (*pte & PTE_U))
      npages++;
  }
  if (npages == 0)
    return;

  for(uint va = 0; va < p->sz; va += PGSIZE){
    pte_t *pte = walkpgdir(pgdir, (void*)va, 0);
    if(pte && (*pte & PTE_P) && (*pte & PTE_U)){
      // clear PTE_A on roughly 10% of pages
      if (prng() % 10 == 0) {
        *pte &= ~PTE_A;
      }
    }
  }
}

uint find_victim_page(struct proc *p) {
  pde_t *pgdir = p->pgdir;
  while (1) {
    for (uint va = 0; va < p->sz; va += PGSIZE) {
      pte_t *pte = walkpgdir(pgdir, (void*)va, 0);
      if (pte && (*pte & PTE_P) && !(*pte & PTE_A) && (*pte & PTE_U)) {
        return va;
      }
    }
    set_random(p, pgdir); // Clear PTE_A on 10% of pages, then try again
  }
  // Should never reach here
  return 0xFFFFFFFF;
}

extern int free_pages_count();

void
check_and_swap_if_needed() {
  int free_pages = free_pages_count();

  int used = 0;
  for (int i = 0; i < NSWAPSLOTS; i++) {
    if (!swap_slots[i].is_free)
      used++;
  }
  // cprintf("swap_slots_used = %d,free_pages = %d\n", used,free_pages);

  if(free_pages < Th) {
    cprintf("Current Threshold = %d, Swapping %d pages\n", Th, Npg, free_pages);

    int swapped = 0;
    for(int i = 0; i < Npg; i++) {
      if (swap_out_one_page() == 0){
        swapped++;
      }
    }
    // cprintf("Updated Threshold = %d, Swapped %d pages\n", Th, swapped);

    if (swapped < Npg) {
      cprintf("Warning: Only %d out of %d pages swapped\n", swapped, Npg);
    }

    Th -= (Th* BETA) / 100;
    Npg += (Npg * (ALPHA)) / 100;
    Npg = (Npg < LIMIT) ? Npg : LIMIT;
    
    // cprintf("After swap, free pages = %d\n", free_pages);
  }
  free_pages = free_pages_count();
  return;
}

int 
swap_out_one_page(void)
{
  struct proc *p;
  struct proc *victim = 0;

  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++) {
    if(p->state == RUNNABLE || p->state == SLEEPING || p->state == RUNNING) {
      if(p->pid >= 1 && p->rss > 0) {
        if(!victim || p->rss > victim->rss || (p->rss == victim->rss && p->pid < victim->pid)) {
          victim = p;
        }
      }
    }
  }

  if (victim == 0) {
    cprintf("[swap_out] No victim process found\n");
    return -1;
  }

  uint va = find_victim_page(victim);
  if (va == 0xFFFFFFFF) {
    cprintf("[swap_out] No swappable page found for pid %d (rss=%d)\n", victim->pid, victim->rss);
    return -1;
  }

  pte_t *pte = walkpgdir(victim->pgdir, (void*)va, 0);
  if (!pte) {
    cprintf("[swap_out] walkpgdir failed for pid %d va=0x%x\n", victim->pid, va);
    return -1;
  }

  char *mem = (char*)P2V(PTE_ADDR(*pte));
  int slot = swap_out_page(victim, mem);
  if (slot == -1) {
    cprintf("[swap_out] No free swap slots available\n");
    return -1;
  }

  *pte = (slot << 12) | PTE_U | PTE_W;
  lcr3(V2P(victim->pgdir)); // Flush TLB
  kfree(mem);
  return 0;
}