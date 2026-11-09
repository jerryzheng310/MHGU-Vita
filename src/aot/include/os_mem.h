#ifndef MHGU_AOT_OS_MEM_H
#define MHGU_AOT_OS_MEM_H

// The nn::os pool question this port still has to answer is not "did the allocation succeed" but "how much of
// each pool does the game really write" -- the game asks for 500, 850 and 64 MiB (hard-coded constants), this
// machine can commit a little over a tenth of that in total, and every pool is therefore granted short.  What
// decides the next design step is a watermark per pool, taken when a scene's working set is resident, not at
// the instant the pool was created.
//
// This is that hook: it prints the live pools with their mapped size, their requested size and how much of
// each has been written as far as a sample can show.  It takes the pool lock, so it must be called from
// outside os_mem.c and never from one of its own log lines.
//
// Nothing calls it yet, and that is stated rather than hidden: the moment worth measuring is a scene switch,
// and no scene switch is observable until the first scene runs.  When the village is reached, this is the call
// to put there.
void mhgu_os_mem_pools(const char *why);

#endif  // MHGU_AOT_OS_MEM_H
