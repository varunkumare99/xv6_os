// Mutual exclusion lock.
struct spinlock {
  uint locked;       // Is the lock held?

  // For debugging:
  char *name;        // Name of lock.
  struct cpu *cpu;   // The cpu holding the lock.
#ifdef LAB_LOCK
  int nts;
  int n;
#endif
};

#ifdef LAB_LOCK
// Reader-writer lock.
struct rwspinlock {
  struct spinlock writeLock; //so that only one writer can read and update writerHolds during acquireing
  uint writersWaiting;  //count of writers waiting
  uint readers;         //count of readers
  uint writerHolds;     //check if writer holds lock
};
#endif
