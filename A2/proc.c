#include "types.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "mmu.h"
#include "x86.h"
#include "proc.h"
#include "spinlock.h"
#include "signal.h"

struct {
  struct spinlock lock;
  struct proc proc[NPROC];
} ptable;

static struct proc *initproc;

int nextpid = 1;
extern void forkret(void);
extern void trapret(void);

static void wakeup1(void *chan);

void
pinit(void)
{
  initlock(&ptable.lock, "ptable");
}

// Must be called with interrupts disabled
int
cpuid() {
  return mycpu()-cpus;
}

// Must be called with interrupts disabled to avoid the caller being
// rescheduled between reading lapicid and running through the loop.
struct cpu*
mycpu(void)
{
  int apicid, i;
  
  if(readeflags()&FL_IF)
    panic("mycpu called with interrupts enabled\n");
  
  apicid = lapicid();
  // APIC IDs are not guaranteed to be contiguous. Maybe we should have
  // a reverse map, or reserve a register to store &cpus[i].
  for (i = 0; i < ncpu; ++i) {
    if (cpus[i].apicid == apicid)
      return &cpus[i];
  }
  panic("unknown apicid\n");
}

// Disable interrupts so that we are not rescheduled
// while reading proc from the cpu structure
struct proc*
myproc(void) {
  struct cpu *c;
  struct proc *p;
  pushcli();
  c = mycpu();
  p = c->proc;
  popcli();
  return p;
}

//PAGEBREAK: 32
// Look in the process table for an UNUSED proc.
// If found, change state to EMBRYO and initialize
// state required to run in the kernel.
// Otherwise return 0.
static struct proc*
allocproc(void)
{
  struct proc *p;
  char *sp;

  acquire(&ptable.lock);

  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++)
    if(p->state == UNUSED)
      goto found;

  release(&ptable.lock);
  return 0;

found:
  p->state = EMBRYO;
  p->pid = nextpid++;

  p->start_later = 0;
  p->exec_time = 0;
  p->time_used = 0;
  p->start_time = ticks;      // Initialize creation time
  p->run_time = 0;            // Initially, no CPU time used
  p->sched_ct = 0;            // No context switches yet
  p->first_run_time = 0;      // Not yet scheduled
  p->responded = 0;           // Not run yet
  p->end_time = 0;            // Will be set on exit
  p->initial_priority = INIT_PRIORITY;
  p->cpu_ticks = 0;
  p->wait_start_tick = ticks;
  p->current_priority = INIT_PRIORITY;

  release(&ptable.lock);

  // Allocate kernel stack.
  if((p->kstack = kalloc()) == 0){
    p->state = UNUSED;
    return 0;
  }
  sp = p->kstack + KSTACKSIZE;

  // Leave room for trap frame.
  sp -= sizeof *p->tf;
  p->tf = (struct trapframe*)sp;

  // Set up new context to start executing at forkret,
  // which returns to trapret.
  sp -= 4;
  *(uint*)sp = (uint)trapret;

  sp -= sizeof *p->context;
  p->context = (struct context*)sp;
  memset(p->context, 0, sizeof *p->context);
  p->context->eip = (uint)forkret;

  return p;
}

//PAGEBREAK: 32
// Set up first user process.
void
userinit(void)
{
  struct proc *p;
  extern char _binary_initcode_start[], _binary_initcode_size[];

  p = allocproc();
  
  initproc = p;
  if((p->pgdir = setupkvm()) == 0)
    panic("userinit: out of memory?");
  inituvm(p->pgdir, _binary_initcode_start, (int)_binary_initcode_size);
  p->sz = PGSIZE;
  memset(p->tf, 0, sizeof(*p->tf));
  p->tf->cs = (SEG_UCODE << 3) | DPL_USER;
  p->tf->ds = (SEG_UDATA << 3) | DPL_USER;
  p->tf->es = p->tf->ds;
  p->tf->ss = p->tf->ds;
  p->tf->eflags = FL_IF;
  p->tf->esp = PGSIZE;
  p->tf->eip = 0;  // beginning of initcode.S

  safestrcpy(p->name, "initcode", sizeof(p->name));
  p->cwd = namei("/");

  // this assignment to p->state lets other cores
  // run this process. the acquire forces the above
  // writes to be visible, and the lock is also needed
  // because the assignment might not be atomic.
  acquire(&ptable.lock);

  p->state = RUNNABLE;
  p->wait_start_tick = ticks;

  release(&ptable.lock);
}

