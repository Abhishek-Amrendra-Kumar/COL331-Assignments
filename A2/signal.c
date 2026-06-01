// signal.c
#include "types.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "proc.h"  // This includes the declaration of ptable
#include "x86.h"
#include "traps.h"
#include "spinlock.h"
#include "signal.h"

extern struct {
  struct spinlock lock;
  struct proc proc[NPROC];
} ptable;  // Explicit extern declaration (though proc.h should have it)

// System call for registering signal handlers
// int sys_signal(void) {
//   sighandler_t handler;
//   int signum;
  
//   if(argint(0, &signum) < 0 || argptr(1, (void*)&handler, sizeof(handler)) < 0)
//     return -1;
  
//   if(signum < 1 || signum > 4)
//     return -1;
  
//   struct proc *curproc = myproc();
//   curproc->signal_handlers[signum] = handler;
//   return 0;
// }