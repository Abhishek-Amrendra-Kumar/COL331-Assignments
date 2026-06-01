#ifndef _SWAP_H_
#define _SWAP_H_

#define NSWAPSLOTS 800

// swap slot structure
struct swap_slot {
  int page_perm; // permission bits (PTE_W, etc.)
  int is_free;   // 1 = free, 0 = used
};

// declare global swap slots array
extern struct swap_slot swap_slots[NSWAPSLOTS];

// functions
void swapinit(void);
int swap_out_page(struct proc *p, char *page_va);
int swap_in_page(struct proc *p, uint va);

#endif // _SWAP_H_