// Grow current process's memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint sz;
  struct proc *curproc = myproc();

  sz = curproc->sz;
  if(n > 0){
    if((sz = allocuvm(curproc->pgdir, sz, sz + n)) == 0)
      return -1;
  } else if(n < 0){
    if((sz = deallocuvm(curproc->pgdir, sz, sz + n)) == 0)
      return -1;
  }
  curproc->sz = sz;
  switchuvm(curproc);
  return 0;
}

// Create a new process copying p as the parent.
// Sets up stack to return as if from system call.
// Caller must set state of returned proc to RUNNABLE.
int
fork(void)
{
  int i, pid;
  struct proc *np;
  struct proc *curproc = myproc();

  // Allocate process.
  if((np = allocproc()) == 0){
    return -1;
  }

  // Copy process state from proc.
  if((np->pgdir = copyuvm(curproc->pgdir, curproc->sz)) == 0){
    kfree(np->kstack);
    np->kstack = 0;
    np->state = UNUSED;
    return -1;
  }
  np->sz = curproc->sz;
  np->parent = curproc;
  *np->tf = *curproc->tf;

  // Clear %eax so that fork returns 0 in the child.
  np->tf->eax = 0;

  for(i = 0; i < NOFILE; i++)
    if(curproc->ofile[i])
      np->ofile[i] = filedup(curproc->ofile[i]);
  np->cwd = idup(curproc->cwd);

  safestrcpy(np->name, curproc->name, sizeof(curproc->name));

  pid = np->pid;

  acquire(&ptable.lock);

  np->state = RUNNABLE;
  np->wait_start_tick = ticks;

  release(&ptable.lock);

  return pid;
}

int sys_custom_fork(void) {
    int i, pid;
    int start_later, exec_time;
    
    if (argint(0, &start_later) < 0 || argint(1, &exec_time) < 0)
        return -1;

    struct proc *np;
    struct proc *curproc = myproc();

    if ((np = allocproc()) == 0) // Allocate a new process
        return -1;

    // Copy process memory from parent to child
    if ((np->pgdir = copyuvm(curproc->pgdir, curproc->sz)) == 0) {
        kfree(np->kstack);
        np->kstack = 0;
        np->state = UNUSED;
        return -1;
    }
    
    np->sz = curproc->sz;
    np->parent = curproc;
    *np->tf = *curproc->tf; // Copy trapframe

    // Clear %eax register so fork returns 0 in the child.
    np->tf->eax = 0;

    // Copy open file descriptors
    for (i = 0; i < NOFILE; i++)
      if (curproc->ofile[i])
        np->ofile[i] = filedup(curproc->ofile[i]);
    
    np->cwd = idup(curproc->cwd);
    safestrcpy(np->name, curproc->name, sizeof(curproc->name));

    // Set custom fields
    pid = np->pid;
    np->start_later = start_later;
    np->exec_time = exec_time;
    np->time_used = 0;

    acquire(&ptable.lock);
    np->wait_start_tick = ticks;   
    if (start_later == 0){
      np->state = RUNNABLE;
      np->wait_start_tick = ticks;
    } else {
      np->state = START_DELAYED;
    }
    release(&ptable.lock);
    return pid;
 }
 
 int sys_scheduler_start(void) {
     struct proc *p;
     // Acquire the process table lock before modifying process states.
     acquire(&ptable.lock);
     for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
         // Check if this process was forked with the start_later flag
         // and is still in the SLEEPING state.
         if(p->start_later && p->state == START_DELAYED){
           p->wait_start_tick = ticks;
           p->state = RUNNABLE;  // Make it ready to run.
           p->start_later = 0;    // Reset the flag.
           // cprintf("Process with pid %d is sleeping and its forked pid %d",p->pid,p->tf->eax);
         }
     }
     release(&ptable.lock);
     return 0;
 }

// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait() to find out it exited.
void
exit(void)
{
  struct proc *curproc = myproc();
  struct proc *p;
  int fd;

  if(curproc == initproc)
    panic("init exiting");

  // Close all open files.
  for(fd = 0; fd < NOFILE; fd++){
    if(curproc->ofile[fd]){
      fileclose(curproc->ofile[fd]);
      curproc->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(curproc->cwd);
  end_op();
  curproc->cwd = 0;

  acquire(&ptable.lock);

  // Parent might be sleeping in wait().
  wakeup1(curproc->parent);

  // Pass abandoned children to init.
  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
    if(p->parent == curproc){
      p->parent = initproc;
      if(p->state == ZOMBIE)
        wakeup1(initproc);
    }
  }

  // Jump into the scheduler, never to return.
  curproc->end_time = ticks; // Set end time
  curproc->state = ZOMBIE;
  sched();
  panic("zombie exit");
}





// Enter scheduler.  Must hold only ptable.lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->ncli, but that would
// break in the few places where a lock is held but
// there's no process.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if(!holding(&ptable.lock))
    panic("sched ptable.lock");
  if(mycpu()->ncli != 1)
    panic("sched locks");
  if(p->state == RUNNING)
    panic("sched running");
  if(readeflags()&FL_IF)
    panic("sched interruptible");
  intena = mycpu()->intena;
  swtch(&p->context, mycpu()->scheduler);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  acquire(&ptable.lock);  //DOC: yieldlock
  myproc()->state = RUNNABLE;
  myproc()->wait_start_tick = ticks;
  sched();
  release(&ptable.lock);
}

// A fork child's very first scheduling by scheduler()
// will swtch here.  "Return" to user space.
void
forkret(void)
{
  static int first = 1;
  // Still holding ptable.lock from scheduler.
  release(&ptable.lock);

  if (first) {
    // Some initialization functions must be run in the context
    // of a regular process (e.g., they call sleep), and thus cannot
    // be run from main().
    first = 0;
    iinit(ROOTDEV);
    initlog(ROOTDEV);
  }

  // Return to "caller", actually trapret (see allocproc).
}

// Atomically release lock and sleep on chan.
// Reacquires lock when awakened.
void
sleep(void *chan, struct spinlock *lk)
{
  struct proc *p = myproc();
  
  if(p == 0)
    panic("sleep");

  if(lk == 0)
    panic("sleep without lk");

  // Must acquire ptable.lock in order to
  // change p->state and then call sched.
  // Once we hold ptable.lock, we can be
  // guaranteed that we won't miss any wakeup
  // (wakeup runs with ptable.lock locked),
  // so it's okay to release lk.
  if(lk != &ptable.lock){  //DOC: sleeplock0
    acquire(&ptable.lock);  //DOC: sleeplock1
    release(lk);
  }
  // Go to sleep.
  p->chan = chan;
  p->state = SLEEPING;

  sched();

  // Tidy up.
  p->chan = 0;

  // Reacquire original lock.
  if(lk != &ptable.lock){  //DOC: sleeplock2
    release(&ptable.lock);
    acquire(lk);
  }
}

//PAGEBREAK!
// Wake up all processes sleeping on chan.
// The ptable lock must be held.
static void
wakeup1(void *chan)
{
  struct proc *p;

  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++)
    if(p->state == SLEEPING && p->chan == chan){
      p->state = RUNNABLE;
      p->wait_start_tick = ticks;
    }
}

// Wake up all processes sleeping on chan.
void
wakeup(void *chan)
{
  acquire(&ptable.lock);
  wakeup1(chan);
  release(&ptable.lock);
}

// Kill the process with the given pid.
// Process won't exit until it returns
// to user space (see trap in trap.c).
int
kill(int pid)
{
  struct proc *p;

  acquire(&ptable.lock);
  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
    if(p->pid == pid){
      p->killed = 1;
      // Wake process from sleep if necessary.
      if(p->state == SLEEPING){
        p->state = RUNNABLE;
        p->wait_start_tick = ticks;
      }
      release(&ptable.lock);
      return 0;
    }
  }
  release(&ptable.lock);
  return -1;
}

