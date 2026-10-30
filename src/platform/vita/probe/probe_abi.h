#ifndef PROBE_ABI_H
#define PROBE_ABI_H

int probe_arm_add(int a, int b);
int probe_thumb_add(int a, int b);
int probe_arm_calls_thumb(int a, int b);
int (*probe_arm_ptr(void))(int, int);
int (*probe_thumb_ptr(void))(int, int);

#endif
