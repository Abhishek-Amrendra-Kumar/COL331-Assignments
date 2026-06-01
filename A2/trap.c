  #include "types.h"
  #include "defs.h"
  #include "param.h"
  #include "memlayout.h"
  #include "mmu.h"
  #include "proc.h"
  #include "x86.h"
  #include "traps.h"
  #include "spinlock.h"
  #include "signal.h"

  // Interrupt descriptor table (shared by all CPUs).
  struct gatedesc idt[256];
  extern uint vectors[];  // in vectors.S: array of 256 entry pointers
  struct spinlock tickslock;
  uint ticks;

  void
  tvinit(void)
  {
    int i;

    for(i = 0; i < 256; i++)
      SETGATE(idt[i], 0, SEG_KCODE<<3, vectors[i], 0);
    SETGATE(idt[T_SYSCALL], 1, SEG_KCODE<<3, vectors[T_SYSCALL], DPL_USER);

    initlock(&tickslock, "time");
  }

  void
  idtinit(void)
  {
    lidt(idt, sizeof(idt));
  }

  //PAGEBREAK: 41
  void
  trap(struct trapframe *tf)
  {
    if(tf->trapno == T_SYSCALL){
      if(myproc()->killed)
        exit();
      myproc()->tf = tf;
      syscall();
      if(myproc()->killed)
        exit();
      return;
    }

    switch(tf->trapno){
    case T_IRQ0 + IRQ_TIMER:
      if(cpuid() == 0){
        acquire(&tickslock);
        ticks++;
        struct proc *p = myproc();
        if (p && p->state == RUNNING){
          p->run_time++;
          p->cpu_ticks++;
          p->time_used++;

          if(p->exec_time > 0 && p->time_used >= p->exec_time){
            cprintf("Process %d exceeded exec_time limit, killing...\n", p->pid);
            p->killed = 1;
          }
        }
        wakeup(&ticks);
        release(&tickslock);
      }
      lapiceoi();
      break;
    case T_IRQ0 + IRQ_IDE:
      ideintr();
      lapiceoi();
      break;
    case T_IRQ0 + IRQ_IDE+1:
      // Bochs generates spurious IDE1 interrupts.
      break;
    case T_IRQ0 + IRQ_KBD:
      kbdintr();
      lapiceoi();
      break;
    case T_IRQ0 + IRQ_COM1:
      uartintr();
      lapiceoi();
      break;
    case T_IRQ0 + 7:
    case T_IRQ0 + IRQ_SPURIOUS:
      cprintf("cpu%d: spurious interrupt at %x:%x\n",
              cpuid(), tf->cs, tf->eip);
      lapiceoi();
      break;

    //PAGEBREAK: 13
    default:
      if(myproc() == 0 || (tf->cs&3) == 0){
        // In kernel, it must be our mistake.
        cprintf("unexpected trap %d from cpu %d eip %x (cr2=0x%x)\n",
        tf->trapno, cpuid(), tf->eip, rcr2());
        panic("trap");
      }
      struct proc *p = myproc();
      // // In user space, assume process misbehaved.
      if (((tf->cs & 3) == DPL_USER) && (p!=0) && (!p->signal_pending) && (p->signal_handler) && (p->handling_signal) ) {
        if((tf->trapno == 13) || (tf->trapno == 14)){
          // restore thre registers
          // cprintf("Restoring registers\n");
          tf->esp = p->saved_esp;
          tf->eip = p->saved_eip;
          p->handling_signal = 0;
          break;  
        }
      }
      cprintf("pid %d %s: trap %d err %d on cpu %d "
              "eip 0x%x addr 0x%x--kill proc\n",
              myproc()->pid, myproc()->name, tf->trapno,
              tf->err, cpuid(), tf->eip, rcr2());
      // cprintf("handling signal %d, signal_pending %d\n",(p->handling_signal),p->signal_pending);
      myproc()->killed = 1;
      
    }

    // Force process exit if it has been killed and is in user space.
    // (If it is still executing in the kernel, let it keep running
    // until it gets to the regular system call return.)
    if(myproc() && myproc()->killed && (tf->cs&3) == DPL_USER)
      exit();

    // Force process to give up CPU on clock tick.
    // If interrupts were on while locks held, would need to check nlock.
    if(myproc() && myproc()->state == RUNNING &&
      tf->trapno == T_IRQ0+IRQ_TIMER)
      yield();

    // Check if the process has been killed since we yielded
    if(myproc() && myproc()->killed && (tf->cs&3) == DPL_USER)
      exit();
    struct proc *p = myproc();
    if ((p!=0) && (p->signal_pending)) {
      if (((p->tf->cs & 3) == DPL_USER) && (p!=0) && (p->signal_pending) && (p->signal_handler) && (!p->handling_signal) ) {
        p->signal_pending = 0;
        p->handling_signal = 1;
        p->saved_eip = tf->eip;
        p->saved_esp = tf->esp;
        tf->eip = (uint)p->signal_handler;
      }
      // if ((p!=0) && (p->handling_signal) && (p->tf->eip > (uint)p->signal_handler +16)) {
      //   p->tf->eip = p->saved_eip;
      //   p->tf->esp = p->saved_esp;
      //   p->handling_signal = 0;
      // }
    }
    // if (((tf->cs & 3) == DPL_USER) && (p!=0) && (!p->signal_pending) && (p->signal_handler) && (p->handling_signal) ) {
    //   if(tf->eip != (uint)p->signal_handler){
    //     // restore thre registers
    //     // cprintf("Restoring registers\n");
    //     p->tf->esp = p->saved_esp;
    //     p->tf->eip = p->saved_eip;
    //     p->handling_signal = 0; 
    //   }
    // }
  }



  // void trapframe_setup_for_signal(struct proc *p, sighandler_t handler) {
  //   // Allocate space on user stack for return address
  //   p->tf->esp -= 4;
  //   *((uint*)(p->tf->esp)) = p->tf->eip;  // Save old EIP
    
  //   // Set new EIP to handler address
  //   p->tf->eip = (uint)handler;
  // }