//PAGEBREAK: 36
// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
void
procdump(void)
{
  static char *states[] = {
  [UNUSED]    "unused",
  [EMBRYO]    "embryo",
  [SLEEPING]  "sleep ",
  [RUNNABLE]  "runble",
  [RUNNING]   "run   ",
  [ZOMBIE]    "zombie"
  };
  int i;
  struct proc *p;
  char *state;
  uint pc[10];

  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
    if(p->state == UNUSED)
      continue;
    if(p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
    cprintf("%d %s %s", p->pid, state, p->name);
    if(p->state == SLEEPING){
      getcallerpcs((uint*)p->context->ebp+2, pc);
      for(i=0; i<10 && pc[i] != 0; i++)
        cprintf(" %p", pc[i]);
    }
    cprintf("\n");
  }
}


// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.
int
wait(void)
{
  struct proc *p;
  int havekids, pid;
  struct proc *curproc = myproc();
  
  acquire(&ptable.lock);
  for(;;){
    // Scan through table looking for exited children.
    int second_check = 1;
    havekids = 0;
    for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
      if(p->parent != curproc || p->suspended)
        continue;
      havekids = 1;
      if(p->state == ZOMBIE){
        // Found one.
        pid = p->pid;

        // Compute the metrics.
         int turnaround_time = p->end_time - p->start_time;
         int response_time = p->first_run_time - p->start_time; // First run delay
 
         cprintf("PID: %d\n", p->pid);
         cprintf("TAT: %d\n", turnaround_time);
         cprintf("WT: %d\n", p->waiting_time);
         cprintf("RT: %d\n", response_time);
         cprintf("#CS: %d\n", p->sched_ct);
        //  cprintf("EXEC_TIME: %d\n",p->exec_time);
         // cprintf("TRT: %d\n", p->run_time);


        kfree(p->kstack);
        p->kstack = 0;
        freevm(p->pgdir);
        p->pid = 0;
        p->parent = 0;
        p->name[0] = 0;
        p->killed = 0;
        p->state = UNUSED;
        release(&ptable.lock);
        if (p->zombie){
          return 2;
        }
        return pid;
      }
    }


    for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
      if(!p->suspended && p->parent == curproc && p->state != UNUSED && p->state != ZOMBIE && 1) {
        second_check = 0;
        break;
      }else if((p->suspended && p->parent == curproc) ||( p->state != UNUSED && p->state != ZOMBIE)) {
        continue;
      }
    }

    if(havekids){
      if(second_check){
        // No point waiting if we don't have any children.
        release(&ptable.lock);
        return 2;
      }
    }


    // No point waiting if we don't have any children.
    if(!havekids || curproc->killed){
      release(&ptable.lock);
      return -1;
    }

    // Wait for children to exit.  (See wakeup1 call in proc_exit.)
    // cprintf("pid %d: waiting for child process to exit\n", curproc->pid);
    sleep(curproc, &ptable.lock);  //DOC: wait-sleep
  }
}


//PAGEBREAK: 42
// Per-CPU process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run
//  - swtch to start running that process
//  - eventually that process transfers control
//      via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();
  c->proc = 0;
  struct proc* prev_user = 0;
  
  for(;;){
    // Enable interrupts on this processor.
    sti();

    // Loop over process table looking for process to run.
    acquire(&ptable.lock);

    struct proc* best = 0;
    int best_priority = -1;
    for(p = ptable.proc; p < &ptable.proc[NPROC]; p++){
      // Check for pending signals
      // if(p->pending_signal) {
      //   handle_signal(p);
      // }

      if(p->state != RUNNABLE || p->suspended)
        continue;
      p->waiting_time += (ticks - p->wait_start_tick);
      p->wait_start_tick = ticks;
      // int wait_time = ticks - p->wait_start_tick;
      int priority = p->initial_priority - (ALPHA * p->cpu_ticks) + (BETA * p->waiting_time);
      if(priority < 0){
        priority = 0;
      }
      // Save it for process metrics/debugging
      p->current_priority = priority;

      if(best == 0 || priority > best_priority || (priority == best_priority && p->pid < best->pid)){
        best = p;
        best_priority = priority;
      }
     }
    if(best!=0){

      p = best;
      // cprintf("Scheduling process with pid %d\n",p->pid);
      if(p->responded == 0) {
        p->first_run_time = ticks;  // First time process gets CPU
        p->responded = 1;
      }
      int is_user_proc = (p->tf && (p->tf->cs & 3) == DPL_USER);
      
      if(prev_user && (prev_user != p)){
        p->sched_ct++;
      }
      if (is_user_proc) {
        prev_user = p;
      }

      // Count this scheduling event (context switch)

      p->wait_start_tick = ticks;

      // Switch to chosen process.  It is the process's job
      // to release ptable.lock and then reacquire it
      // before jumping back to us.
      c->proc = p;
      switchuvm(p);
      p->state = RUNNING;

      swtch(&(c->scheduler), p->context);
       
      switchkvm();

      // Process is done running for now.
      // It should have changed its p->state before coming back.
      c->proc = 0;
    }
    release(&ptable.lock);

  }
}


