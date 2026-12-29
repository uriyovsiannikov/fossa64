/* Linked with the mixed PSC v2 policy in both static and PIE musl tests. */
#include "abi/fcntl.h"
#include "abi/syscall.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/opensillicon.h>
#include <sys/sysctl.h>
#include <unistd.h>

extern long __os_raw(long,long,long,long,long,long,long);

static long early_abi, early_network, early_truncate, early_read, early_nonblock;

__attribute__((constructor))
static void before_main(void)
{
 early_abi=__os_raw(SYSCALL_GET_ABI_VERSION,0,0,0,0,0,0);
 early_network=__os_raw(SYSCALL_ICMP_ECHO,0,0,0,0,0,0);
 /* Both paths are null. A permitted call reaches the argument validator. */
 early_truncate=__os_raw(SYSCALL_OPENAT,OS_AT_FDCWD,0,OS_O_TRUNC,0,0,0);
 early_read=__os_raw(SYSCALL_OPENAT,OS_AT_FDCWD,0,OS_O_CLOEXEC,0,0,0);
 early_nonblock=__os_raw(SYSCALL_OPENAT,OS_AT_FDCWD,0,OS_O_NONBLOCK,0,0,0);
}

int main(int argc, char **argv)
{
 int initial=getpid()==1;
 if(!initial && argc!=2) return 101;
 long expected=!initial && !strcmp(argv[1],"inherited") ? -EPERM : (long)SYSCALL_ABI_VERSION;
 if(early_network!=-EPERM || early_abi!=expected) return 102;
 if(early_truncate!=-EPERM || early_read!=-EFAULT) return 104;
 int combined=!initial && !strcmp(argv[1],"combined");
 if(early_nonblock!=(combined ? -EPERM : -EFAULT)) return 105;
 if(!initial && !strcmp(argv[1],"contract")) {
  /* The next unannotated exec must still be rejected. */
  char *args[]={"pcc-check","--pcc-args-check",NULL};
  if(execv("/sbin/init",args)!=-1 || errno!=EPERM) return 107;
  struct os_pcc_status info;
  size_t size=sizeof info;
  if(sysctlbyname("kern.pcc_exec",&info,&size,NULL,0) || size!=sizeof info ||
     !info.active || info.guard_count!=1 || info.guards[0].mask!=0x40 ||
     info.denied_calls!=2) return 108;
 }
 if(combined) {
  struct os_pcc_status info;
  size_t size=sizeof info;
  if(sysctlbyname("kern.pcc",&info,&size,NULL,0) || size!=sizeof info ||
     info.guard_count!=OS_PCC_GUARD_LIMIT ||
     info.guards[0].number!=SYSCALL_OPENAT || info.guards[0].argument!=2 ||
     info.guards[0].mask!=(0x643|OS_O_NONBLOCK) || info.guards[0].expected) return 106;
 }
 if(__os_raw(SYSCALL_SOCKET,0,0,0,0,0,0)!=-EPERM ||
    __os_raw(SYSCALL_GET_ABI_VERSION,0,0,0,0,0,0)!=expected) return 103;
 if(initial) {
  puts("PSC_INIT_PASS");
  return 0;
 }
 return 42;
}