// Compare two strings
// Returns 1 if identical, 0 otherwise
int 
scompare(char *s1, char *s2) 
{
    // Check if either string is null
    if(s1 == 0 || s2 == 0)
        return 0;
    
    // Compare character by character
    while(*s1 && *s2) {
      char c1 = *s1,c2 = *s2;
        if(c1 != c2)
            return 0;
        s1++;
        s2++;
    }
    
    // Both must end at same time to be equal
    return (*s1 == *s2);
}


void handle_signal(int sig) {
  struct proc *p;

  switch(sig){
    case SIGINT:
      acquire(&ptable.lock);
      for(p = ptable.proc; p < &ptable.proc[NPROC]; p++) {
        if(p->state == UNUSED || p->pid <= 2)  // Skip unused/init/shell
          continue;
        // cprintf("pid %d: handling SIGINT\n", p->pid);
        p->killed = 1;
        // if(p->state == SLEEPING) {
        //   p->state = RUNNABLE;
        //   p->wait_start_tick = ticks;
        // }
      }
      cleanup();  // Clean up any existing zombies
      // wakeup1(p->parent);
      release(&ptable.lock);
      // cprintf("Reached here ");
      break;
    case SIGBG:
      acquire(&ptable.lock);
      struct proc *shell_proc = 0;
      for(p = ptable.proc; p < &ptable.proc[NPROC]; p++) {
        if(p->pid == 2) {
          shell_proc = p;
        }
        if(p->state == UNUSED || p->pid <= 2)  // Skip unused/init/shell
          continue;

        if(scompare(p->name,"sh") || 
           scompare(p->name,"init") || 
           scompare(p->name,"console")){
          continue;
        }
        // cprintf("pid %d: handling SIGBG\n", p->pid);
        p->suspended = 1;
        if(p->parent && p->parent->pid == 2){
          p->parent = initproc;
          wakeup1(initproc);
        }
        if(p->state == RUNNING){
          p->state = RUNNABLE;
        } 
      }
      if(shell_proc && shell_proc->state == SLEEPING) {
          shell_proc->state = RUNNABLE;
          wakeup1(shell_proc);
      }
      release(&ptable.lock);
      break;
    case SIGFG:
      acquire(&ptable.lock);
      for(p = ptable.proc; p < &ptable.proc[NPROC]; p++) {
        if(p->state != UNUSED && p->suspended){
          p->suspended = 0;
          p->state = RUNNABLE;
        }
        // cprintf("pid %d: handling SIGFG\n", p->pid);
        if(p->state == SLEEPING && !p->killed){
          p->state = RUNNABLE;
          p->wait_start_tick = ticks;
        }
      }
      // wakeup1(p->parent);
      release(&ptable.lock);
      break;
    default:
      // do nothing
      break;
  }
  
}

// Simplified cleanup function
void cleanup() {
  struct proc *p;
  // acquire(&ptable.lock);
  for(p = ptable.proc; p < &ptable.proc[NPROC]; p++) {
    if((p->suspended || p->zombie) && p->state != UNUSED){
      if(p->state == LEFTOVER){
        p->state = RUNNABLE;
        p->wait_start_tick = ticks;
        wakeup1(initproc);

      }
    }
  }
  
}


